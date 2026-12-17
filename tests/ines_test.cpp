#include "bluenes/bus.hpp"
#include "bluenes/cartridge.hpp"
#include "bluenes/controller.hpp"
#include "bluenes/core.hpp"
#include "bluenes/rom_image.hpp"

#include <cstdint>
#include <cstdio>
#include <iostream>
#include <string>
#include <vector>
#include <memory>
#include "bluenes/ppu.hpp"

namespace {

int failures = 0;

void check(bool cond, const std::string& msg) {
    if (!cond) {
        std::cerr << "FAIL: " << msg << "\n";
        ++failures;
    }
}

std::vector<std::uint8_t> make_ines(std::uint8_t prg_banks,
                                    std::uint8_t chr_banks,
                                    bool vertical_mirroring,
                                    std::uint8_t prg_fill,
                                    std::uint8_t chr_fill,
                                    std::uint8_t flags7 = 0) {
    std::vector<std::uint8_t> bytes;
    bytes.reserve(16 + prg_banks * 16 * 1024 + chr_banks * 8 * 1024);
    bytes.push_back('N');
    bytes.push_back('E');
    bytes.push_back('S');
    bytes.push_back(0x1A);
    bytes.push_back(prg_banks);
    bytes.push_back(chr_banks);
    bytes.push_back(vertical_mirroring ? 0x01 : 0x00);
    bytes.push_back(flags7);
    for (int i = 0; i < 8; ++i) bytes.push_back(0);

    const std::size_t prg_size = static_cast<std::size_t>(prg_banks) * 16 * 1024;
    for (std::size_t i = 0; i < prg_size; ++i) {
        bytes.push_back(static_cast<std::uint8_t>(prg_fill + (i & 0xFF)));
    }
    const std::size_t chr_size = static_cast<std::size_t>(chr_banks) * 8 * 1024;
    for (std::size_t i = 0; i < chr_size; ++i) {
        bytes.push_back(static_cast<std::uint8_t>(chr_fill + (i & 0xFF)));
    }
    return bytes;
}

void test_parse_rejects_bad_magic() {
    std::vector<std::uint8_t> bytes(16, 0);
    bluenes::RomImage image;
    std::string err;
    check(!bluenes::parse_ines(bytes, image, &err), "bad magic should be rejected");
    check(!err.empty(), "bad magic should set an error string");
}

void test_parse_rejects_nonzero_mapper() {
    auto bytes = make_ines(1, 1, false, 0, 0);
    bytes[6] = static_cast<std::uint8_t>(bytes[6] | 0x20);
    bluenes::RomImage image;
    std::string err;
    check(!bluenes::parse_ines(bytes, image, &err), "mapper 1 should be rejected");
    check(err.find("mapper") != std::string::npos, "error should mention mapper");
}

void test_parse_accepts_nrom_32k_prg() {
    auto bytes = make_ines(2, 1, true, 0xA0, 0x10);
    bluenes::RomImage image;
    std::string err;
    check(bluenes::parse_ines(bytes, image, &err), "32 KiB NROM should parse");
    check(image.mapper == 0, "mapper 0");
    check(image.prg_banks_16k == 2, "2 PRG banks");
    check(image.chr_banks_8k == 1, "1 CHR bank");
    check(image.mirroring_vertical, "vertical mirroring");
    check(!image.chr_is_ram, "CHR ROM");
    check(image.prg_rom.size() == 32u * 1024u, "PRG 32 KiB");
    check(image.chr_rom.size() == 8u * 1024u, "CHR 8 KiB");
}

void test_parse_accepts_nrom_16k_prg_chr_ram() {
    auto bytes = make_ines(1, 0, false, 0x55, 0);
    bluenes::RomImage image;
    std::string err;
    check(bluenes::parse_ines(bytes, image, &err), "16 KiB + CHR RAM should parse");
    check(image.prg_banks_16k == 1, "1 PRG bank");
    check(image.chr_banks_8k == 0, "0 CHR banks");
    check(image.chr_is_ram, "CHR RAM");
    check(image.prg_rom.size() == 16u * 1024u, "PRG 16 KiB");
    check(image.chr_rom.empty(), "no CHR ROM");
}

void test_parse_rejects_truncated() {
    auto bytes = make_ines(2, 1, false, 0, 0);
    bytes.resize(bytes.size() - 1024);
    bluenes::RomImage image;
    std::string err;
    check(!bluenes::parse_ines(bytes, image, &err), "truncated image rejected");
}

void test_nes2_nrom_sizes_and_ram() {
    auto rom = make_ines(2, 1, true, 0x20, 0x80, 0x08);
    rom[10] = 5;  // Volatile 2 KiB PRG RAM.
    bluenes::RomImage image;
    bluenes::Cartridge cart;
    std::string err;
    check(bluenes::parse_ines(rom, image, &err), "NES 2.0 NROM linear sizes");
    check(image.prg_rom.size() == 32768 && image.chr_rom.size() == 8192,
          "NES 2.0 linear PRG and CHR sizes decode");
    check(image.prg_ram_bytes == 2048 && !image.has_battery,
          "NES 2.0 declares volatile PRG RAM");
    check(cart.load_rom(rom, &err), "NES 2.0 NROM loads into cartridge");
    cart.prg_ram_write(0x6007, 0x5A);
    check(cart.prg_ram_read(0x6807) == 0x5A, "2 KiB RAM mirrors in PRG window");
    check(cart.chr_read(0x0000) == 0x80, "NES 2.0 NROM CHR data routed");

    rom[4] = 15 << 2;
    rom[5] = 13 << 2;
    rom[9] = 0xFF;
    check(bluenes::parse_ines(rom, image, &err), "NES 2.0 exponent ROM sizes decode");
    check(image.prg_rom.size() == 32768 && image.chr_rom.size() == 8192,
          "NES 2.0 exponent sizes match linear sizes");
    rom.pop_back();
    check(!bluenes::parse_ines(rom, image, &err) && err.find("CHR bytes") != std::string::npos,
          "NES 2.0 rejects truncated CHR data");
}

void test_nes2_mmc1_ram_configuration() {
    auto rom = make_ines(4, 0, false, 0x12, 0, 0x08);
    rom[6] = 0x10;
    rom[11] = 7;  // 8 KiB of volatile CHR RAM.
    rom[12] = 2;  // Multi-region image can run at NTSC.
    bluenes::Cartridge cart;
    std::string err;
    check(cart.load_rom(rom, &err), "NES 2.0 MMC1 with CHR RAM loads");
    check(cart.mapper() == 1 && cart.chr_is_ram() && !cart.has_prg_ram(),
          "NES 2.0 does not invent unlisted MMC1 PRG RAM");
    cart.chr_write(0x04D2, 0x19);
    check(cart.chr_read(0x04D2) == 0x19, "NES 2.0 MMC1 CHR RAM writable");

    rom[6] |= 2;
    rom[10] = 0x70;  // 8 KiB of battery-backed PRG RAM.
    check(cart.load_rom(rom, &err), "NES 2.0 MMC1 with PRG NVRAM loads");
    check(cart.has_battery() && cart.battery_ram().size() == 8192,
          "NES 2.0 uses existing persistence storage for PRG NVRAM");
    cart.prg_ram_write(0x7FFF, 0x37);
    check(cart.prg_ram_read(0x7FFF) == 0x37, "NES 2.0 MMC1 NVRAM mapped");
}

void test_nes2_rejects_unsupported_or_overflowed_headers() {
    const auto base = make_ines(1, 1, false, 0, 0, 0x08);
    bluenes::RomImage image;
    std::string err;
    auto rom = base;
    rom[8] = 1;
    check(!bluenes::parse_ines(rom, image, &err) && err.find("256") != std::string::npos,
          "NES 2.0 extended mapper number does not alias mapper 0");
    rom[8] = 0x10;
    check(!bluenes::parse_ines(rom, image, &err) && err.find("submapper") != std::string::npos,
          "NES 2.0 rejects an unimplemented submapper");
    rom = base;
    rom[9] = 1;
    check(!bluenes::parse_ines(rom, image, &err) && err.find("geometry") != std::string::npos,
          "NES 2.0 PRG size MSB does not alias a small ROM");
    rom[9] = 0x0F;
    rom[4] = 0xFF;
    check(!bluenes::parse_ines(rom, image, &err) && err.find("overflow") != std::string::npos,
          "NES 2.0 rejects overflowing exponent sizes");
    rom = base;
    rom[12] = 1;
    check(!bluenes::parse_ines(rom, image, &err), "PAL-only NES 2.0 rejected");
    rom = base;
    rom[5] = 0;
    rom.resize(16 + 16384);
    check(!bluenes::parse_ines(rom, image, &err), "NES 2.0 must declare CHR RAM explicitly");
}

void test_cartridge_32k_mapping() {
    auto bytes = make_ines(2, 1, false, 0x00, 0x80);
    bluenes::Cartridge cart;
    std::string err;
    check(cart.load_rom(bytes, &err), "32 KiB NROM loads");
    check(cart.loaded(), "loaded");
    check(cart.prg_read(0x8000) == 0x00, "$8000 -> PRG[0]");
    check(cart.prg_read(0xFFFF) == static_cast<std::uint8_t>(0xFF), "$FFFF -> PRG[0x7FFF]");
    check(cart.prg_read(0xC000) == static_cast<std::uint8_t>(0x00), "$C000 -> PRG[0x4000]");
    const std::uint8_t before = cart.chr_read(0x0000);
    cart.chr_write(0x0000, 0xAA);
    check(cart.chr_read(0x0000) == before, "CHR ROM write ignored");
}

void test_cartridge_16k_mirroring() {
    auto bytes = make_ines(1, 0, true, 0x30, 0);
    bluenes::Cartridge cart;
    std::string err;
    check(cart.load_rom(bytes, &err), "16 KiB NROM loads");
    check(cart.chr_is_ram(), "CHR RAM");
    check(cart.mirroring_vertical(), "vertical");
    check(cart.prg_read(0x8000) == cart.prg_read(0xC000), "16 KiB PRG mirrored");
    check(cart.prg_read(0x8000) == 0x30, "$8000 -> PRG[0]");
    cart.chr_write(0x0100, 0x5A);
    check(cart.chr_read(0x0100) == 0x5A, "CHR RAM writable");
}

void test_bus_cpu_ram_mirroring() {
    bluenes::Cartridge cart;
    bluenes::Controller pad;
    bluenes::Ppu ppu(cart);
    bluenes::Bus bus(cart, pad, ppu);
    bus.reset();
    bus.write(0x0000, 0x11);
    bus.write(0x0800, 0x22);
    bus.write(0x1000, 0x33);
    bus.write(0x1800, 0x44);
    check(bus.read(0x0000) == 0x44, "RAM mirrored at $0000-$1FFF");
    check(bus.read(0x0800) == 0x44, "$0800 mirrors $0000");
    bus.write(0x07FF, 0x77);
    check(bus.read(0x1FFF) == 0x77, "$1FFF mirrors $07FF");
}

void test_bus_prg_routing() {
    auto bytes = make_ines(2, 1, false, 0x10, 0x00);
    bluenes::Cartridge cart;
    std::string err;
    check(cart.load_rom(bytes, &err), "NROM loads");
    bluenes::Controller pad;
    bluenes::Ppu ppu(cart);
    bluenes::Bus bus(cart, pad, ppu);
    bus.reset();
    check(bus.read(0x8000) == 0x10, "$8000 -> cart");
    check(bus.read(0x2000) == 0, "PPU range 0");
    check(bus.read(0x4000) == 0, "APU range 0");
}

void test_controller_latch_and_shift() {
    bluenes::Controller pad;
    pad.reset();
    pad.set_button(bluenes::Controller::kA, true);
    pad.set_button(bluenes::Controller::kStart, true);
    pad.set_button(bluenes::Controller::kRight, true);
    pad.latch();
    const std::uint8_t expected[8] = {1, 0, 0, 1, 0, 0, 0, 1};
    for (int i = 0; i < 8; ++i) {
        check(pad.read() == expected[i],
              "controller bit " + std::to_string(i));
    }
    check(pad.read() == 1, "reads 1 after eight");
    check(pad.read() == 1, "reads 1 after empty");
}

void test_bus_controller_wiring() {
    bluenes::Cartridge cart;
    bluenes::Controller pad;
    bluenes::Ppu ppu(cart);
    bluenes::Bus bus(cart, pad, ppu);
    bus.reset();
    pad.set_button(bluenes::Controller::kB, true);
    bus.write(0x4016, 0x01);
    bus.write(0x4016, 0x00);
    const std::uint8_t expected[8] = {0, 1, 0, 0, 0, 0, 0, 0};
    for (int i = 0; i < 8; ++i) {
        check(bus.read(0x4016) == expected[i],
              "$4016 bit " + std::to_string(i));
    }
}

void test_core_loads_and_resets() {
    auto bytes = make_ines(2, 1, false, 0x20, 0x00);
    const std::string path = "bluenes_ines_test_tmp.nes";
    {
        FILE* f = std::fopen(path.c_str(), "wb");
        check(f != nullptr, "open temp file");
        if (f) {
            std::fwrite(bytes.data(), 1, bytes.size(), f);
            std::fclose(f);
        }
    }
    bluenes::Core core;
    core.reset();
    std::string err;
    check(core.load_rom_file(path, &err), "core loads temp image: " + err);
    check(core.cartridge().loaded(), "core cartridge loaded");
    check(core.rom_path() == path, "core remembers path");
    check(core.bus().read(0x8000) == 0x20, "bus sees PRG");
    core.reset();
    check(core.cartridge().loaded(), "reset does not unload");
    std::remove(path.c_str());
}

}  // namespace

int main() {
    test_parse_rejects_bad_magic();
    test_parse_rejects_nonzero_mapper();
    test_parse_accepts_nrom_32k_prg();
    test_parse_accepts_nrom_16k_prg_chr_ram();
    test_parse_rejects_truncated();
    test_nes2_nrom_sizes_and_ram();
    test_nes2_mmc1_ram_configuration();
    test_nes2_rejects_unsupported_or_overflowed_headers();
    test_cartridge_32k_mapping();
    test_cartridge_16k_mirroring();
    test_bus_cpu_ram_mirroring();
    test_bus_prg_routing();
    test_controller_latch_and_shift();
    test_bus_controller_wiring();
    test_core_loads_and_resets();
    if (failures != 0) {
        std::cerr << "ines_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "ines_test: PASS\n";
    return 0;
}