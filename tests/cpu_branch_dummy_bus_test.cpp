#include "bluenes/cpu.hpp"

#include <cstdint>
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
    std::uint8_t m[65536] = {};
    std::uint8_t read(std::uint16_t a) { reads.push_back({a, m[a]}); return m[a]; }
    void write(std::uint16_t a, std::uint8_t v) { writes.push_back({a, v}); m[a] = v; }
    void clear() { reads.clear(); writes.clear(); }
};

void attach(bluenes::Cpu& c, Trace& t) {
    c.attach([&t](std::uint16_t a) { return t.read(a); },
             [&t](std::uint16_t a, std::uint8_t v) { t.write(a, v); });
}

struct Result {
    std::vector<std::uint16_t> reads;
    std::uint64_t cycles;
    std::uint16_t pc_after;
};

// Place "LDA #imm ; BEQ disp" at `origin`. LDA sets Z; the branch is measured.
// imm == 0x00 -> Z=1 -> BEQ taken. imm == 0x01 -> Z=0 -> BEQ not taken.
// Displacement is applied to the post-operand PC (origin + 4).
Result run_branch(std::uint16_t origin, std::uint8_t imm, std::uint8_t disp) {
    Trace t;
    bluenes::Cpu cpu;
    attach(cpu, t);
    t.m[origin + 0] = 0xA9;      // LDA #imm
    t.m[origin + 1] = imm;
    t.m[origin + 2] = 0xF0;      // BEQ disp
    t.m[origin + 3] = disp;
    t.m[0xFFFC] = static_cast<std::uint8_t>(origin & 0xFF);
    t.m[0xFFFD] = static_cast<std::uint8_t>((origin >> 8) & 0xFF);
    cpu.reset();
    t.clear();
    cpu.step();  // LDA
    t.clear();
    const std::uint64_t before = cpu.cycles();
    cpu.step();  // BEQ
    const std::uint64_t delta = cpu.cycles() - before;
    Result r;
    for (const auto& rd : t.reads) r.reads.push_back(rd.a);
    r.cycles = delta;
    r.pc_after = cpu.registers().pc;
    return r;
}

void test_not_taken() {
    // Origin $0200: LDA #$01 (Z=0) ; BEQ +$10. BEQ not taken, PC = $0204.
    const Result r = run_branch(0x0200, 0x01, 0x10);
    check(r.cycles == 2, "not taken: 2 cycles");
    check(r.reads.size() == 2, "not taken: 2 reads (opcode, operand)");
    check(r.reads[0] == 0x0202, "not taken: opcode read at $0202");
    check(r.reads[1] == 0x0203, "not taken: operand read at $0203");
    check(r.pc_after == 0x0204, "not taken: PC = $0204");
}

void test_taken_same_page_forward() {
    // Origin $0200: LDA #$00 (Z=1) ; BEQ +$10. Post-operand PC = $0204.
    // Target = $0204 + $10 = $0214 (same page 0x02). No crossing.
    // Dummy read at post-operand PC $0204. 3 cycles.
    const Result r = run_branch(0x0200, 0x00, 0x10);
    check(r.cycles == 3, "taken same-page: 3 cycles");
    check(r.reads.size() == 3, "taken same-page: 3 reads");
    check(r.reads[0] == 0x0202, "taken same-page: opcode at $0202");
    check(r.reads[1] == 0x0203, "taken same-page: operand at $0203");
    check(r.reads[2] == 0x0204, "taken same-page: dummy at $0204");
    check(r.pc_after == 0x0214, "taken same-page: PC = $0214");
}

void test_taken_forward_cross() {
    // Origin $02F0: LDA #$00 ; BEQ +$12.
    // Post-operand PC = $02F0 + 4 = $02F4. Target = $02F4 + $12 = $0306.
    // Crossing: high($02F4) = 0x02, low($0306) = 0x06 -> dummy #2 at $0206.
    // 4 cycles.
    const Result r = run_branch(0x02F0, 0x00, 0x12);
    check(r.cycles == 4, "forward cross: 4 cycles");
    check(r.reads.size() == 4, "forward cross: 4 reads");
    check(r.reads[0] == 0x02F2, "forward cross: opcode at $02F2");
    check(r.reads[1] == 0x02F3, "forward cross: operand at $02F3");
    check(r.reads[2] == 0x02F4, "forward cross: dummy #1 at $02F4");
    check(r.reads[3] == 0x0206,
          "forward cross: dummy #2 at high($02F4)|low($0306) = $0206");
    check(r.pc_after == 0x0306, "forward cross: PC = $0306");
}

void test_taken_backward_cross() {
    // Origin $0300: LDA #$00 ; BEQ -$10 (disp = 0xF0).
    // Post-operand PC = $0300 + 4 = $0304. Target = $0304 + (-16) = $02F4.
    // Crossing: high($0304) = 0x03, low($02F4) = 0xF4 -> dummy #2 at $03F4.
    // 4 cycles.
    const Result r = run_branch(0x0300, 0x00, 0xF0);
    check(r.cycles == 4, "backward cross: 4 cycles");
    check(r.reads.size() == 4, "backward cross: 4 reads");
    check(r.reads[0] == 0x0302, "backward cross: opcode at $0302");
    check(r.reads[1] == 0x0303, "backward cross: operand at $0303");
    check(r.reads[2] == 0x0304, "backward cross: dummy #1 at $0304");
    check(r.reads[3] == 0x03F4,
          "backward cross: dummy #2 at high($0304)|low($02F4) = $03F4");
    check(r.pc_after == 0x02F4, "backward cross: PC = $02F4");
}

}  // namespace

int main() {
    test_not_taken();
    test_taken_same_page_forward();
    test_taken_forward_cross();
    test_taken_backward_cross();
    if (failures != 0) {
        std::cerr << "cpu_branch_dummy_bus_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "cpu_branch_dummy_bus_test: PASS\n";
    return 0;
}