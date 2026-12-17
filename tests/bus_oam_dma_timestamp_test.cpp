#include "bluenes/bus.hpp"
#include "bluenes/cartridge.hpp"
#include "bluenes/controller.hpp"
#include "bluenes/dma.hpp"
#include "bluenes/ppu.hpp"

#include <cstdint>
#include <iostream>
#include <string>

namespace {

int failures = 0;
void check(bool cond, const std::string& msg) {
    if (!cond) { std::cerr << "FAIL: " << msg << "\n"; ++failures; }
}

void test_default_uses_cpu_cycles_and_preserves_bus() {
    bluenes::Cartridge cart;
    bluenes::Controller pad;
    bluenes::Ppu ppu(cart);
    bluenes::Dma dma;
    bluenes::Bus bus(cart, pad, ppu, &dma);
    bus.reset();
    // Default two-argument write for non-$4014: open bus updates.
    bus.write(0x0000, 0xA5);
    check(bus.open_bus() == 0xA5, "default write sets open_bus to 0xA5");
    // $4014 with default (use_timestamp=false): the DMA is requested with
    // the Bus's own cycle source (cpu_ == nullptr here, so cycle = 0).
    bus.write(0x4014, 0x02);
    check(dma.active(), "default $4014 write activated DMA");
    check(dma.remaining_cycles() == 513,
          "default $4014 with cycle 0 (even): 513 stall");
}

void test_explicit_timestamp_override_parity() {
    bluenes::Cartridge cart;
    bluenes::Controller pad;
    bluenes::Ppu ppu(cart);
    bluenes::Dma dma;
    bluenes::Bus bus(cart, pad, ppu, &dma);
    // Even timestamp -> 513 stall.
    bus.reset();
    dma = bluenes::Dma();
    bus.write(0x4014, 0x02, /*use_timestamp=*/true, /*timestamp=*/100);
    check(dma.active(), "explicit even timestamp: DMA active");
    check(dma.remaining_cycles() == 513,
          "explicit timestamp 100 (even): 513 stall");
    // Odd timestamp -> 514 stall.
    bus.reset();
    dma = bluenes::Dma();
    bus.write(0x4014, 0x02, /*use_timestamp=*/true, /*timestamp=*/101);
    check(dma.active(), "explicit odd timestamp: DMA active");
    check(dma.remaining_cycles() == 514,
          "explicit timestamp 101 (odd): 514 stall");
}

void test_explicit_timestamp_does_not_change_open_bus() {
    bluenes::Cartridge cart;
    bluenes::Controller pad;
    bluenes::Ppu ppu(cart);
    bluenes::Dma dma;
    bluenes::Bus bus(cart, pad, ppu, &dma);
    bus.reset();
    bus.write(0x0000, 0x5A);
    check(bus.open_bus() == 0x5A, "precondition: open_bus 0x5A");
    // A $4014 write with the explicit timestamp still drives the bus
    // (open_bus_ = value) as part of the single write; only the DMA
    // alignment uses the timestamp.
    bus.write(0x4014, 0x03, /*use_timestamp=*/true, /*timestamp=*/200);
    check(bus.open_bus() == 0x03,
          "explicit $4014 write still updates open_bus to 0x03");
    check(dma.active(), "DMA activated");
    check(dma.remaining_cycles() == 513,
          "timestamp 200 (even): 513 stall");
}

void test_non_4014_unaffected_by_signature() {
    bluenes::Cartridge cart;
    bluenes::Controller pad;
    bluenes::Ppu ppu(cart);
    bluenes::Dma dma;
    bluenes::Bus bus(cart, pad, ppu, &dma);
    bus.reset();
    // Non-$4014 writes take the same path whether the extra parameters are
    // passed or not.
    bus.write(0x0100, 0x11, /*use_timestamp=*/true, /*timestamp=*/50);
    check(bus.read(0x0100) == 0x11, "RAM write via 4-arg call");
    check(bus.open_bus() == 0x11, "open bus updated by 4-arg RAM write");
    bus.write(0x0101, 0x22, /*use_timestamp=*/true, /*timestamp=*/51);
    check(bus.read(0x0101) == 0x22, "second RAM write via 4-arg call");
    // Non-$4014 branches must not touch the DMA at all.
    check(!dma.active(), "non-$4014 does not activate DMA");
}

}  // namespace

int main() {
    test_default_uses_cpu_cycles_and_preserves_bus();
    test_explicit_timestamp_override_parity();
    test_explicit_timestamp_does_not_change_open_bus();
    test_non_4014_unaffected_by_signature();
    if (failures != 0) {
        std::cerr << "bus_oam_dma_timestamp_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "bus_oam_dma_timestamp_test: PASS\n";
    return 0;
}
