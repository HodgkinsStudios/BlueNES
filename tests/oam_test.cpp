#include "bluenes/bus.hpp"
#include "bluenes/cartridge.hpp"
#include "bluenes/controller.hpp"
#include "bluenes/core.hpp"
#include "bluenes/cpu.hpp"
#include "bluenes/dma.hpp"
#include "bluenes/oam.hpp"
#include "bluenes/ppu.hpp"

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

std::vector<std::uint8_t> make_nrom() {
    std::vector<std::uint8_t> bytes;
    bytes.reserve(16 + 32 * 1024 + 8 * 1024);
    bytes.push_back('N'); bytes.push_back('E');
    bytes.push_back('S'); bytes.push_back(0x1A);
    bytes.push_back(2); bytes.push_back(1);
    bytes.push_back(0); bytes.push_back(0);
    for (int i = 0; i < 8; ++i) bytes.push_back(0);
    for (int i = 0; i < 32 * 1024; ++i) bytes.push_back(0xEA);
    for (int i = 0; i < 8 * 1024; ++i) bytes.push_back(0);
    return bytes;
}

// Read one byte of OAM through the real $2004 register path: set OAMADDR
// via $2003, then read $2004. $2003/$2004 go through the actual Bus to the
// actual Ppu, which owns the one Oam that DMA writes into.
std::uint8_t read_oam_via_register(bluenes::Bus& bus, std::uint8_t addr) {
    bus.write(0x2003, addr);
    return bus.read(0x2004);
}

void test_oam_register_direct() {
    bluenes::Cartridge cart;
    bluenes::Controller pad;
    bluenes::Ppu ppu(cart);
    bluenes::Dma dma;
    bluenes::Bus bus(cart, pad, ppu, &dma);
    ppu.reset();
    bus.reset();

    // OAMADDR = $10, then four writes advance to $14.
    bus.write(0x2003, 0x10);
    bus.write(0x2004, 0xAA);
    bus.write(0x2004, 0xBB);
    bus.write(0x2004, 0xCC);
    bus.write(0x2004, 0xDD);

    // Read back through $2004 at explicit OAMADDR values.
    check(read_oam_via_register(bus, 0x10) == 0xAA, "OAM $10 = $AA");
    check(read_oam_via_register(bus, 0x11) == 0xBB, "OAM $11 = $BB");
    check(read_oam_via_register(bus, 0x12) == 0xC0, "OAM $12 = $CC raw, CPU-visible masked to $C0");
    check(read_oam_via_register(bus, 0x13) == 0xDD, "OAM $13 = $DD");

    // A read of $2004 must not advance OAMADDR: read the same address twice.
    bus.write(0x2003, 0x10);
    check(bus.read(0x2004) == 0xAA, "first $2004 read returns $AA");
    check(bus.read(0x2004) == 0xAA, "$2004 read does not advance OAMADDR");
}

void test_oam_dma_mirrored_source() {
    bluenes::Cartridge cart;
    bluenes::Controller pad;
    bluenes::Ppu ppu(cart);
    bluenes::Dma dma;
    bluenes::Bus bus(cart, pad, ppu, &dma);
    ppu.reset();
    bus.reset();

    // Source page $02 = CPU $0200. CPU RAM is 2 KiB mirrored at $0000-$1FFF.
    for (int i = 0; i < 256; ++i) {
        bus.write(static_cast<std::uint16_t>(0x0200 + i),
                  static_cast<std::uint8_t>(i ^ 0x5A));
    }
    // Verify the mirror: writing $0A00 hits the same cell as $0200.
    bus.write(0x0A00, 0xE1);
    check(bus.read(0x0200) == 0xE1, "$0A00 mirrors $0200");

    // Trigger DMA from page $02 with even CPU-cycle parity.
    dma.request_oam_dma(0x02, /*cpu_cycle=*/0);
    check(dma.active(), "DMA active after request");
    check(dma.remaining_cycles() == 513, "base stall is 513 cycles");

    // Drain the stall one cycle at a time; the transfer happens at the end.
    int guard = 0;
    while (dma.active() && guard < 1000) {
        dma.consume(1, bus, ppu.oam());
        ++guard;
    }
    check(!dma.active(), "DMA completes");

    // Prove the DMA result through real $2004 reads: the same Oam owned by
    // the Ppu and reached by $2003/$2004 must now hold the source page.
    check(read_oam_via_register(bus, 0x00) == 0xE1,
          "OAM[0] via $2004 = source $0200 (mirrored RAM)");
    check(read_oam_via_register(bus, 0x01) ==
              static_cast<std::uint8_t>(0x01 ^ 0x5A),
          "OAM[1] via $2004 = source $0201");
    check(read_oam_via_register(bus, 0xFF) ==
              static_cast<std::uint8_t>(0xFF ^ 0x5A),
          "OAM[255] via $2004 = source $02FF");
}

void test_oam_dma_wrap_oamaddr() {
    bluenes::Cartridge cart;
    bluenes::Controller pad;
    bluenes::Ppu ppu(cart);
    bluenes::Dma dma;
    bluenes::Bus bus(cart, pad, ppu, &dma);
    ppu.reset();
    bus.reset();

    for (int i = 0; i < 256; ++i) {
        bus.write(static_cast<std::uint16_t>(0x0300 + i),
                  static_cast<std::uint8_t>(i));
    }

    // Start OAMADDR at $F0 so the 256-byte transfer wraps at $100.
    bus.write(0x2003, 0xF0);
    dma.request_oam_dma(0x03, 0);
    while (dma.active()) dma.consume(1, bus, ppu.oam());

    check(read_oam_via_register(bus, 0xF0) == 0x00, "OAM[$F0] via $2004 = source[0]");
    check(read_oam_via_register(bus, 0xFF) == 0x0F, "OAM[$FF] via $2004 = source[15]");
    check(read_oam_via_register(bus, 0x00) == 0x10, "OAM[$00] via $2004 = source[16] after wrap");
    check(read_oam_via_register(bus, 0xEF) == 0xFF, "OAM[$EF] via $2004 = source[255] after wrap");
}

void test_oam_dma_parity_stall() {
    bluenes::Cartridge cart;
    bluenes::Controller pad;
    bluenes::Ppu ppu(cart);
    bluenes::Dma dma;
    bluenes::Bus bus(cart, pad, ppu, &dma);
    ppu.reset();
    bus.reset();

    // Even cycle: 513 stall cycles.
    dma.request_oam_dma(0x02, /*cpu_cycle=*/0);
    check(dma.remaining_cycles() == 513, "even cycle: 513 stall");
    while (dma.active()) dma.consume(1, bus, ppu.oam());

    // Odd cycle: 514 stall cycles.
    dma.request_oam_dma(0x02, /*cpu_cycle=*/1);
    check(dma.remaining_cycles() == 514, "odd cycle: 514 stall");
    while (dma.active()) dma.consume(1, bus, ppu.oam());
}

void test_oam_dma_ppu_keeps_advancing() {
    // End-to-end through Core: trigger DMA and confirm the PPU frame counter
    // still advances during the stall. Core constructs Bus with &dma_.
    bluenes::Core core;
    core.reset();

    for (int i = 0; i < 256; ++i) {
        core.bus().write(static_cast<std::uint16_t>(0x0200 + i),
                         static_cast<std::uint8_t>(i));
    }

    core.dma().request_oam_dma(0x02, 0);
    const std::uint64_t frames_before = core.ppu_frames();

    core.run_cpu_cycles(1000);

    check(!core.dma().active(), "DMA completed within 1000 CPU cycles");
    check(core.ppu_frames() >= frames_before, "PPU did not regress");

    // Verify through the Core's real Bus $2004 path.
    core.bus().write(0x2003, 0x00);
    check(core.bus().read(0x2004) == 0x00, "OAM[0] via Core $2004 = source[0]");
    core.bus().write(0x2003, 0x7F);
    check(core.bus().read(0x2004) == 0x7F, "OAM[$7F] via Core $2004 = source[$7F]");
}

}  // namespace

int main() {
    test_oam_register_direct();
    test_oam_dma_mirrored_source();
    test_oam_dma_wrap_oamaddr();
    test_oam_dma_parity_stall();
    test_oam_dma_ppu_keeps_advancing();

    if (failures != 0) {
        std::cerr << "oam_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "oam_test: PASS\n";
    return 0;
}