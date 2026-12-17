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