#include "bluenes/bus.hpp"
#include "bluenes/cartridge.hpp"
#include "bluenes/controller.hpp"
#include "bluenes/cpu.hpp"
#include "bluenes/dma.hpp"
#include "bluenes/mapper.hpp"
#include "bluenes/ppu.hpp"
#include "bluenes/rom_image.hpp"

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(bool cond, const std::string& msg) {
    if (!cond) {
        std::cerr << "FAIL: " << msg << "\n";
        ++failures;
    }
}

// Synthetic MMC1 image: 8 PRG banks of 16 KiB, CHR RAM (0 CHR banks),
// battery set. This matches the Zelda sample header shape (metadata only;
// no ROM bytes are present here). Each PRG bank is filled with its own index
// so bank switching is observable.
std::vector<std::uint8_t> make_mmc1_zelda_shape() {
    std::vector<std::uint8_t> bytes;
    const int prg_banks = 8;
    bytes.reserve(16 + prg_banks * 16 * 1024);
    bytes.push_back('N'); bytes.push_back('E');
    bytes.push_back('S'); bytes.push_back(0x1A);
    bytes.push_back(static_cast<std::uint8_t>(prg_banks));  // 8 x 16 KiB
    bytes.push_back(0);                                     // CHR RAM
    bytes.push_back(0x12);  // mapper low nibble 1, battery set
    bytes.push_back(0x00);  // mapper high nibble 0
    for (int i = 0; i < 8; ++i) bytes.push_back(0);

    for (int bank = 0; bank < prg_banks; ++bank) {
        for (int i = 0; i < 16 * 1024; ++i) {
            bytes.push_back(static_cast<std::uint8_t>(bank));
        }
    }
    return bytes;
}

void write_reg(bluenes::Cartridge& cart, std::uint16_t addr, std::uint8_t value) {
    for (int i = 0; i < 5; ++i) {
        cart.write_prg(addr, static_cast<std::uint8_t>((value >> i) & 0x01));
    }
}

void test_parse_accepts_mmc1_zelda_shape() {
    auto bytes = make_mmc1_zelda_shape();
    bluenes::RomImage image;
    std::string err;
    check(bluenes::parse_ines(bytes, image, &err),
          "MMC1 Zelda-shape header parses: " + err);
    check(image.mapper == 1, "mapper is 1");
    check(image.prg_banks_16k == 8, "8 PRG banks");
    check(image.chr_banks_8k == 0, "0 CHR banks");
    check(image.chr_is_ram, "CHR is RAM");
    check(image.has_battery, "battery bit set");
}

void test_cartridge_metadata_for_mmc1_zelda_shape() {
    auto bytes = make_mmc1_zelda_shape();
    bluenes::Cartridge cart;
    std::string err;
    check(cart.load_rom(bytes, &err), "cartridge loads: " + err);
    check(cart.loaded(), "cartridge loaded");
    check(cart.mapper() == 1, "cartridge mapper 1");
    check(cart.prg_banks_16k() == 8, "cartridge sees 8 PRG banks");
    check(cart.chr_banks_8k() == 0, "cartridge sees 0 CHR banks");
    check(cart.chr_is_ram(), "cartridge CHR is RAM");
    check(cart.has_battery(), "cartridge battery flag");
    check(cart.has_prg_ram(), "cartridge has 8 KiB PRG RAM");
    check(cart.battery_ram().size() == 8u * 1024u, "PRG RAM is 8 KiB");
}

void test_mmc1_prg_bank_switching() {
    auto bytes = make_mmc1_zelda_shape();
    bluenes::Cartridge cart;
    std::string err;
    check(cart.load_rom(bytes, &err), "cartridge loads: " + err);

    // Reset puts MMC1 in PRG mode 3 (fix last bank at $C000, switch $8000).
    // With 8 banks, "last bank" sentinel 0x0F clips to bank 7 at $C000.
    check(cart.prg_read(0xC000) == 7, "reset: $C000 shows bank 7 (last)");
    check(cart.prg_read(0x8000) == 0, "reset: $8000 shows bank 0");

    // Switch $8000 to bank 3.
    write_reg(cart, 0xE000, 0x03);
    check(cart.prg_read(0x8000) == 3, "$8000 now shows bank 3");
    check(cart.prg_read(0xC000) == 7, "$C000 still shows bank 7");

    // PRG mode 2: fix first bank at $8000, switch $C000.
    write_reg(cart, 0x8000, 0x08);
    write_reg(cart, 0xE000, 0x05);
    check(cart.prg_read(0x8000) == 0, "mode 2: $8000 fixed to bank 0");
    check(cart.prg_read(0xC000) == 5, "mode 2: $C000 switched to bank 5");

    // PRG mode 0: 32 KiB window, low pair to $8000, high pair to $C000.
    write_reg(cart, 0x8000, 0x00);
    write_reg(cart, 0xE000, 0x04);
    check(cart.prg_read(0x8000) == 4, "mode 0: $8000 shows bank 4");
    check(cart.prg_read(0xC000) == 5, "mode 0: $C000 shows bank 5");
}

void test_mmc1_chr_ram_writes_and_bank_decode() {
    auto bytes = make_mmc1_zelda_shape();
    bluenes::Cartridge cart;
    std::string err;
    check(cart.load_rom(bytes, &err), "cartridge loads: " + err);

    // CHR RAM write through the CHR window, then read back.
    cart.chr_write(0x0010, 0x5A);
    check(cart.chr_read(0x0010) == 0x5A, "CHR RAM write/read at $0010");
    cart.chr_write(0x1FF0, 0xA5);
    check(cart.chr_read(0x1FF0) == 0xA5, "CHR RAM write/read at $1FF0");
    check(cart.chr_read(0x0010) == 0x5A, "CHR RAM $0010 preserved");

    // Switch CHR mode 1 (two 4 KiB banks) and change both banks; the
    // backing store is 8 KiB of CHR RAM so out-of-range banks fold.
    write_reg(cart, 0x8000, 0x1E);  // PRG mode 3, CHR mode 1, mirroring 2
    write_reg(cart, 0xA000, 0x00);
    write_reg(cart, 0xC000, 0x01);
    cart.chr_write(0x0000, 0x11);
    cart.chr_write(0x1000, 0x22);
    check(cart.chr_read(0x0000) == 0x11, "CHR mode 1: bank 0 write");
    check(cart.chr_read(0x1000) == 0x22, "CHR mode 1: bank 1 write");
}

void test_mmc1_wram_and_bus_routing() {
    auto bytes = make_mmc1_zelda_shape();
    bluenes::Cartridge cart;
    std::string err;
    check(cart.load_rom(bytes, &err), "cartridge loads: " + err);

    bluenes::Controller pad;
    bluenes::Ppu ppu(cart);
    bluenes::Dma dma;
    bluenes::Bus bus(cart, pad, ppu, &dma);
    ppu.reset();
    bus.reset();

    // MMC1B polarity: bit 4 set disables WRAM, clear enables.
    bus.write(0x6000, 0x77);
    check(bus.read(0x6000) == 0x77, "WRAM enabled at reset: $6000 round-trips");

    // Disable WRAM by writing 0x10 to the PRG register.
    for (int i = 0; i < 5; ++i) {
        bus.write(0xE000, static_cast<std::uint8_t>((0x10 >> i) & 0x01));
    }
    check(bus.read(0x6000) == 0, "WRAM disabled: read returns 0");
    bus.write(0x6000, 0x99);
    check(bus.read(0x6000) == 0, "WRAM disabled: writes dropped");

    // Re-enable with PRG register 0x00. Previous contents are retained.
    for (int i = 0; i < 5; ++i) {
        bus.write(0xE000, 0x00);
    }
    check(bus.read(0x6000) == 0x77, "WRAM contents survive disable/enable cycle");

    // PRG 0x12 selects bank 2 with bit 4 set, so WRAM stays disabled.
    for (int i = 0; i < 5; ++i) {
        bus.write(0xE000, static_cast<std::uint8_t>((0x12 >> i) & 0x01));
    }
    check(bus.read(0x6000) == 0, "PRG 0x12 disables WRAM");
}

void test_bus_routes_mapper_writes_only_for_mapper1() {
    auto bytes = make_mmc1_zelda_shape();
    bluenes::Cartridge cart;
    std::string err;
    check(cart.load_rom(bytes, &err), "cartridge loads: " + err);

    bluenes::Controller pad;
    bluenes::Ppu ppu(cart);
    bluenes::Dma dma;
    bluenes::Bus bus(cart, pad, ppu, &dma);
    ppu.reset();
    bus.reset();

    // A write to $E000 through the Bus is a PRG register write; a write to
    // $8000 is a control register write. Drive the PRG register to bank 2
    // and assert the $8000 bank switch through the Bus.
    for (int i = 0; i < 5; ++i) {
        bus.write(0xE000, static_cast<std::uint8_t>((0x02 >> i) & 0x01));
    }
    // Control register is still at its reset value (PRG mode 3), so the PRG
    // register value 2 selects bank 2 at $8000 with the last bank fixed at
    // $C000. WRAM bit (bit 4) is clear, so $6000 reads as 0.
    check(bus.read(0x8000) == 2, "Bus write to $E000 switches $8000 bank to 2");
}

void test_cpu_rmw_write_order_switches_bank() {
    // Setup: 8-bank MMC1 image (same synthetic shape as the other tests).
    // Place 0x02 at CPU $E000 in bank 7 (the fixed last bank after reset),
    // and a program of five INC $E000 at CPU $C000.
    //
    // MMC1 serial write semantics used by this test:
    //   - Any write with bit 7 set resets the serial register; 0x02 and
    //     0x03 both have bit 7 clear, so both are normal serial writes.
    //   - Each completed 5-bit write to $E000 sets the PRG register.
    //   - 0x12 (10010 LSB-first) = WRAM disable (bit 4) + PRG bank 2.
    //   - 0x00 (00000 LSB-first) = WRAM enable + PRG bank 0.
    //   - Under reset PRG mode 3, PRG register low nibble selects the $8000
    //     window bank (0x0F clips to bank 7 in this 8-bank cartridge).
    //
    // The RMW filter rule this test pins down: the first (original-value)
    // write of an RMW pair is accepted by MMC1, the second (modified-value)
    // write is ignored. So each INC $E000 clocks in the LSB of the ORIGINAL
    // byte at $E000. With $E000 = 0x02, the original LSB is 0; five INCs
    // clock five 0-bits and PRG becomes 0x00 (bank 0, WRAM disabled).
    //
    // Distinguishable failure modes:
    //   - All writes ignored  -> PRG stays 0x12 (bank 2, WRAM enabled).
    //   - Filter inverted     -> five 1-bits -> PRG 0x1F (WRAM enabled,
    //                            bank clipped to 7).
    // The test asserts the correct outcome and the two invariants that
    // distinguish it from those failure modes.

    std::vector<std::uint8_t> img = make_mmc1_zelda_shape();
    const std::size_t bank7 = 16 + 7u * 16u * 1024u;

    // Original byte at CPU $E000 -> bank 7 offset 0x2000. LSB is 0.
    img[bank7 + 0x2000] = 0x02;

    // Program at CPU $C000: five INC $E000 (opcode 0xEE, operand $E000).
    for (int i = 0; i < 5; ++i) {
        img[bank7 + i * 3 + 0] = 0xEE;
        img[bank7 + i * 3 + 1] = 0x00;
        img[bank7 + i * 3 + 2] = 0xE0;
    }
    // Reset vector -> $C000.
    img[bank7 + 0x3FFC] = 0x00;
    img[bank7 + 0x3FFD] = 0xC0;

    bluenes::Cartridge cart;
    std::string err;
    check(cart.load_rom(img, &err), "program image loads: " + err);

    bluenes::Controller pad;
    bluenes::Ppu ppu(cart);
    bluenes::Dma dma;
    bluenes::Bus bus(cart, pad, ppu, &dma);
    ppu.reset();
    bus.reset();

    // Pre-set PRG register to 0x12 = WRAM enable + bank 2, using the real
    // Bus so the MMC1 serial write path is exercised. Bits LSB-first:
    // 0, 1, 0, 0, 1. None have bit 7 set, so no serial reset occurs.
    for (int i = 0; i < 5; ++i) {
        const std::uint8_t bit = static_cast<std::uint8_t>((0x12 >> i) & 0x01);
        bus.write(0xE000, bit);
    }
    check(cart.mmc1().prg_reg() == 0x12, "pre-set PRG register = 0x12");
    check(bus.read(0x8000) == 2, "pre-set: $8000 shows bank 2");
    check(!cart.mmc1().wram_enabled(), "pre-set: WRAM disabled (PRG bit 4 set)");

    bluenes::Cpu cpu;
    cpu.attach([&bus](std::uint16_t a) { return bus.read(a); },
               [&bus](std::uint16_t a, std::uint8_t v) { bus.write(a, v); });
    cpu.set_rmw_second_write_callback(
        [&cart](bool pending) { cart.mmc1().set_rmw_pending(pending); });
    cpu.reset();
    check(cpu.registers().pc == 0xC000, "reset PC to $C000");

    // Execute five INC $E000. With the corrected RMW filter, each INC
    // clocks the original byte's LSB (0) into the serial register and
    // ignores the modified byte's LSB (1).
    for (int i = 0; i < 5; ++i) cpu.step();

    // PRG register should now be 0x00: five 0-bits clocked in, overwriting
    // 0x12. WRAM disabled, bank 0 at $8000.
    check(cart.mmc1().prg_reg() == 0x00,
          "five INCs overwrite PRG register with 0x00 (five 0-bits clocked)");
    check(bus.read(0x8000) == 0, "$8000 shows bank 0 after five INCs");
    check(cart.mmc1().wram_enabled(),
          "WRAM enabled after five INCs (PRG bit 4 now clear)");

    // Distinguishing invariants: if all writes had been ignored, PRG would
    // still be 0x12 (bank 2, WRAM enabled). If the filter were inverted,
    // PRG would be 0x1F (bank clipped to 7, WRAM enabled). Neither is the
    // state above.
    check(cart.mmc1().prg_reg() != 0x12, "PRG is not the all-ignored value");
    check(cart.mmc1().prg_reg() != 0x1F, "PRG is not the inverted-filter value");
}

}  // namespace

int main() {
    test_cpu_rmw_write_order_switches_bank();
    test_parse_accepts_mmc1_zelda_shape();
    test_cartridge_metadata_for_mmc1_zelda_shape();
    test_mmc1_prg_bank_switching();
    test_mmc1_chr_ram_writes_and_bank_decode();
    test_mmc1_wram_and_bus_routing();
    test_bus_routes_mapper_writes_only_for_mapper1();

    if (failures != 0) {
        std::cerr << "mmc1_integration_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "mmc1_integration_test: PASS\n";
    return 0;
}