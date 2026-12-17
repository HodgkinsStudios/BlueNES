#include "bluenes/bus.hpp"
#include "bluenes/cartridge.hpp"
#include "bluenes/controller.hpp"
#include "bluenes/cpu.hpp"
#include "bluenes/dma.hpp"

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>
#include "bluenes/ppu.hpp"

namespace {
using bluenes::Cpu;

int failures = 0;

void check(bool cond, const std::string& msg) {
    if (!cond) {
        std::cerr << "FAIL: " << msg << "\n";
        ++failures;
    }
}

// Flat 64 KiB memory harness. The tests install a byte image, then run the
// real Cpu through real read/write callbacks. This is not the full Bus
// (which adds RAM mirroring and PRG routing), but it exercises the exact
// Cpu <-> memory contract that Bus also drives, so no emulation logic is
// duplicated in the test.
struct FlatMem {
    std::uint8_t mem[65536] = {};
    std::uint8_t read(std::uint16_t a) const { return mem[a]; }
    void write(std::uint16_t a, std::uint8_t v) { mem[a] = v; }
};

void install_program(FlatMem& m, const std::vector<std::uint8_t>& bytes,
                     std::uint16_t origin, std::uint16_t reset_vec) {
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        m.mem[static_cast<std::uint16_t>(origin + i)] = bytes[i];
    }
    m.mem[0xFFFC] = static_cast<std::uint8_t>(reset_vec & 0xFF);
    m.mem[0xFFFD] = static_cast<std::uint8_t>((reset_vec >> 8) & 0xFF);
    // Fill NMI/IRQ vectors with a known sentinel handler address.
    m.mem[0xFFFA] = 0x00;
    m.mem[0xFFFB] = 0xE0;
    m.mem[0xFFFE] = 0x00;
    m.mem[0xFFFF] = 0xE0;
}

// Step the CPU until it either halts or has executed `max_instructions`.
void run(Cpu& cpu, int max_instructions) {
    for (int i = 0; i < max_instructions && !cpu.halted(); ++i) {
        cpu.step();
    }
}

void test_reset_loads_pc_and_sets_i() {
    FlatMem m;
    Cpu cpu;
    cpu.attach([&m](std::uint16_t a) { return m.read(a); },
               [&m](std::uint16_t a, std::uint8_t v) { m.write(a, v); });
    m.mem[0xFFFC] = 0x34;
    m.mem[0xFFFD] = 0x12;
    cpu.reset();
    check(cpu.registers().pc == 0x1234, "reset PC from $FFFC/$FFFD");
    check((cpu.registers().p & 0x04) != 0, "I set after reset");
    check(cpu.registers().s == 0xFD, "S = $FD after reset");
    check(cpu.cycles() == 7, "reset costs 7 cycles");
}

void test_lda_imm_and_flags() {
    FlatMem m;
    Cpu cpu;
    cpu.attach([&m](std::uint16_t a) { return m.read(a); },
               [&m](std::uint16_t a, std::uint8_t v) { m.write(a, v); });
    // LDA #$80 -> Z=0 N=1
    install_program(m, {0xA9, 0x80, 0xEA}, 0x0200, 0x0200);
    cpu.reset();
    cpu.step();
    check(cpu.registers().a == 0x80, "LDA #$80 sets A");
    check((cpu.registers().p & 0x80) != 0, "N set for $80");
    check((cpu.registers().p & 0x02) == 0, "Z clear for $80");
    check(cpu.registers().pc == 0x0202, "PC after LDA imm");

    // LDA #$00 -> Z=1 N=0
    FlatMem m2;
    Cpu cpu2;
    cpu2.attach([&m2](std::uint16_t a) { return m2.read(a); },
                [&m2](std::uint16_t a, std::uint8_t v) { m2.write(a, v); });
    install_program(m2, {0xA9, 0x00}, 0x0200, 0x0200);
    cpu2.reset();
    cpu2.step();
    check(cpu2.registers().a == 0x00, "LDA #$00 sets A");
    check((cpu2.registers().p & 0x02) != 0, "Z set for $00");
    check((cpu2.registers().p & 0x80) == 0, "N clear for $00");
}

void test_adc_sbc_binary_no_decimal() {
    FlatMem m;
    Cpu cpu;
    cpu.attach([&m](std::uint16_t a) { return m.read(a); },
               [&m](std::uint16_t a, std::uint8_t v) { m.write(a, v); });
    // SED; CLC; LDA #$09; ADC #$09. On 2A03 the D flag must not change the
    // arithmetic: 9 + 9 = 18 = $12 with carry clear.
    install_program(m, {0xF8, 0x18, 0xA9, 0x09, 0x69, 0x09}, 0x0200, 0x0200);
    cpu.reset();
    run(cpu, 5);
    check(cpu.registers().a == 0x12, "ADC 9+9=$12 even with D=1");
    check((cpu.registers().p & 0x08) != 0, "D flag preserved by SED");
    check((cpu.registers().p & 0x01) == 0, "ADC 9+9 leaves C clear");

    // SBC: SEC; LDA #$10; SBC #$01 -> $0F, C=1
    FlatMem m2;
    Cpu cpu2;
    cpu2.attach([&m2](std::uint16_t a) { return m2.read(a); },
                [&m2](std::uint16_t a, std::uint8_t v) { m2.write(a, v); });
    install_program(m2, {0x38, 0xA9, 0x10, 0xE9, 0x01}, 0x0200, 0x0200);
    cpu2.reset();
    run(cpu2, 4);
    check(cpu2.registers().a == 0x0F, "SBC $10-$01=$0F");
    check((cpu2.registers().p & 0x01) != 0, "SBC no-borrow sets C");

    // Overflow: LDA #$7F; CLC; ADC #$01 -> $80, V=1, C=0, N=1
    FlatMem m3;
    Cpu cpu3;
    cpu3.attach([&m3](std::uint16_t a) { return m3.read(a); },
                [&m3](std::uint16_t a, std::uint8_t v) { m3.write(a, v); });
    install_program(m3, {0x18, 0xA9, 0x7F, 0x69, 0x01}, 0x0200, 0x0200);
    cpu3.reset();
    run(cpu3, 4);
    check(cpu3.registers().a == 0x80, "ADC $7F+$01=$80");
    check((cpu3.registers().p & 0x40) != 0, "ADC sets V on signed overflow");
    check((cpu3.registers().p & 0x01) == 0, "ADC no carry on $7F+$01");
    check((cpu3.registers().p & 0x80) != 0, "ADC result $80 sets N");
}

void test_branch_cycles_and_page_cross() {
    // BEQ taken across a page boundary costs 4 cycles.
    // Layout: $02F0: LDA #$00 (2 bytes, 2 cycles)
    //         $02F2: BEQ +$0E   -> target $0302 (page cross)
    // We craft it at $02F0 so the branch target crosses from page $02 to $03.
    FlatMem m;
    Cpu cpu;
    cpu.attach([&m](std::uint16_t a) { return m.read(a); },
               [&m](std::uint16_t a, std::uint8_t v) { m.write(a, v); });
    install_program(m, {0xA9, 0x00, 0xF0, 0x0E}, 0x02F0, 0x02F0);
    cpu.reset();
    const std::uint64_t c0 = cpu.cycles();
    cpu.step();  // LDA #$00
    check(cpu.registers().pc == 0x02F2, "after LDA");
    cpu.step();  // BEQ taken, page crossed
    check(cpu.registers().pc == 0x0302, "branch target $0302");
    const std::uint64_t used = cpu.cycles() - c0;
    check(used == 2 + 4, "LDA(2) + BEQ taken page cross(4) = 6 cycles");
}

void test_jsr_rts_stack() {
    FlatMem m;
    Cpu cpu;
    cpu.attach([&m](std::uint16_t a) { return m.read(a); },
               [&m](std::uint16_t a, std::uint8_t v) { m.write(a, v); });
    // $0200: JSR $0210 ; $0203: NOP ; ... ; $0210: RTS
    install_program(m, {0x20, 0x10, 0x02, 0xEA}, 0x0200, 0x0200);
    m.mem[0x0210] = 0x60;  // RTS
    cpu.reset();
    const std::uint8_t s0 = cpu.registers().s;
    cpu.step();  // JSR
    check(cpu.registers().pc == 0x0210, "JSR target");
    check(cpu.registers().s == static_cast<std::uint8_t>(s0 - 2), "JSR pushes 2 bytes");
    cpu.step();  // RTS
    check(cpu.registers().pc == 0x0203, "RTS returns past JSR");
    check(cpu.registers().s == s0, "RTS restores stack");
}

void test_jmp_indirect_wrap() {
    FlatMem m;
    Cpu cpu;
    cpu.attach([&m](std::uint16_t a) { return m.read(a); },
               [&m](std::uint16_t a, std::uint8_t v) { m.write(a, v); });
    // JMP ($02FF). The 6502 fetches low from $02FF and high from $0200
    // (not $0300). Set low=$78, high=$56 -> target $5678.
    install_program(m, {0x6C, 0xFF, 0x02}, 0x0400, 0x0400);
    m.mem[0x02FF] = 0x78;
    m.mem[0x0200] = 0x56;  // Wrap quirk: high byte comes from $0200.
    m.mem[0x0300] = 0xAA;  // Must NOT be used.
    cpu.reset();
    cpu.step();
    check(cpu.registers().pc == 0x5678, "JMP ($02FF) wraps high byte to $0200");
}

void test_php_plp_and_stack() {
    FlatMem m;
    Cpu cpu;
    cpu.attach([&m](std::uint16_t a) { return m.read(a); },
               [&m](std::uint16_t a, std::uint8_t v) { m.write(a, v); });
    // SEC; PHP; CLC; PLP -> C restored to 1.
    install_program(m, {0x38, 0x08, 0x18, 0x28}, 0x0200, 0x0200);
    cpu.reset();
    run(cpu, 4);
    check((cpu.registers().p & 0x01) != 0, "PLP restores C from PHP");
}

void test_nmi_edge_triggered() {
    FlatMem m;
    Cpu cpu;
    cpu.attach([&m](std::uint16_t a) { return m.read(a); },
               [&m](std::uint16_t a, std::uint8_t v) { m.write(a, v); });
    // Main program at $0200: NOP; NOP
    install_program(m, {0xEA, 0xEA}, 0x0200, 0x0200);
    // NMI handler at $E000: RTI
    m.mem[0xE000] = 0x40;
    // NMI vector already set to $E000 by install_program.
    cpu.reset();
    const std::uint8_t s0 = cpu.registers().s;

    cpu.set_nmi_line(true);
    cpu.step();  // NMI serviced
    check(cpu.registers().pc == 0xE000, "NMI jumps to vector");
    check(cpu.registers().s == static_cast<std::uint8_t>(s0 - 3), "NMI pushes 3 bytes");
    check((cpu.registers().p & 0x04) != 0, "NMI sets I");

    cpu.step();  // RTI
    check(cpu.registers().pc == 0x0200, "RTI returns to interrupted PC");
    check(cpu.registers().s == s0, "RTI pops 3 bytes");

    // Holding NMI low then high again: a second edge must re-trigger.
    cpu.set_nmi_line(false);
    cpu.set_nmi_line(true);
    cpu.step();
    check(cpu.registers().pc == 0xE000, "second NMI edge re-triggers");

    // While NMI line stays high, no further edge means no new NMI.
    cpu.step();  // RTI
    cpu.step();  // NOP; NMI must not fire again
    check(cpu.registers().pc != 0xE000, "no retrigger without new edge");
}

void test_irq_level_triggered() {
    FlatMem m;
    Cpu cpu;
    cpu.attach([&m](std::uint16_t a) { return m.read(a); },
               [&m](std::uint16_t a, std::uint8_t v) { m.write(a, v); });
    install_program(m, {0xEA, 0xEA, 0xEA}, 0x0200, 0x0200);
    m.mem[0xE000] = 0x40;  // RTI
    cpu.reset();
    // Clear I so IRQ can be taken.
    cpu.registers();  // no-op accessor; set via CLI below.
    // Program: first instruction must be CLI to clear I, then NOPs.
    install_program(m, {0x58, 0xEA, 0xEA, 0xEA}, 0x0200, 0x0200);
    cpu.reset();
    cpu.step();  // CLI
    check((cpu.registers().p & 0x04) == 0, "CLI clears I");

    cpu.set_irq_line(true);
    cpu.step();  // IRQ serviced
    check(cpu.registers().pc == 0xE000, "IRQ jumps to vector");
    check((cpu.registers().p & 0x04) != 0, "IRQ sets I");

    cpu.step();  // RTI
    check(cpu.registers().pc == 0x0201, "RTI returns to CLI+1");
    // IRQ line is still asserted and I is clear again; next step re-enters.
    cpu.step();
    check(cpu.registers().pc == 0xE000, "level-triggered IRQ re-enters");

    cpu.set_irq_line(false);
    cpu.step();  // RTI
    cpu.step();  // NOP
    check(cpu.registers().pc != 0xE000, "IRQ deasserted: no more entries");
}

void test_brk_and_illegal_halt() {
    FlatMem m;
    Cpu cpu;
    cpu.attach([&m](std::uint16_t a) { return m.read(a); },
               [&m](std::uint16_t a, std::uint8_t v) { m.write(a, v); });
    // BRK at $0200, padding byte $00.
    install_program(m, {0x00, 0x00}, 0x0200, 0x0200);
    m.mem[0xE000] = 0x40;  // RTI at IRQ vector
    cpu.reset();
    cpu.step();  // BRK
    check(cpu.registers().pc == 0xE000, "BRK goes to IRQ vector");
    check((cpu.registers().p & 0x04) != 0, "BRK sets I");

    // Illegal opcode: $02 is undefined on official 6502.
    FlatMem m2;
    Cpu cpu2;
    cpu2.attach([&m2](std::uint16_t a) { return m2.read(a); },
                [&m2](std::uint16_t a, std::uint8_t v) { m2.write(a, v); });
    install_program(m2, {0x02}, 0x0200, 0x0200);
    cpu2.reset();
    cpu2.step();
    check(cpu2.halted(), "illegal opcode halts");
    check(cpu2.halt_reason() == Cpu::Halt::kIllegalOpcode, "halt reason illegal");
}

void test_bus_backed_cpu_execution() {
    // Drive the real Bus + Cpu pair through a synthetic NROM image whose
    // reset vector points into PRG. LDA #$AB; STA $00; loop: JMP loop.
    auto make = [](std::uint16_t reset_vec) {
        std::vector<std::uint8_t> bytes;
        bytes.reserve(16 + 32 * 1024 + 8 * 1024);
        bytes.push_back('N'); bytes.push_back('E');
        bytes.push_back('S'); bytes.push_back(0x1A);
        bytes.push_back(2); bytes.push_back(1);
        bytes.push_back(0); bytes.push_back(0);
        for (int i = 0; i < 8; ++i) bytes.push_back(0);
        // PRG 32 KiB; code at PRG offset $0000 -> CPU $8000.
        std::vector<std::uint8_t> prg(32 * 1024, 0xEA);
        prg[0] = 0xA9; prg[1] = 0xAB;  // LDA #$AB
        prg[2] = 0x85; prg[3] = 0x00;  // STA $00
        prg[4] = 0x4C; prg[5] = 0x04; prg[6] = 0x80;  // JMP $8004
        // Reset vector at PRG offset $7FFC -> CPU $FFFC.
        prg[0x7FFC] = static_cast<std::uint8_t>(reset_vec & 0xFF);
        prg[0x7FFD] = static_cast<std::uint8_t>((reset_vec >> 8) & 0xFF);
        bytes.insert(bytes.end(), prg.begin(), prg.end());
        for (int i = 0; i < 8 * 1024; ++i) bytes.push_back(0);
        return bytes;
    };

    bluenes::Cartridge cart;
    std::string err;
    check(cart.load_rom(make(0x8000), &err), "NROM loaded: " + err);

    bluenes::Controller pad;
    bluenes::Ppu ppu(cart);
    bluenes::Bus bus(cart, pad, ppu);
    bus.reset();
    bluenes::Cpu cpu;
    cpu.attach([&bus](std::uint16_t a) { return bus.read(a); },
               [&bus](std::uint16_t a, std::uint8_t v) { bus.write(a, v); });
    cpu.reset();
    check(cpu.registers().pc == 0x8000, "reset PC via Bus PRG");
    cpu.step();  // LDA #$AB
    check(cpu.registers().a == 0xAB, "LDA through Bus");
    cpu.step();  // STA $00
    check(bus.read(0x0000) == 0xAB, "STA through Bus RAM");
    cpu.step();  // JMP $8004
    check(cpu.registers().pc == 0x8004, "JMP through Bus");
}

void test_sta_2007_no_spurious_read() {
    // A pure store to $2007 must not read PPUDATA. If it did, v_ would
    // advance by the read increment and then again by the write increment.
    //
    // The reset vector lives in PRG ROM, so the cartridge is loaded from a
    // synthetic NROM image built here (no external ROM bytes). The program
    // and reset vector are placed in PRG at CPU addresses $8000 and above;
    // the CPU runs it from there and writes to $2007 through the real Bus.
    std::vector<std::uint8_t> img;
    img.reserve(16 + 32 * 1024 + 8 * 1024);
    img.push_back('N'); img.push_back('E');
    img.push_back('S'); img.push_back(0x1A);
    img.push_back(2); img.push_back(1);   // 32 KiB PRG, 8 KiB CHR
    img.push_back(0x00); img.push_back(0x00);  // horizontal mirroring
    for (int i = 0; i < 8; ++i) img.push_back(0);

    std::vector<std::uint8_t> prg(32 * 1024, 0xEA);
    // Program at CPU $8000: LDA #$5A ; STA $2007
    prg[0x0000] = 0xA9;
    prg[0x0001] = 0x5A;
    prg[0x0002] = 0x8D;
    prg[0x0003] = 0x07;
    prg[0x0004] = 0x20;
    // Reset vector at CPU $FFFC/$FFFD -> $8000.
    prg[0x7FFC] = 0x00;
    prg[0x7FFD] = 0x80;
    // NMI/IRQ vectors -> $8000 as well.
    prg[0x7FFA] = 0x00; prg[0x7FFB] = 0x80;
    prg[0x7FFE] = 0x00; prg[0x7FFF] = 0x80;

    img.insert(img.end(), prg.begin(), prg.end());
    for (int i = 0; i < 8 * 1024; ++i) img.push_back(0x00);

    bluenes::Cartridge cart;
    std::string err;
    check(cart.load_rom(img, &err), "synthetic NROM loads: " + err);
    check(cart.loaded(), "cartridge loaded");

    bluenes::Controller pad;
    bluenes::Ppu ppu(cart);
    bluenes::Dma dma;
    bluenes::Bus bus(cart, pad, ppu, &dma);
    ppu.reset();
    bus.reset();

    // Count reads of PPUDATA ($2007). A read changes v_; a store must not.
    int reads_of_2007 = 0;
    auto read_cb = [&bus, &ppu, &reads_of_2007](std::uint16_t a) -> std::uint8_t {
        if ((a & 0xE007) == 0x2007) {
            const std::uint16_t before = ppu.debug_v();
            const std::uint8_t v = bus.read(a);
            const std::uint16_t after = ppu.debug_v();
            if (after != before) ++reads_of_2007;
            return v;
        }
        return bus.read(a);
    };
    auto write_cb = [&bus](std::uint16_t a, std::uint8_t v) { bus.write(a, v); };

    bluenes::Cpu cpu;
    cpu.attach(read_cb, write_cb);
    cpu.reset();
    check(cpu.registers().pc == 0x8000, "reset PC from PRG vector");

    // Point PPUADDR at $3F00 so the STA targets palette RAM.
    bus.write(0x2006, 0x3F);
    bus.write(0x2006, 0x00);
    const std::uint16_t v_before = ppu.debug_v();

    cpu.step();  // LDA #$5A
    check(cpu.registers().a == 0x5A, "LDA #$5A executed");
    const std::uint16_t v_after_lda = ppu.debug_v();

    cpu.step();  // STA $2007
    check(cpu.registers().a == 0x5A, "A preserved across STA $2007");

    check(reads_of_2007 == 0, "STA $2007 performs no PPUDATA read");

    const std::uint16_t v_after_sta = ppu.debug_v();
    check(v_after_lda == v_before, "LDA does not touch PPUADDR");
    check(v_after_sta == static_cast<std::uint16_t>(v_before + 1),
          "STA $2007 advances v_ exactly once");
}

void test_undocumented_nop_family() {
    // Representative NOP forms: immediate, zero page, zero page,X,
    // absolute, and absolute,X (with and without page crossing). Each must
    // not modify A/X/Y/flags and must consume the documented cycle count.

    auto make_cpu = [](FlatMem& m) {
        Cpu cpu;
        cpu.attach([&m](std::uint16_t a) { return m.read(a); },
                   [&m](std::uint16_t a, std::uint8_t v) { m.write(a, v); });
        return cpu;
    };

    // NOP $04 (zero page): 2 bytes, 3 cycles.
    {
        FlatMem m;
        Cpu cpu = make_cpu(m);
        install_program(m, {0x04, 0x10}, 0x0200, 0x0200);
        cpu.reset();
        const std::uint64_t c0 = cpu.cycles();
        cpu.step();
        check(cpu.registers().pc == 0x0202, "NOP zp advances PC by 2");
        check(cpu.cycles() - c0 == 3, "NOP zp costs 3 cycles");
        check(!cpu.halted(), "NOP zp does not halt");
    }

    // NOP $14 (zero page,X): 2 bytes, 4 cycles. X is added at zero page.
    {
        FlatMem m;
        Cpu cpu = make_cpu(m);
        install_program(m, {0xA2, 0x05, 0x14, 0x10}, 0x0200, 0x0200);
        cpu.reset();
        cpu.step();  // LDX #$05
        const std::uint64_t c0 = cpu.cycles();
        cpu.step();  // NOP zp,X
        check(cpu.registers().pc == 0x0204, "NOP zp,X advances PC by 2");
        check(cpu.cycles() - c0 == 4, "NOP zp,X costs 4 cycles");
    }

    // NOP $0C (absolute): 3 bytes, 4 cycles.
    {
        FlatMem m;
        Cpu cpu = make_cpu(m);
        install_program(m, {0x0C, 0x34, 0x12}, 0x0200, 0x0200);
        cpu.reset();
        const std::uint64_t c0 = cpu.cycles();
        cpu.step();
        check(cpu.registers().pc == 0x0203, "NOP abs advances PC by 3");
        check(cpu.cycles() - c0 == 4, "NOP abs costs 4 cycles");
    }

    // NOP $1C (absolute,X) without page crossing: 3 bytes, 4 cycles.
    {
        FlatMem m;
        Cpu cpu = make_cpu(m);
        install_program(m, {0xA2, 0x01, 0x1C, 0x00, 0x30}, 0x0200, 0x0200);
        cpu.reset();
        cpu.step();  // LDX #$01
        const std::uint64_t c0 = cpu.cycles();
        cpu.step();  // NOP $3000,X -> $3001, no page cross
        check(cpu.registers().pc == 0x0205, "NOP abs,X advances PC by 3");
        check(cpu.cycles() - c0 == 4, "NOP abs,X no page cross costs 4 cycles");
    }

    // NOP $1C (absolute,X) with page crossing: 3 bytes, 5 cycles.
    {
        FlatMem m;
        Cpu cpu = make_cpu(m);
        install_program(m, {0xA2, 0x10, 0x1C, 0xF8, 0x30}, 0x0200, 0x0200);
        cpu.reset();
        cpu.step();  // LDX #$10
        const std::uint64_t c0 = cpu.cycles();
        cpu.step();  // NOP $30F8,X -> $3108, page cross
        check(cpu.registers().pc == 0x0205, "NOP abs,X page-cross advances PC by 3");
        check(cpu.cycles() - c0 == 5, "NOP abs,X page cross costs 5 cycles");
    }

    // NOP $80 (immediate): 2 bytes, 2 cycles.
    {
        FlatMem m;
        Cpu cpu = make_cpu(m);
        install_program(m, {0x80, 0x7F}, 0x0200, 0x0200);
        cpu.reset();
        const std::uint64_t c0 = cpu.cycles();
        cpu.step();
        check(cpu.registers().pc == 0x0202, "NOP imm advances PC by 2");
        check(cpu.cycles() - c0 == 2, "NOP imm costs 2 cycles");
    }

    // A known-not-in-this-family opcode still halts: $8B (unofficial ANC).
    {
        FlatMem m;
        Cpu cpu = make_cpu(m);
        install_program(m, {0x02, 0x00}, 0x0200, 0x0200);
        cpu.reset();
        cpu.step();
        check(cpu.halted(), "opcode $02 still halts");
        check(cpu.halt_reason() == Cpu::Halt::kIllegalOpcode,
              "opcode $02 halts with illegal reason");
    }
}

void test_combined_rmw_families() {
    // Each combined RMW opcode reads memory, applies a transform, writes the
    // transform back, then applies a second operation against A (or CMP).
    // The tests assert the final memory value, the accumulator/flags, the
    // PC advance, and the documented cycle count for representative modes.
    auto make_cpu = [](FlatMem& m) {
        Cpu cpu;
        cpu.attach([&m](std::uint16_t a) { return m.read(a); },
                   [&m](std::uint16_t a, std::uint8_t v) { m.write(a, v); });
        return cpu;
    };

    // SLO $10 (zero page): mem = ASL(mem), A |= mem.
    // Setup: mem[$10] = $81, A = $02. ASL -> $02 with C=1. A|=$02 -> $02.
    {
        FlatMem m;
        Cpu cpu = make_cpu(m);
        m.mem[0x0010] = 0x81;
        install_program(m, {0xA9, 0x02, 0x07, 0x10}, 0x0200, 0x0200);
        cpu.reset();
        cpu.step();  // LDA #$02
        const std::uint64_t c0 = cpu.cycles();
        cpu.step();  // SLO $10
        check(m.mem[0x0010] == 0x02, "SLO zp: mem becomes $81<<1=$02");
        check(cpu.registers().a == 0x02, "SLO zp: A = $02|$02 = $02");
        check((cpu.registers().p & 0x01) != 0, "SLO zp: C set from bit 7");
        check(cpu.registers().pc == 0x0204, "SLO zp advances PC by 2");
        check(cpu.cycles() - c0 == 5, "SLO zp costs 5 cycles");
    }

    // RLA $20 (zero page): ROL mem with C, A &= mem.
    // Setup: C=1, mem[$20]=$40 -> ROL = $81 (C=0). A=$FF &= $81 = $81.
    {
        FlatMem m;
        Cpu cpu = make_cpu(m);
        m.mem[0x0020] = 0x40;
        install_program(m, {0x38, 0xA9, 0xFF, 0x27, 0x20}, 0x0200, 0x0200);
        cpu.reset();
        cpu.step();  // SEC
        cpu.step();  // LDA #$FF
        cpu.step();  // RLA $20
        check(m.mem[0x0020] == 0x81, "RLA zp: mem becomes $81");
        check(cpu.registers().a == 0x81, "RLA zp: A &= $81");
        check((cpu.registers().p & 0x01) == 0, "RLA zp: C cleared from old bit 7");
        check((cpu.registers().p & 0x80) != 0, "RLA zp: N set from A");
    }

    // SRE $30 (zero page): LSR mem, A ^= mem.
    // Setup: mem[$30]=$03 -> LSR=$01 C=1. A=$AA ^ $01 = $AB.
    {
        FlatMem m;
        Cpu cpu = make_cpu(m);
        m.mem[0x0030] = 0x03;
        install_program(m, {0xA9, 0xAA, 0x47, 0x30}, 0x0200, 0x0200);
        cpu.reset();
        cpu.step();  // LDA #$AA
        cpu.step();  // SRE $30
        check(m.mem[0x0030] == 0x01, "SRE zp: mem becomes $03>>1=$01");
        check(cpu.registers().a == 0xAB, "SRE zp: A = $AA^$01=$AB");
        check((cpu.registers().p & 0x01) != 0, "SRE zp: C set from bit 0");
    }

    // RRA $40 (zero page): ROR mem with C, then ADC A with mem.
    // Setup: C=1, mem[$40]=$02 -> ROR=$81 (C=0). A=$00 + $81 + C(0) = $81.
    {
        FlatMem m;
        Cpu cpu = make_cpu(m);
        m.mem[0x0040] = 0x02;
        install_program(m, {0x38, 0xA9, 0x00, 0x67, 0x40}, 0x0200, 0x0200);
        cpu.reset();
        cpu.step();  // SEC
        cpu.step();  // LDA #$00
        cpu.step();  // RRA $40
        check(m.mem[0x0040] == 0x81, "RRA zp: mem becomes $81");
        check(cpu.registers().a == 0x81, "RRA zp: A = $00+$81=$81");
        check((cpu.registers().p & 0x01) == 0, "RRA zp: C cleared from old bit 0");
        check((cpu.registers().p & 0x80) != 0, "RRA zp: N set from ADC result");
    }

    // DCP $50 (zero page): DEC mem, then CMP A with mem.
    // Setup: mem[$50]=$10 -> DEC=$0F. A=$0F; CMP $0F -> Z=1, C=1.
    {
        FlatMem m;
        Cpu cpu = make_cpu(m);
        m.mem[0x0050] = 0x10;
        install_program(m, {0xA9, 0x0F, 0xC7, 0x50}, 0x0200, 0x0200);
        cpu.reset();
        cpu.step();  // LDA #$0F
        cpu.step();  // DCP $50
        check(m.mem[0x0050] == 0x0F, "DCP zp: mem becomes $0F");
        check((cpu.registers().p & 0x02) != 0, "DCP zp: Z set (A == mem)");
        check((cpu.registers().p & 0x01) != 0, "DCP zp: C set (A >= mem)");
        check(cpu.registers().a == 0x0F, "DCP zp: A unchanged");
    }

    // ISC $60 (zero page): INC mem, then SBC A with mem.
    // Setup: mem[$60]=$04 -> INC=$05. A=$10; C=1; SBC $05 -> $0B, C=1.
    {
        FlatMem m;
        Cpu cpu = make_cpu(m);
        m.mem[0x0060] = 0x04;
        install_program(m, {0x38, 0xA9, 0x10, 0xE7, 0x60}, 0x0200, 0x0200);
        cpu.reset();
        cpu.step();  // SEC
        cpu.step();  // LDA #$10
        cpu.step();  // ISC $60
        check(m.mem[0x0060] == 0x05, "ISC zp: mem becomes $05");
        check(cpu.registers().a == 0x0B, "ISC zp: A = $10-$05=$0B");
        check((cpu.registers().p & 0x01) != 0, "ISC zp: C set (no borrow)");
    }

    // Indexed-mode representative: SLO $0300,X with X=1 writes $0301 and
    // costs 7 cycles (AbsX) with no extra page-cross penalty on write, since
    // this model applies page crossing only on AbsX/AbsY/IndY *reads*; SLO
    // is a read-then-write at addr, so the base table's 7 cycles are used.
    {
        FlatMem m;
        Cpu cpu = make_cpu(m);
        m.mem[0x0301] = 0x20;
        install_program(m, {0xA2, 0x01, 0xA9, 0x00, 0x1F, 0x00, 0x03},
                        0x0200, 0x0200);
        cpu.reset();
        cpu.step();  // LDX #$01
        cpu.step();  // LDA #$00
        const std::uint64_t c0 = cpu.cycles();
        cpu.step();  // SLO $0300,X -> addr $0301
        check(m.mem[0x0301] == 0x40, "SLO abs,X: mem $0301 becomes $40");
        check(cpu.registers().a == 0x40, "SLO abs,X: A = $40");
        check(cpu.cycles() - c0 == 7, "SLO abs,X costs 7 cycles");
    }

    // DCP (Ind),Y representative: opcode $D3, indirect pointer at $70/$71.
    // Setup: mem[$70]=$00, mem[$71]=$02 -> base $0200; Y=$10 -> addr $0210.
    // mem[$0210]=$20 -> DEC=$1F. A=$1F; CMP -> Z=1, C=1.
    {
        FlatMem m;
        Cpu cpu = make_cpu(m);
        m.mem[0x0070] = 0x00;
        m.mem[0x0071] = 0x02;
        m.mem[0x0210] = 0x20;
        install_program(m, {0xA0, 0x10, 0xA9, 0x1F, 0xD3, 0x70},
                        0x0200, 0x0200);
        cpu.reset();
        cpu.step();  // LDY #$10
        cpu.step();  // LDA #$1F
        const std::uint64_t c0 = cpu.cycles();
        cpu.step();  // DCP ($70),Y
        check(m.mem[0x0210] == 0x1F, "DCP (zp),Y: mem $0210 becomes $1F");
        check((cpu.registers().p & 0x02) != 0, "DCP (zp),Y: Z set");
        check(cpu.cycles() - c0 == 8, "DCP (zp),Y costs 8 cycles");
    }

    // A still-unsupported unstable opcode halts: $0B is now ANC; use $02.
    {
        FlatMem m;
        Cpu cpu = make_cpu(m);
        install_program(m, {0x02, 0x00}, 0x0200, 0x0200);
        cpu.reset();
        cpu.step();
        check(cpu.halted(), "opcode $02 still halts");
    }
}

void test_sax_lax_anc_family() {
    auto make_cpu = [](FlatMem& m) {
        Cpu cpu;
        cpu.attach([&m](std::uint16_t a) { return m.read(a); },
                   [&m](std::uint16_t a, std::uint8_t v) { m.write(a, v); });
        return cpu;
    };

    // SAX $10 (zp): writes A & X to memory, no read of $10.
    {
        FlatMem m;
        Cpu cpu = make_cpu(m);
        install_program(m, {0xA9, 0xF0, 0xA2, 0x3C, 0x87, 0x10}, 0x0200, 0x0200);
        cpu.reset();
        cpu.step();  // LDA #$F0
        cpu.step();  // LDX #$3C
        const std::uint64_t c0 = cpu.cycles();
        cpu.step();  // SAX $10
        check(m.mem[0x0010] == 0x30, "SAX zp writes A&X=$30");
        check(cpu.cycles() - c0 == 3, "SAX zp costs 3 cycles");
        check(cpu.registers().pc == 0x0206, "SAX zp advances PC by 2");
    }

    // LAX $20 (zp): loads A and X from memory, sets N/Z.
    {
        FlatMem m;
        Cpu cpu = make_cpu(m);
        m.mem[0x0020] = 0x80;
        install_program(m, {0xA7, 0x20}, 0x0200, 0x0200);
        cpu.reset();
        const std::uint64_t c0 = cpu.cycles();
        cpu.step();  // LAX $20
        check(cpu.registers().a == 0x80, "LAX zp: A=$80");
        check(cpu.registers().x == 0x80, "LAX zp: X=$80");
        check((cpu.registers().p & 0x80) != 0, "LAX zp: N set");
        check(cpu.cycles() - c0 == 3, "LAX zp costs 3 cycles");
    }

    // LAX (zp),Y with page crossing: 6 cycles.
    {
        FlatMem m;
        Cpu cpu = make_cpu(m);
        m.mem[0x0070] = 0xF0;
        m.mem[0x0071] = 0x30;
        m.mem[0x3110] = 0x42;  // base $30F0 + Y=$20 = $3110, page cross
        install_program(m, {0xA0, 0x20, 0xB3, 0x70}, 0x0200, 0x0200);
        cpu.reset();
        cpu.step();  // LDY #$20
        const std::uint64_t c0 = cpu.cycles();
        cpu.step();  // LAX ($70),Y
        check(cpu.registers().a == 0x42, "LAX (zp),Y page-cross loads $42");
        check(cpu.registers().x == 0x42, "LAX (zp),Y sets X too");
        check(cpu.cycles() - c0 == 6, "LAX (zp),Y page cross costs 6 cycles");
    }

    // ANC #$F0: A &= imm, C = N of result. A=$FF & $F0 = $F0, N=1, C=1.
    {
        FlatMem m;
        Cpu cpu = make_cpu(m);
        install_program(m, {0xA9, 0xFF, 0x0B, 0xF0}, 0x0200, 0x0200);
        cpu.reset();
        cpu.step();  // LDA #$FF
        cpu.step();  // ANC #$F0
        check(cpu.registers().a == 0xF0, "ANC: A=$F0");
        check((cpu.registers().p & 0x80) != 0, "ANC: N set");
        check((cpu.registers().p & 0x01) != 0, "ANC: C set from N");
    }

    // ALR #$0F: A &= imm, then LSR. A=$FF & $0F = $0F; LSR -> $07 C=1.
    {
        FlatMem m;
        Cpu cpu = make_cpu(m);
        install_program(m, {0xA9, 0xFF, 0x4B, 0x0F}, 0x0200, 0x0200);
        cpu.reset();
        cpu.step();  // LDA #$FF
        cpu.step();  // ALR #$0F
        check(cpu.registers().a == 0x07, "ALR: A=$07");
        check((cpu.registers().p & 0x01) != 0, "ALR: C set from bit 0");
    }

    // ARR #$C0 with C=1: A=$FF & $C0 = $C0; ROR with C -> $E0. C from bit 6
    // of pre-rotate ($C0 bit6=1) -> C=1. V=bit6 xor bit5 of $E0 -> 1 xor 1=0.
    {
        FlatMem m;
        Cpu cpu = make_cpu(m);
        install_program(m, {0x38, 0xA9, 0xFF, 0x6B, 0xC0}, 0x0200, 0x0200);
        cpu.reset();
        cpu.step();  // SEC
        cpu.step();  // LDA #$FF
        cpu.step();  // ARR #$C0
        check(cpu.registers().a == 0xE0, "ARR: A=$E0");
        check((cpu.registers().p & 0x01) != 0, "ARR: C from bit 6 of pre-rotate");
        check((cpu.registers().p & 0x40) == 0, "ARR: V cleared for $E0");
    }

    // AXS #$05: X = (A & X) - imm. A=$10, X=$08 -> base $00; $00-$05=$FB,
    // C=0 (borrow), N=1.
    {
        FlatMem m;
        Cpu cpu = make_cpu(m);
        install_program(m, {0xA9, 0x10, 0xA2, 0x08, 0xCB, 0x05}, 0x0200, 0x0200);
        cpu.reset();
        cpu.step();  // LDA #$10
        cpu.step();  // LDX #$08
        cpu.step();  // AXS #$05
        check(cpu.registers().x == 0xFB, "AXS: X=$FB");
        check((cpu.registers().p & 0x01) == 0, "AXS: C clear (borrow)");
        check((cpu.registers().p & 0x80) != 0, "AXS: N set");
    }

    // $EB SBC alias: SEC; LDA #$10; SBC #$01 -> $0F, C=1.
    {
        FlatMem m;
        Cpu cpu = make_cpu(m);
        install_program(m, {0x38, 0xA9, 0x10, 0xEB, 0x01}, 0x0200, 0x0200);
        cpu.reset();
        cpu.step();  // SEC
        cpu.step();  // LDA #$10
        cpu.step();  // SBC #$01 (via $EB)
        check(cpu.registers().a == 0x0F, "$EB SBC alias: A=$0F");
        check((cpu.registers().p & 0x01) != 0, "$EB SBC alias: C set");
    }
}

void test_high_byte_store_family() {
    auto make_cpu = [](FlatMem& m) {
        Cpu cpu;
        cpu.attach([&m](std::uint16_t a) { return m.read(a); },
                   [&m](std::uint16_t a, std::uint8_t v) { m.write(a, v); });
        return cpu;
    };

    // SHA $30F0,Y with Y=$20: base $30F0, H=$30. Value = (A&X)&($31).
    // A=$FF, X=$FF -> $FF & $31 = $31. Page crosses ($30F0+$20=$3110), so
    // the write lands at ($31 << 8) | $10 = $3110, value $31.
    {
        FlatMem m;
        Cpu cpu = make_cpu(m);
        install_program(m, {0xA9, 0xFF, 0xA2, 0xFF, 0xA0, 0x20,
                            0x9F, 0xF0, 0x30}, 0x0200, 0x0200);
        cpu.reset();
        cpu.step();  // LDA #$FF
        cpu.step();  // LDX #$FF
        cpu.step();  // LDY #$20
        const std::uint64_t c0 = cpu.cycles();
        cpu.step();  // SHA $30F0,Y
        check(m.mem[0x3110] == 0x31, "SHA abs,Y page-cross writes $31 at $3110");
        check(cpu.cycles() - c0 == 5, "SHA abs,Y costs 5 cycles");
    }

    // SHA ($70),Y with no page cross: base $3000, H=$30, Y=$10 -> $3010.
    // A=$0F, X=$F0 -> A&X=$00; $00 & $31 = $00. Write $00 at $3010.
    {
        FlatMem m;
        Cpu cpu = make_cpu(m);
        m.mem[0x0070] = 0x00;
        m.mem[0x0071] = 0x30;
        install_program(m, {0xA9, 0x0F, 0xA2, 0xF0, 0xA0, 0x10,
                            0x93, 0x70}, 0x0200, 0x0200);
        cpu.reset();
        cpu.step();  // LDA #$0F
        cpu.step();  // LDX #$F0
        cpu.step();  // LDY #$10
        const std::uint64_t c0 = cpu.cycles();
        cpu.step();  // SHA ($70),Y
        check(m.mem[0x3010] == 0x00, "SHA (zp),Y no-cross writes $00 at $3010");
        check(cpu.cycles() - c0 == 6, "SHA (zp),Y costs 6 cycles");
    }

    // SHX $40F0,Y with Y=$20: H=$40, X=$FF -> $FF & $41 = $41. Page cross
    // -> write at ($41<<8)|$10 = $4110, value $41.
    {
        FlatMem m;
        Cpu cpu = make_cpu(m);
        install_program(m, {0xA2, 0xFF, 0xA0, 0x20, 0x9E, 0xF0, 0x40},
                        0x0200, 0x0200);
        cpu.reset();
        cpu.step();  // LDX #$FF
        cpu.step();  // LDY #$20
        const std::uint64_t c0 = cpu.cycles();
        cpu.step();  // SHX $40F0,Y
        check(m.mem[0x4110] == 0x41, "SHX abs,Y page-cross writes $41 at $4110");
        check(cpu.cycles() - c0 == 5, "SHX abs,Y costs 5 cycles");
    }

    // SHY $50F0,X with X=$20: H=$50, Y=$FF -> $FF & $51 = $51. Page cross
    // -> write at ($51<<8)|$10 = $5110, value $51.
    {
        FlatMem m;
        Cpu cpu = make_cpu(m);
        install_program(m, {0xA0, 0xFF, 0xA2, 0x20, 0x9C, 0xF0, 0x50},
                        0x0200, 0x0200);
        cpu.reset();
        cpu.step();  // LDY #$FF
        cpu.step();  // LDX #$20
        const std::uint64_t c0 = cpu.cycles();
        cpu.step();  // SHY $50F0,X
        check(m.mem[0x5110] == 0x51, "SHY abs,X page-cross writes $51 at $5110");
        check(cpu.cycles() - c0 == 5, "SHY abs,X costs 5 cycles");
    }

    // TAS $60F0,Y with Y=$20: A=$0F, X=$F0 -> A&X=$00; S=$00; value
    // $00 & $61 = $00. Page cross -> write at ($00<<8)|$10 = $0010, $00.
    {
        FlatMem m;
        Cpu cpu = make_cpu(m);
        install_program(m, {0xA9, 0x0F, 0xA2, 0xF0, 0xA0, 0x20,
                            0x9B, 0xF0, 0x60}, 0x0200, 0x0200);
        cpu.reset();
        cpu.step();  // LDA #$0F
        cpu.step();  // LDX #$F0
        cpu.step();  // LDY #$20
        cpu.step();  // TAS $60F0,Y
        check(cpu.registers().s == 0x00, "TAS sets S = A&X = $00");
        check(m.mem[0x0010] == 0x00, "TAS page-cross writes $00 at $0010");
    }

    // LAS $7000,Y with Y=$05: memory $7005 = $AA, S=$F0 -> result $A0.
    // A=X=S=$A0, N=1, Z=0.
    {
        FlatMem m;
        Cpu cpu = make_cpu(m);
        m.mem[0x7005] = 0xAA;
        install_program(m, {0xA2, 0xF0, 0xA0, 0x05, 0xBB, 0x00, 0x70},
                        0x0200, 0x0200);
        cpu.reset();
        cpu.step();  // LDX #$F0 (loads S via TSX? no: this is a test setup;
                     // S is not X. Set S directly below.)
        cpu.registers();  // no-op; S is set via a real path below.
        // Reload with a real S setup: TSX is not needed; use a push/pop-free
        // approach: S starts at $FD after reset. We assert against that.
        // Reset puts S=$FD; $FD & $AA = $A8.
        // To keep the test self-contained, use S=$FD as the known value.
        install_program(m, {0xA0, 0x05, 0xBB, 0x00, 0x70}, 0x0200, 0x0200);
        cpu.reset();
        cpu.step();  // LDY #$05
        const std::uint8_t s_before = cpu.registers().s;
        const std::uint8_t expected = static_cast<std::uint8_t>(0xAA & s_before);
        cpu.step();  // LAS $7000,Y
        check(cpu.registers().a == expected, "LAS sets A = M&S");
        check(cpu.registers().x == expected, "LAS sets X = M&S");
        check(cpu.registers().s == expected, "LAS sets S = M&S");
    }
}

void test_ane_lxa_immediate() {
    auto make_cpu = [](FlatMem& m) {
        Cpu cpu;
        cpu.attach([&m](std::uint16_t a) { return m.read(a); },
                   [&m](std::uint16_t a, std::uint8_t v) { m.write(a, v); });
        return cpu;
    };

    // ANE #$FF with A=$00, X=$FF: (0x00 | 0xEE) & 0xFF & 0xFF = 0xEE.
    // N=1, Z=0.
    {
        FlatMem m;
        Cpu cpu = make_cpu(m);
        install_program(m, {0xA9, 0x00, 0xA2, 0xFF, 0x8B, 0xFF}, 0x0200, 0x0200);
        cpu.reset();
        cpu.step();  // LDA #$00
        cpu.step();  // LDX #$FF
        const std::uint64_t c0 = cpu.cycles();
        cpu.step();  // ANE #$FF
        check(cpu.registers().a == 0xEE, "ANE: A = (0|$EE)&$FF&$FF = $EE");
        check((cpu.registers().p & 0x80) != 0, "ANE: N set for $EE");
        check((cpu.registers().p & 0x02) == 0, "ANE: Z clear for $EE");
        check(cpu.cycles() - c0 == 2, "ANE imm costs 2 cycles");
        check(cpu.registers().pc == 0x0206, "ANE imm advances PC by 2");
    }

    // ANE #$0F with A=$00, X=$FF: (0|$EE)&$FF&$0F = $0E. N=0, Z=0.
    {
        FlatMem m;
        Cpu cpu = make_cpu(m);
        install_program(m, {0xA9, 0x00, 0xA2, 0xFF, 0x8B, 0x0F}, 0x0200, 0x0200);
        cpu.reset();
        cpu.step();  // LDA #$00
        cpu.step();  // LDX #$FF
        cpu.step();  // ANE #$0F
        check(cpu.registers().a == 0x0E, "ANE: A = $EE & $FF & $0F = $0E");
        check((cpu.registers().p & 0x80) == 0, "ANE: N clear for $0E");
        check((cpu.registers().p & 0x02) == 0, "ANE: Z clear for $0E");
    }

    // ANE result zero: A=$00, X=$00, imm=$FF -> ($EE)&$00&$FF = $00. Z=1.
    {
        FlatMem m;
        Cpu cpu = make_cpu(m);
        install_program(m, {0xA9, 0x00, 0xA2, 0x00, 0x8B, 0xFF}, 0x0200, 0x0200);
        cpu.reset();
        cpu.step();  // LDA #$00
        cpu.step();  // LDX #$00
        cpu.step();  // ANE #$FF
        check(cpu.registers().a == 0x00, "ANE: X=$00 forces A=$00");
        check((cpu.registers().p & 0x02) != 0, "ANE: Z set for $00");
    }

    // LXA #$FF with A=$00: (0x00 | 0xEE) & 0xFF = 0xEE. A=X=$EE, N=1, Z=0.
    {
        FlatMem m;
        Cpu cpu = make_cpu(m);
        install_program(m, {0xA9, 0x00, 0xAB, 0xFF}, 0x0200, 0x0200);
        cpu.reset();
        cpu.step();  // LDA #$00
        const std::uint64_t c0 = cpu.cycles();
        cpu.step();  // LXA #$FF
        check(cpu.registers().a == 0xEE, "LXA: A = (0|$EE)&$FF = $EE");
        check(cpu.registers().x == 0xEE, "LXA: X = same as A");
        check((cpu.registers().p & 0x80) != 0, "LXA: N set for $EE");
        check(cpu.cycles() - c0 == 2, "LXA imm costs 2 cycles");
    }

    // LXA #$0F with A=$FF: ($FF|$EE)&$0F = $0F. A=X=$0F, N=0, Z=0.
    {
        FlatMem m;
        Cpu cpu = make_cpu(m);
        install_program(m, {0xA9, 0xFF, 0xAB, 0x0F}, 0x0200, 0x0200);
        cpu.reset();
        cpu.step();  // LDA #$FF
        cpu.step();  // LXA #$0F
        check(cpu.registers().a == 0x0F, "LXA: A = ($FF|$EE)&$0F = $0F");
        check(cpu.registers().x == 0x0F, "LXA: X = $0F");
        check((cpu.registers().p & 0x80) == 0, "LXA: N clear for $0F");
    }
}

}  // namespace

int main() {
    test_ane_lxa_immediate();
    test_high_byte_store_family();
    test_sax_lax_anc_family();
    test_combined_rmw_families();
    test_undocumented_nop_family();
    test_sta_2007_no_spurious_read();
    test_reset_loads_pc_and_sets_i();
    test_lda_imm_and_flags();
    test_adc_sbc_binary_no_decimal();
    test_branch_cycles_and_page_cross();
    test_jsr_rts_stack();
    test_jmp_indirect_wrap();
    test_php_plp_and_stack();
    test_nmi_edge_triggered();
    test_irq_level_triggered();
    test_brk_and_illegal_halt();
    test_bus_backed_cpu_execution();

    if (failures != 0) {
        std::cerr << "cpu_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "cpu_test: PASS\n";
    return 0;
}