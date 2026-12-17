#include "bluenes/mapper.hpp"

#include <cstdint>
#include <iostream>
#include <string>

namespace {

int failures = 0;

void check(bool cond, const std::string& msg) {
    if (!cond) {
        std::cerr << "FAIL: " << msg << "\n";
        ++failures;
    }
}

// Write a full 5-bit register value to the given target address, LSB first.
void write_reg(bluenes::Mmc1& m, std::uint16_t addr, std::uint8_t value) {
    for (int i = 0; i < 5; ++i) {
        m.write(addr, static_cast<std::uint8_t>((value >> i) & 0x01));
    }
}

void test_serial_register_bit_assembly() {
    bluenes::Mmc1 m;
    // Control register: write value $0F (binary 01111) to $8000.
    write_reg(m, 0x8000, 0x0F);
    check(m.control() == 0x0F, "control register takes 5-bit serial value $0F");
    check(m.mirroring() == bluenes::Mirroring::kHorizontal,
          "control bits 0-1 = 3 -> horizontal");
}

void test_serial_register_reset_bit() {
    bluenes::Mmc1 m;
    // Partial write: 3 bits clocked, then bit 7 set resets the shift register.
    m.write(0x8000, 1);
    m.write(0x8000, 1);
    m.write(0x8000, 1);
    m.write(0x8000, 0x80);  // reset serial
    // Now write a complete value; it must not include the earlier 3 bits.
    write_reg(m, 0x8000, 0x06);  // 00110: PRG mode 2, CHR mode 0, mirroring 2
    check(m.control() == 0x06, "reset bit discards partial serial bits");
}

void test_prg_modes() {
    bluenes::Mmc1 m;
    // PRG mode 0: 32 KiB window; control bits 2-3 = 0.
    write_reg(m, 0x8000, 0x00);
    write_reg(m, 0xE000, 0x04);  // bank $04, WRAM disabled
    check(m.prg_bank_at_8000() == 0x04, "mode 0: bank at $8000 is 4");
    check(m.prg_bank_at_c000() == 0x05, "mode 0: bank at $C000 is 5");

    // PRG mode 1: 32 KiB window; control bits 2-3 = 1.
    write_reg(m, 0x8000, 0x04);
    write_reg(m, 0xE000, 0x04);
    check(m.prg_bank_at_8000() == 0x05, "mode 1: bank at $8000 is 5");
    check(m.prg_bank_at_c000() == 0x04, "mode 1: bank at $C000 is 4");

    // PRG mode 2: fix first bank at $8000, switch $C000.
    write_reg(m, 0x8000, 0x08);
    write_reg(m, 0xE000, 0x06);
    check(m.prg_bank_at_8000() == 0x00, "mode 2: first bank fixed at $8000");
    check(m.prg_bank_at_c000() == 0x06, "mode 2: switched bank at $C000 is 6");

    // PRG mode 3: switch $8000, fix last bank at $C000.
    write_reg(m, 0x8000, 0x0C);
    write_reg(m, 0xE000, 0x06);
    check(m.prg_bank_at_8000() == 0x06, "mode 3: switched bank at $8000 is 6");
    check(m.prg_bank_at_c000() == 0x0F, "mode 3: last bank fixed at $C000");
}

void test_chr_modes() {
    bluenes::Mmc1 m;
    // CHR mode 0 (control bit 4 = 0): 8 KiB switchable, both halves from CHR reg 0.
    write_reg(m, 0x8000, 0x0E);   // PRG mode 3, CHR mode 0, mirroring 2
    write_reg(m, 0xA000, 0x08);   // CHR bank 8 (even)
    check(m.chr_bank_at_0000() == 0x08, "CHR 8KiB: $0000 bank is 8");
    check(m.chr_bank_at_1000() == 0x09, "CHR 8KiB: $1000 bank is 9");

    // CHR mode 1 (control bit 4 = 1): two 4 KiB banks.
    write_reg(m, 0x8000, 0x1E);   // PRG mode 3, CHR mode 1, mirroring 2
    write_reg(m, 0xA000, 0x03);   // CHR bank 0
    write_reg(m, 0xC000, 0x0A);   // CHR bank 1
    check(m.chr_bank_at_0000() == 0x03, "CHR 4KiB: $0000 bank is 3");
    check(m.chr_bank_at_1000() == 0x0A, "CHR 4KiB: $1000 bank is 10");
}

void test_mirroring() {
    bluenes::Mmc1 m;
    write_reg(m, 0x8000, 0x00);  // mode 0, mirroring 0 = one-screen lo
    check(m.mirroring() == bluenes::Mirroring::kOneScreenLo,
          "mirroring 0 = one-screen lower");
    write_reg(m, 0x8000, 0x01);  // one-screen hi
    check(m.mirroring() == bluenes::Mirroring::kOneScreenHi,
          "mirroring 1 = one-screen upper");
    write_reg(m, 0x8000, 0x02);  // vertical
    check(m.mirroring() == bluenes::Mirroring::kVertical,
          "mirroring 2 = vertical");
    write_reg(m, 0x8000, 0x03);  // horizontal
    check(m.mirroring() == bluenes::Mirroring::kHorizontal,
          "mirroring 3 = horizontal");
}

void test_wram_enable() {
    bluenes::Mmc1 m;
    // MMC1B polarity: PRG register bit 4 SET disables PRG RAM, CLEAR enables.
    // Reset value 0x00 therefore enables RAM.
    check(m.wram_enabled(), "WRAM enabled at reset (PRG bit 4 clear)");
    write_reg(m, 0xE000, 0x10);  // bit 4 set
    check(!m.wram_enabled(), "WRAM disabled when PRG bit 4 set");
    write_reg(m, 0xE000, 0x00);  // bit 4 clear again
    check(m.wram_enabled(), "WRAM re-enabled when PRG bit 4 cleared");
    write_reg(m, 0xE000, 0x12);  // bank 2, bit 4 set
    check(!m.wram_enabled(), "PRG 0x12 disables WRAM");
    write_reg(m, 0xE000, 0x02);  // bank 2, bit 4 clear
    check(m.wram_enabled(), "PRG 0x02 enables WRAM");
}

void test_adjacent_rmw_filtering() {
    bluenes::Mmc1 m;
    // Set control to a known baseline.
    write_reg(m, 0x8000, 0x03);
    check(m.control() == 0x03, "baseline control set");

    // Start a serial write of value $0C, then mark an RMW dummy pending on
    // the fifth bit. The fifth bit must be ignored.
    m.write(0x8000, 0);  // bit 0
    m.write(0x8000, 0);  // bit 1
    m.write(0x8000, 1);  // bit 2
    m.write(0x8000, 1);  // bit 3
    m.set_rmw_pending(true);
    m.write(0x8000, 0);  // bit 4 -- ignored
    m.set_rmw_pending(false);
    // Serial register still holds 4 bits; a fresh full write must succeed
    // only after the register is reset or the fifth bit arrives.
    // Complete the current register with a 5th bit; the write commits.
    m.write(0x8000, 0);  // bit 4 -> commits value $0C (bits: 0,0,1,1,0)
    check(m.control() == 0x0C,
          "write during rmw_pending ignored; next bit commits");

    // Now verify the filter blocks a write that is entirely pending.
    write_reg(m, 0x8000, 0x0F);
    check(m.control() == 0x0F, "baseline after second write");
    m.set_rmw_pending(true);
    write_reg(m, 0x8000, 0x00);  // all five bits ignored
    m.set_rmw_pending(false);
    check(m.control() == 0x0F, "full write during rmw_pending ignored");
}

void test_reset_restores_power_on_control() {
    bluenes::Mmc1 m;
    write_reg(m, 0x8000, 0x00);
    check(m.control() == 0x00, "control set to 0 before reset");
    m.reset();
    check(m.control() == 0x0C, "reset restores control=$0C");
    check(m.prg_bank_at_8000() == 0x00, "reset: mode 3, first window is 0");
    check(m.prg_bank_at_c000() == 0x0F, "reset: last bank fixed");
}

}  // namespace

int main() {
    test_serial_register_bit_assembly();
    test_serial_register_reset_bit();
    test_prg_modes();
    test_chr_modes();
    test_mirroring();
    test_wram_enable();
    test_adjacent_rmw_filtering();
    test_reset_restores_power_on_control();

    if (failures != 0) {
        std::cerr << "mmc1_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "mmc1_test: PASS\n";
    return 0;
}