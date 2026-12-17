#include "bluenes/cpu.hpp"

#include <cstdint>
#include <iostream>
#include <string>

namespace {

int failures = 0;
void check(bool cond, const std::string& msg) {
    if (!cond) { std::cerr << "FAIL: " << msg << "\n"; ++failures; }
}

struct Mem {
    std::uint8_t m[65536] = {};
    std::uint8_t read(std::uint16_t a) { return m[a]; }
    void write(std::uint16_t a, std::uint8_t v) { m[a] = v; }
};

void attach(bluenes::Cpu& c, Mem& m) {
    c.attach([&m](std::uint16_t a) { return m.read(a); },
             [&m](std::uint16_t a, std::uint8_t v) { m.write(a, v); });
}

void setup(Mem& m, std::uint16_t pc, std::uint8_t a_in, std::uint8_t imm,
           bool carry_in, bool d_flag) {
    // LDA #a_in ; [SEC/CLC] ; [SED/CLD] ; ARR #imm  -- but to keep the
    // measured step to exactly one ARR we set A and flags via direct
    // register writes? We do not have accessors for direct A/P. Use a
    // short program: LDA #a_in ; SEC/CLC ; SED/CLD ; ARR #imm, and measure
    // the delta of the ARR step only.
    std::size_t p = pc;
    m.m[p++] = 0xA9; m.m[p++] = a_in;                    // LDA #a_in
    if (carry_in) { m.m[p++] = 0x38; }                   // SEC
    else          { m.m[p++] = 0x18; }                   // CLC
    if (d_flag)   { m.m[p++] = 0xF8; }                   // SED
    else          { m.m[p++] = 0xD8; }                   // CLD
    m.m[p++] = 0x6B; m.m[p++] = imm;                     // ARR #imm
    m.m[0xFFFC] = static_cast<std::uint8_t>(pc & 0xFF);
    m.m[0xFFFD] = static_cast<std::uint8_t>((pc >> 8) & 0xFF);
}

// Run the setup prefix (LDA, SEC/CLC, SED/CLD), then measure the ARR step.
struct Result {
    std::uint8_t a;
    bool c;
    bool v;
    bool n;
    bool z;
    std::uint64_t arr_cycles;
};

Result run_arr(std::uint8_t a_in, std::uint8_t imm, bool carry_in, bool d_flag) {
    Mem m;
    bluenes::Cpu cpu;
    attach(cpu, m);
    const std::uint16_t pc = 0x0200;
    setup(m, pc, a_in, imm, carry_in, d_flag);
    cpu.reset();
    // Step the prefix: LDA (2 cycles), then one of SEC/CLC (2), then one of
    // SED/CLD (2). That is 3 instructions / 6 cycles.
    cpu.step();  // LDA
    cpu.step();  // SEC/CLC
    cpu.step();  // SED/CLD
    // Now at ARR. Measure.
    const std::uint64_t before = cpu.cycles();
    cpu.step();
    const std::uint64_t delta = cpu.cycles() - before;
    Result r;
    r.a = cpu.registers().a;
    r.c = (cpu.registers().p & 0x01) != 0;
    r.v = (cpu.registers().p & 0x40) != 0;
    r.n = (cpu.registers().p & 0x80) != 0;
    r.z = (cpu.registers().p & 0x02) != 0;
    r.arr_cycles = delta;
    return r;
}

void test_rom_vector_1() {
    // A=EE, imm=F2, C=0 -> A=71, C=1, V=0. D=0.
    const Result r = run_arr(0xEE, 0xF2, false, false);
    check(r.a == 0x71, "A=EE & F2 = E2, ROR(C=0) -> 71");
    check(r.c, "C set from rotated bit 6");
    check(!r.v, "V clear (rotated bits 6 and 5 equal)");
    check(r.arr_cycles == 2, "ARR immediate is 2 cycles");
}

void test_rom_vector_2() {
    // A=F3, imm=4F, C=1 -> A=A1, C=0, V=1, N=1. D=0.
    const Result r = run_arr(0xF3, 0x4F, true, false);
    check(r.a == 0xA1, "A=F3 & 4F = 43, ROR(C=1) -> A1");
    check(!r.c, "C clear (rotated bit 6 clear)");
    check(r.v, "V set (rotated bits 6 and 5 differ)");
    check(r.n, "N set from rotated bit 7");
    check(r.arr_cycles == 2, "ARR immediate is 2 cycles");
}

void test_d_flag_ignored() {
    // Same as vector 1 but with D set: ARR must behave identically to D=0
    // (NES 2A03 decimal mode is disabled; D is stored but does not drive
    // the ARR arithmetic).
    const Result r = run_arr(0xEE, 0xF2, false, true);
    check(r.a == 0x71, "A=71 with D set (D has no effect)");
    check(r.c, "C same as D=0 case");
    check(!r.v, "V same as D=0 case");
    check(r.arr_cycles == 2, "ARR immediate is 2 cycles with D set");
}

void test_carry_in_affects_rotate_but_not_result_carry() {
    // A=EE & F2 = E2 (binary 11100010). C_in=1 -> ROR = F1.
    // Rotated bit 6 = 1 (0xF1 bit 6 is set) -> C_out=1.
    // V = bit6 xor bit5 = 1 xor 1 = 0.
    {
        const Result r = run_arr(0xEE, 0xF2, true, false);
        check(r.a == 0xF1, "C_in=1 rotates incoming carry into bit 7");
        check(r.c, "C_out from rotated bit 6 (set)");
        check(!r.v, "V clear when bits 6,5 equal");
    }
    // A=EE & F2 = E2, C_in=0 -> ROR = 71. Rotated bit 6 = 1, C_out=1.
    // Already covered above; add a case where the two rotate outcomes give
    // different C_out so the test is meaningful.
    // A=AA & 55 = 00. C_in=1 -> ROR = 80. bit6=0 -> C_out=0; V=0; N=1.
    {
        const Result r = run_arr(0xAA, 0x55, true, false);
        check(r.a == 0x80, "A=AA&55=00, ROR(C=1)=80");
        check(!r.c, "C_out from rotated bit 6 (clear)");
        check(r.n, "N set from rotated bit 7");
    }
    // A=AA & 55 = 00. C_in=0 -> ROR = 00. bit6=0 -> C_out=0; V=0; Z=1.
    {
        const Result r = run_arr(0xAA, 0x55, false, false);
        check(r.a == 0x00, "A=AA&55=00, ROR(C=0)=00");
        check(!r.c, "C_out clear");
        check(r.z, "Z set for result 00");
    }
}

void test_masked_independent_of_inputs() {
    // The AND happens before the rotate, so bits of A that are masked out
    // by imm do not affect the result and do not affect C/V/N/Z.
    const Result r1 = run_arr(0xFF, 0x00, false, false);
    check(r1.a == 0x00, "A=FF & 00 = 00, ROR(C=0) = 00");
    check(!r1.c && !r1.v && r1.z, "flags from zero result");

    const Result r2 = run_arr(0x00, 0xFF, true, false);
    check(r2.a == 0x80, "A=00 & FF = 00, ROR(C=1) = 80");
    check(!r2.c, "C_out clear (rotated bit 6 = 0)");
    check(r2.n, "N set");
}

}  // namespace

int main() {
    test_rom_vector_1();
    test_rom_vector_2();
    test_d_flag_ignored();
    test_carry_in_affects_rotate_but_not_result_carry();
    test_masked_independent_of_inputs();
    if (failures != 0) {
        std::cerr << "arr_opcode_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "arr_opcode_test: PASS\n";
    return 0;
}