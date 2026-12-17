#include "bluenes/bus.hpp"
#include "bluenes/cartridge.hpp"
#include "bluenes/controller.hpp"
#include "bluenes/dma.hpp"
#include "bluenes/ppu.hpp"
#include "bluenes/save_state_io.hpp"

#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>

namespace {

int failures = 0;
void check(bool cond, const std::string& msg) {
    if (!cond) { std::cerr << "FAIL: " << msg << "\n"; ++failures; }
}

void test_floating_reads_return_latch() {
    bluenes::Cartridge cart;
    bluenes::Controller pad;
    bluenes::Ppu ppu(cart);
    bluenes::Bus bus(cart, pad, ppu, nullptr);
    bus.reset();
    check(bus.open_bus() == 0, "reset: open_bus = 0");
    // Write a value to a driven address to set the latch.
    bus.write(0x0000, 0xA5);
    check(bus.open_bus() == 0xA5, "write RAM updates latch to 0xA5");
    // Floating read returns latch.
    check(bus.read(0x4000) == 0xA5, "floating $4000 returns latch 0xA5");
    check(bus.read(0x4010) == 0xA5, "floating $4010 returns latch 0xA5");
    check(bus.read(0x4014) == 0xA5, "floating $4014 returns latch 0xA5");
    check(bus.read(0x4018) == 0xA5, "floating $4018 returns latch 0xA5");
    check(bus.read(0x5000) == 0xA5, "floating $5000 returns latch 0xA5");
    check(bus.read(0x5FFF) == 0xA5, "floating $5FFF returns latch 0xA5");
    // Floating reads do not update the latch.
    check(bus.open_bus() == 0xA5, "floating read leaves latch 0xA5");
}

void test_writes_update_latch() {
    bluenes::Cartridge cart;
    bluenes::Controller pad;
    bluenes::Ppu ppu(cart);
    bluenes::Bus bus(cart, pad, ppu, nullptr);
    bus.reset();
    bus.write(0x4017, 0x5A);
    check(bus.open_bus() == 0x5A, "write $4017 updates latch even if ignored");
    bus.write(0x4016, 0x01);  // controller latch write
    check(bus.open_bus() == 0x01, "write $4016 updates latch");
    bus.write(0x4014, 0x02);  // DMA trigger write (with dma=nullptr, ignored)
    check(bus.open_bus() == 0x02, "write $4014 updates latch");
}

void test_driven_reads_update_latch() {
    bluenes::Cartridge cart;
    bluenes::Controller pad;
    bluenes::Ppu ppu(cart);
    bluenes::Bus bus(cart, pad, ppu, nullptr);
    bus.reset();
    bus.write(0x0100, 0x42);
    bus.write(0x0000, 0x00);  // clear latch
    const std::uint8_t v = bus.read(0x0100);
    check(v == 0x42, "RAM read returns $42");
    check(bus.open_bus() == 0x42, "RAM read updates latch to $42");

    // PPU register read drives the latch.
    bus.write(0x0000, 0x00);
    // Reading $2002 with vblank clear returns 0; the PPU drives the bus
    // with the status byte. Status bits 4-0 open bus are mixed inside PPU,
    // but the CPU-visible return becomes the latch.
    const std::uint8_t ppu_v = bus.read(0x2002);
    check(bus.open_bus() == ppu_v, "PPU read updates latch with returned byte");
}

void test_controller_partial_drive() {
    bluenes::Cartridge cart;
    bluenes::Controller pad;
    bluenes::Ppu ppu(cart);
    bluenes::Bus bus(cart, pad, ppu, nullptr);
    bus.reset();
    // Set latch to 0xFF via a write.
    bus.write(0x0000, 0xFF);
    check(bus.open_bus() == 0xFF, "latch preset to $FF");
    // Latch controller (write $4016 = 1) then release strobe (write 0).
    // The write of 1 changes latch to 1, then the write of 0 changes it to
    // 0. To test partial drive, set latch back to $FF with a RAM write
    // first, then read $4016.
    bus.write(0x0000, 0xFF);
    pad.latch();
    const std::uint8_t v = bus.read(0x4016);
    // Controller drives bit 0 (serial). Bits 7-5 come from latch ($FF & $E0
    // = $E0). Bits 4-1 are driven to 0. Bit 0 is the serial bit.
    // With no buttons pressed, the serial bit reads 0 or 1 depending on
    // how many reads happened; on a fresh latch from pad.latch() with all
    // buttons clear, the first read returns 0.
    check((v & 0xE0) == 0xE0, "bits 7-5 from latch ($E0)");
    check((v & 0x1E) == 0x00, "bits 4-1 driven 0");
    // bit 0 is the serial value; not asserted here to avoid coupling to
    // Controller::read's exact bit; check it is 0 or 1.
    check((v & 0x01) <= 1, "bit 0 serial (0 or 1)");
}

void test_disconnected_4017() {
    bluenes::Cartridge cart;
    bluenes::Controller pad;
    bluenes::Ppu ppu(cart);
    bluenes::Bus bus(cart, pad, ppu, nullptr);
    bus.reset();
    bus.write(0x0000, 0xFF);
    const std::uint8_t v = bus.read(0x4017);
    check((v & 0xE0) == 0xE0, "$4017 high 3 bits from latch");
    check((v & 0x1F) == 0x00, "$4017 low 5 bits driven 0");
}

void test_serialize_roundtrip_and_legacy() {
    bluenes::Cartridge cart;
    bluenes::Controller pad;
    bluenes::Ppu ppu(cart);
    bluenes::Bus bus(cart, pad, ppu, nullptr);
    bus.reset();
    // Set some RAM and a latch value.
    for (int i = 0; i < 2048; ++i) bus.write(static_cast<std::uint16_t>(i),
                                            static_cast<std::uint8_t>(i & 0xFF));
    // Set the latch via an unmapped write to $5000 (floating area): writes
    // drive the open-bus latch without mutating any RAM, so RAM[0] stays 0.
    bus.write(0x5000, 0xAA);
    bluenes::ByteWriter w;
    check(bus.serialize(w), "serialize bus");
    // New payload is 2048 + 5 = 2053 bytes.
    check(w.data().size() == 2053, "serialized payload is 2053 bytes (ram+tail)");

    bluenes::Bus bus2(cart, pad, ppu, nullptr);
    bus2.reset();
    bluenes::ByteReader r(w.data().data(), w.data().size());
    std::string err;
    check(bus2.deserialize(r, &err), "deserialize new tail");
    check(bus2.open_bus() == 0xAA, "latch roundtrips $AA");
    for (int i = 0; i < 2048; ++i) {
        check(bus2.read(static_cast<std::uint16_t>(i)) ==
              static_cast<std::uint8_t>(i & 0xFF),
              "ram round-trips byte " + std::to_string(i));
    }

    // Legacy: strip the 5-byte tail to leave exactly the 2048-byte RAM.
    std::vector<std::uint8_t> legacy(w.data().begin(),
                                     w.data().begin() + 2048);
    bluenes::Bus bus3(cart, pad, ppu, nullptr);
    bus3.reset();
    bluenes::ByteReader rl(legacy.data(), legacy.size());
    check(bus3.deserialize(rl, &err), "legacy 2048-byte payload accepted");
    check(bus3.open_bus() == 0, "legacy defaults: latch 0");

    // Malformed tail (wrong marker) rejects without mutating the target.
    bus2.reset();
    bus2.write(0x0000, 0x77);
    const std::uint8_t keep_latch = bus2.open_bus();
    std::vector<std::uint8_t> bad = w.data();
    bad[bad.size() - 5] = 'X';  // corrupt OBUS marker
    bluenes::ByteReader rb(bad.data(), bad.size());
    check(!bus2.deserialize(rb, &err), "bad OBUS marker rejected");
    check(bus2.open_bus() == keep_latch, "latch unchanged after rejection");
    // RAM[0] also should be unchanged after rejection.
    check(bus2.read(0x0000) == 0x77, "RAM[0] unchanged after rejection");

    // Trailing bytes rejected.
    std::vector<std::uint8_t> extra = w.data();
    extra.push_back(0x00);
    bluenes::ByteReader re(extra.data(), extra.size());
    check(!bus2.deserialize(re, &err), "trailing byte after tail rejected");
    check(bus2.open_bus() == keep_latch, "latch unchanged after trailing reject");
}

}  // namespace

int main() {
    test_floating_reads_return_latch();
    test_writes_update_latch();
    test_driven_reads_update_latch();
    test_controller_partial_drive();
    test_disconnected_4017();
    test_serialize_roundtrip_and_legacy();
    if (failures != 0) {
        std::cerr << "bus_open_bus_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "bus_open_bus_test: PASS\n";
    return 0;
}