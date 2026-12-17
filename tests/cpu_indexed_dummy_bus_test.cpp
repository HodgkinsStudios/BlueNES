#include "bluenes/cpu.hpp"

#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

int failures = 0;
void check(bool cond, const std::string& msg) {
    if (!cond) { std::cerr << "FAIL: " << msg << "\n"; ++failures; }
}

struct Trace {
    struct R { std::uint16_t a; std::uint8_t v; };
    std::vector<R> reads;
    std::vector<R> writes;
    std::uint8_t mem[65536] = {};
    std::uint8_t read(std::uint16_t a) { reads.push_back({a, mem[a]}); return mem[a]; }
    void write(std::uint16_t a, std::uint8_t v) { writes.push_back({a, v}); mem[a] = v; }
    void clear() { reads.clear(); writes.clear(); }
};

void install_reset(Trace& t, std::uint16_t vec) {
    t.mem[0xFFFC] = static_cast<std::uint8_t>(vec & 0xFF);
    t.mem[0xFFFD] = static_cast<std::uint8_t>((vec >> 8) & 0xFF);
}

void attach(bluenes::Cpu& cpu, Trace& t) {
    cpu.attach([&t](std::uint16_t a) { return t.read(a); },
               [&t](std::uint16_t a, std::uint8_t v) { t.write(a, v); });
}

// Load a program at $0200 and reset into it. Trace cleared after reset.
void setup(bluenes::Cpu& cpu, Trace& t, const std::vector<std::uint8_t>& prog) {
    for (std::size_t i = 0; i < prog.size(); ++i) t.mem[0x0200 + i] = prog[i];
    install_reset(t, 0x0200);
    attach(cpu, t);
    cpu.reset();
    t.clear();
}

void test_absx_crossing_lda() {
    Trace t;
    bluenes::Cpu cpu;
    // LDX #$10 ; LDA $20F2,X  -> effective $2102, crossed
    setup(cpu, t, {0xA2, 0x10, 0xBD, 0xF2, 0x20});
    t.mem[0x2002] = 0xAA;
    t.mem[0x2102] = 0x55;
    cpu.step();  // LDX #$10
    check(cpu.registers().x == 0x10, "X = $10");
    t.clear();
    cpu.step();  // LDA $20F2,X
    check(cpu.registers().a == 0x55, "A = $55");
    check(t.reads.size() == 5,
          "LDA abs,X crossing: 5 reads (opcode, lo, hi, dummy, real)");
    check(t.reads[0].a == 0x0202, "read[0] opcode @ $0202");
    check(t.reads[1].a == 0x0203, "read[1] lo @ $0203");
    check(t.reads[2].a == 0x0204, "read[2] hi @ $0204");
    check(t.reads[3].a == 0x2002, "read[3] dummy @ $2002 (uncorrected high)");
    check(t.reads[4].a == 0x2102, "read[4] real @ $2102");
    check(t.writes.empty(), "no writes for LDA");
}

void test_absx_same_page_lda() {
    Trace t;
    bluenes::Cpu cpu;
    // LDX #$10 ; LDA $2002,X  -> effective $2012, same page (no crossing)
    setup(cpu, t, {0xA2, 0x10, 0xBD, 0x02, 0x20});
    t.mem[0x2002] = 0xAA;
    t.mem[0x2012] = 0x55;
    cpu.step();  // LDX #$10
    t.clear();
    cpu.step();  // LDA $2002,X same page
    check(cpu.registers().a == 0x55, "A = $55 (same page)");
    check(t.reads.size() == 4,
          "LDA abs,X same page: 4 reads (no dummy)");
    check(t.reads[3].a == 0x2012, "real read @ $2012");
    // Ensure dummy was NOT issued: $2002 never read.
    bool saw_2002 = false;
    for (const auto& r : t.reads) if (r.a == 0x2002) saw_2002 = true;
    check(!saw_2002, "no dummy read at $2002 for same-page LDA");
}

void test_absx_crossing_sta() {
    Trace t;
    bluenes::Cpu cpu;
    // LDX #$10 ; LDA #$77 ; STA $20F2,X  -> write at $2102, dummy at $2002
    setup(cpu, t, {0xA2, 0x10, 0xA9, 0x77, 0x9D, 0xF2, 0x20});
    t.mem[0x2002] = 0xAA;
    cpu.step();  // LDX #$10
    cpu.step();  // LDA #$77
    check(cpu.registers().a == 0x77, "A = $77");
    t.clear();
    cpu.step();  // STA $20F2,X crossing
    // Reads: opcode, lo, hi, dummy. Writes: one at $2102 with value 0x77.
    check(t.reads.size() == 4,
          "STA abs,X crossing: 4 reads (opcode, lo, hi, dummy)");
    check(t.reads[3].a == 0x2002, "STA dummy @ $2002");
    check(t.writes.size() == 1, "STA abs,X crossing: 1 write");
    check(t.writes[0].a == 0x2102 && t.writes[0].v == 0x77,
          "STA writes $77 at $2102");
}

void test_absx_same_page_sta() {
    Trace t;
    bluenes::Cpu cpu;
    // LDX #$10 ; LDA #$77 ; STA $2002,X  -> write at $2012, dummy at $2012?
    // On 6502, STA abs,X always has the dummy read at the uncorrected high
    // address regardless of crossing. For same-page, the uncorrected high is
    // the same as the corrected high, so the dummy read is at the same
    // address as the real one.
    setup(cpu, t, {0xA2, 0x10, 0xA9, 0x77, 0x9D, 0x02, 0x20});
    t.mem[0x2002] = 0xAA;
    t.mem[0x2012] = 0xBB;
    cpu.step();  // LDX #$10
    cpu.step();  // LDA #$77
    t.clear();
    cpu.step();  // STA $2002,X same page
    check(t.reads.size() == 4,
          "STA abs,X same page: 4 reads (opcode, lo, hi, dummy)");
    // Dummy at ($2002 & 0xFF00) | ($2012 & 0x00FF) = $2012.
    check(t.reads[3].a == 0x2012, "STA same-page dummy @ $2012");
    check(t.writes.size() == 1, "STA same-page: 1 write");
    check(t.writes[0].a == 0x2012 && t.writes[0].v == 0x77,
          "STA writes $77 at $2012");
}

void test_absy_crossing_lda() {
    Trace t;
    bluenes::Cpu cpu;
    // LDY #$10 ; LDA $20F2,Y  -> effective $2102, crossed
    setup(cpu, t, {0xA0, 0x10, 0xB9, 0xF2, 0x20});
    t.mem[0x2002] = 0xAA;
    t.mem[0x2102] = 0x66;
    cpu.step();  // LDY #$10
    t.clear();
    cpu.step();  // LDA $20F2,Y
    check(cpu.registers().a == 0x66, "A = $66");
    check(t.reads.size() == 5, "LDA abs,Y crossing: 5 reads");
    check(t.reads[3].a == 0x2002, "dummy @ $2002");
    check(t.reads[4].a == 0x2102, "real @ $2102");
}

void test_indy_crossing_lda_with_pointer_wrap() {
    Trace t;
    bluenes::Cpu cpu;
    // LDY #$10 ; LDA ($FF),Y  -> pointer at $00FF/$0000 (zero-page wrap),
    // base = mem[$00FF] | (mem[$0000] << 8). Set mem[$00FF] = 0xF2,
    // mem[$0000] = 0x20 -> base $20F2, effective $2102, crossed.
    setup(cpu, t, {0xA0, 0x10, 0xB1, 0xFF});
    t.mem[0x00FF] = 0xF2;
    t.mem[0x0000] = 0x20;
    t.mem[0x2002] = 0xAA;
    t.mem[0x2102] = 0x44;
    cpu.step();  // LDY #$10
    t.clear();
    cpu.step();  // LDA ($FF),Y
    check(cpu.registers().a == 0x44, "A = $44");
    // Reads: opcode, zp, ptr lo ($00FF), ptr hi ($0000), dummy ($2002),
    // real ($2102). That is 6 reads.
    check(t.reads.size() == 6, "LDA (zp),Y crossing: 6 reads");
    check(t.reads[0].a == 0x0202, "read[0] opcode @ $0202");
    check(t.reads[1].a == 0x0203, "read[1] zp @ $0203");
    check(t.reads[2].a == 0x00FF, "read[2] ptr lo @ $00FF");
    check(t.reads[3].a == 0x0000, "read[3] ptr hi @ $0000 (zero-page wrap)");
    check(t.reads[4].a == 0x2002, "read[4] dummy @ $2002");
    check(t.reads[5].a == 0x2102, "read[5] real @ $2102");
}

void test_indy_same_page_sta() {
    Trace t;
    bluenes::Cpu cpu;
    // LDY #$05 ; LDA #$33 ; STA ($FF),Y  -> base $2000, effective $2005,
    // same page. STA (zp),Y is fixed-cycle: dummy read at uncorrected high.
    setup(cpu, t, {0xA0, 0x05, 0xA9, 0x33, 0x91, 0xFF});
    t.mem[0x00FF] = 0x00;
    t.mem[0x0000] = 0x20;
    t.mem[0x2005] = 0xBB;
    cpu.step();  // LDY #$05
    cpu.step();  // LDA #$33
    t.clear();
    cpu.step();  // STA ($FF),Y
    // Reads: opcode, zp, ptr lo, ptr hi, dummy @ ($2000 & 0xFF00)|($2005 & 0xFF) = $2005.
    check(t.reads.size() == 5, "STA (zp),Y same page: 5 reads");
    check(t.reads[4].a == 0x2005, "STA dummy @ $2005 (same page)");
    check(t.writes.size() == 1, "STA same-page: 1 write");
    check(t.writes[0].a == 0x2005 && t.writes[0].v == 0x33,
          "STA writes $33 at $2005");
}

void test_absx_rmw_same_page_and_crossing() {
    // ASL $2002,X with X=0 -> effective $2002, same page, RMW is fixed-cycle.
    // Sequence: opcode, lo, hi, dummy read ($2002), real read ($2002),
    // write dummy (original), write final (shifted).
    {
        Trace t;
        bluenes::Cpu cpu;
        setup(cpu, t, {0xA2, 0x00, 0x1E, 0x02, 0x20});  // LDX #$00 ; ASL $2002,X
        t.mem[0x2002] = 0x81;
        cpu.step();  // LDX #$00
        t.clear();
        cpu.step();  // ASL $2002,X same page
        check(t.reads.size() == 5,
              "ASL abs,X same page: 5 reads (opcode, lo, hi, dummy, real)");
        // Reads: opcode $0202, lo $0203, hi $0204, dummy $2002, real $2002.
        check(t.reads[3].a == 0x2002, "dummy @ $2002 (same-page RMW)");
        check(t.reads[4].a == 0x2002, "real @ $2002 (same-page RMW)");
        // Writes: dummy (original 0x81) then final (0x02, carry out).
        check(t.writes.size() == 2, "RMW same-page: 2 writes (dummy, final)");
        check(t.writes[0].a == 0x2002 && t.writes[0].v == 0x81,
              "RMW dummy write of original at $2002");
        check(t.writes[1].a == 0x2002 && t.writes[1].v == 0x02,
              "RMW final write at $2002 = $02 (shifted)");
        check((cpu.registers().p & 0x01) != 0, "carry set from bit 7");
    }
    // ASL $20F2,X with X=0x10 -> effective $2102, crossed. RMW abs,X is 7
    // cycles: opcode, lo, hi, dummy read at uncorrected high $2002, then
    // real read/write at $2102.
    {
        Trace t;
        bluenes::Cpu cpu;
        setup(cpu, t, {0xA2, 0x10, 0x1E, 0xF2, 0x20});
        t.mem[0x2002] = 0xAA;
        t.mem[0x2102] = 0x41;
        cpu.step();  // LDX #$10
        t.clear();
        cpu.step();  // ASL $20F2,X crossing
        check(t.reads.size() == 5,
              "ASL abs,X crossing: 5 reads (opcode, lo, hi, dummy, real)");
        check(t.reads[3].a == 0x2002, "dummy @ $2002 (crossed RMW)");
        check(t.reads[4].a == 0x2102, "real @ $2102 (crossed RMW)");
        check(t.writes.size() == 2, "RMW crossing: 2 writes");
        check(t.writes[0].a == 0x2102 && t.writes[0].v == 0x41,
              "RMW dummy write original at $2102");
        check(t.writes[1].a == 0x2102 && t.writes[1].v == 0x82,
              "RMW final write $82 at $2102 (shifted)");
    }
}

}  // namespace

int main() {
    test_absx_crossing_lda();
    test_absx_same_page_lda();
    test_absx_crossing_sta();
    test_absx_same_page_sta();
    test_absy_crossing_lda();
    test_indy_crossing_lda_with_pointer_wrap();
    test_indy_same_page_sta();
    test_absx_rmw_same_page_and_crossing();
    if (failures != 0) {
        std::cerr << "cpu_indexed_dummy_bus_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "cpu_indexed_dummy_bus_test: PASS\n";
    return 0;
}