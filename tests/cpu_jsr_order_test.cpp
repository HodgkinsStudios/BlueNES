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
    struct E { std::uint16_t a; std::uint8_t v; };
    std::vector<E> reads;
    std::vector<E> writes;
    std::uint8_t m[65536] = {};
    std::uint8_t read(std::uint16_t a) { reads.push_back({a, m[a]}); return m[a]; }
    void write(std::uint16_t a, std::uint8_t v) { writes.push_back({a, v}); m[a] = v; }
    void clear() { reads.clear(); writes.clear(); }
};

void attach(bluenes::Cpu& c, Trace& t) {
    c.attach([&t](std::uint16_t a) { return t.read(a); },
             [&t](std::uint16_t a, std::uint8_t v) { t.write(a, v); });
}

void test_jsr_ordinary() {
    Trace t;
    bluenes::Cpu cpu;
    attach(cpu, t);
    t.m[0x0200] = 0x20;  // JSR
    t.m[0x0201] = 0x34;  // lo
    t.m[0x0202] = 0x12;  // hi -> JSR $1234
    t.m[0xFFFC] = 0x00;
    t.m[0xFFFD] = 0x02;
    cpu.reset();
    t.clear();
    const std::uint64_t before = cpu.cycles();
    cpu.step();
    const std::uint64_t delta = cpu.cycles() - before;
    check(delta == 6, "JSR 6 cycles");
    check(t.reads.size() == 4, "JSR: 4 reads (op, lo, dummy stack, hi)");
    check(t.reads[0].a == 0x0200, "read[0] opcode $0200");
    check(t.reads[1].a == 0x0201, "read[1] low operand $0201");
    check(t.reads[2].a == 0x01FD, "read[2] dummy stack $01FD (pre-push S)");
    check(t.reads[3].a == 0x0202, "read[3] high operand $0202 (post-push)");
    check(t.writes.size() == 2, "JSR: 2 pushes");
    check(t.writes[0].a == 0x01FD && t.writes[0].v == 0x02,
          "push ret_hi $02 at $01FD");
    check(t.writes[1].a == 0x01FC && t.writes[1].v == 0x02,
          "push ret_lo $02 at $01FC");
    check(cpu.registers().pc == 0x1234, "PC = $1234");
    check(cpu.registers().s == 0x0FB, "S = $FB after 2 pushes");
}

void test_jsr_high_operand_aliases_stack() {
    // JSR at $01F8 (lo at $01F9, hi at $01FA) with S=$FA so the first push
    // lands at $01FA (overwriting the hi operand) and the second at $01F9
    // (overwriting the lo operand). Low operand is read before the pushes
    // (so lo = $34); the dummy stack read at pre-push S=$FA reads $12 from
    // $01FA; the high operand read happens after the pushes and sees the
    // pushed byte at $01FA.
    // Return address = $01FA (address of the JSR's last byte). Push high
    // byte then low byte: high = $01 at $01FA, low = $FA at $01F9.
    // Target high byte = pushed high at $01FA = $01. Target PC = lo $34 |
    // hi $01 << 8 = $0134.
    Trace t;
    bluenes::Cpu cpu;
    attach(cpu, t);
    t.m[0x01F4] = 0xA2;  // LDX #$FA
    t.m[0x01F5] = 0xFA;
    t.m[0x01F6] = 0x9A;  // TXS
    t.m[0x01F7] = 0xEA;  // NOP
    t.m[0x01F8] = 0x20;  // JSR
    t.m[0x01F9] = 0x34;  // lo operand
    t.m[0x01FA] = 0x12;  // hi operand (will be overwritten by push)
    t.m[0xFFFC] = 0xF4;
    t.m[0xFFFD] = 0x01;
    cpu.reset();
    t.clear();
    cpu.step();  // LDX #$FA
    cpu.step();  // TXS
    cpu.step();  // NOP
    check(cpu.registers().s == 0xFA, "S = $FA before JSR");
    check(cpu.registers().pc == 0x01F8, "PC = $01F8 before JSR");
    t.clear();
    const std::uint64_t before = cpu.cycles();
    cpu.step();  // JSR at $01F8
    const std::uint64_t delta = cpu.cycles() - before;
    check(delta == 6, "aliased JSR: 6 cycles");
    check(t.reads.size() == 4, "aliased JSR: 4 reads");
    check(t.reads[0].a == 0x01F8, "read[0] opcode $01F8");
    check(t.reads[1].a == 0x01F9, "read[1] lo $01F9 (original $34)");
    check(t.reads[1].v == 0x34, "lo read returns original $34 (before push)");
    check(t.reads[2].a == 0x01FA, "read[2] dummy stack $01FA");
    check(t.reads[2].v == 0x12, "dummy stack read returns original $12 (pre-push)");
    check(t.reads[3].a == 0x01FA, "read[3] hi $01FA (post-push)");
    check(t.reads[3].v == 0x01, "hi read returns pushed $01, not $12");
    check(t.writes.size() == 2, "aliased JSR: 2 pushes");
    check(t.writes[0].a == 0x01FA && t.writes[0].v == 0x01,
          "push ret_hi $01 at $01FA (overwrites hi operand)");
    check(t.writes[1].a == 0x01F9 && t.writes[1].v == 0xFA,
          "push ret_lo $FA at $01F9 (overwrites lo operand)");
    check(cpu.registers().pc == 0x0134,
          "PC = $0134 (lo $34 | pushed hi $01 << 8)");
    check(cpu.registers().s == 0xF8, "S = $F8 after 2 pushes");
}

void test_rts_returns_correctly() {
    Trace t;
    bluenes::Cpu cpu;
    attach(cpu, t);
    t.m[0x0200] = 0x20;  // JSR
    t.m[0x0201] = 0x34;
    t.m[0x0202] = 0x12;  // -> JSR $1234, return addr = $0202
    t.m[0x0203] = 0xEA;  // NOP at return site
    t.m[0x1234] = 0x60;  // RTS
    t.m[0xFFFC] = 0x00;
    t.m[0xFFFD] = 0x02;
    cpu.reset();
    t.clear();
    cpu.step();  // JSR
    check(cpu.registers().pc == 0x1234, "PC = $1234 after JSR");
    cpu.step();  // RTS
    check(cpu.registers().pc == 0x0203,
          "RTS returns to $0203 (after JSR high operand, +1)");
    check(cpu.registers().s == 0xFD, "S restored to $FD after RTS");
}

}  // namespace

int main() {
    test_jsr_ordinary();
    test_jsr_high_operand_aliases_stack();
    test_rts_returns_correctly();
    if (failures != 0) {
        std::cerr << "cpu_jsr_order_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "cpu_jsr_order_test: PASS\n";
    return 0;
}