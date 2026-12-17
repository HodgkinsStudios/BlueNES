#include "bluenes/save_state_io.hpp"
#include "bluenes/save_state_file.hpp"
#include "bluenes/cpu.hpp"
#include "bluenes/controller.hpp"
#include "bluenes/dma.hpp"
#include "bluenes/bus.hpp"
#include "bluenes/core.hpp"

#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

int failures = 0;
void check(bool cond, const std::string& msg) {
    if (!cond) { std::cerr << "FAIL: " << msg << "\n"; ++failures; }
}

// Small synthetic memory so Cpu callbacks can be exercised after deserialize.
struct Mem {
    std::uint8_t bytes[65536] = {};
    int reads = 0, writes = 0;
};

void attach_cpu(bluenes::Cpu& cpu, Mem& m) {
    cpu.attach([&m](std::uint16_t a) { ++m.reads; return m.bytes[a]; },
               [&m](std::uint16_t a, std::uint8_t v) { ++m.writes; m.bytes[a] = v; });
}

void test_cpu_roundtrip_preserves_callbacks_and_state() {
    Mem m;
    bluenes::Cpu cpu;
    attach_cpu(cpu, m);
    // Put a small program at $0200 that would run if callbacks are alive:
    // LDA #$42 ; STA $00 ; BRK? no, use a NOP and check reads increase.
    m.bytes[0x0200] = 0xA9; m.bytes[0x0201] = 0x42;  // LDA #$42
    m.bytes[0x0202] = 0x85; m.bytes[0x0203] = 0x00;  // STA $00
    m.bytes[0x0204] = 0xEA;                          // NOP
    m.bytes[0xFFFC] = 0x00; m.bytes[0xFFFD] = 0x02;  // reset vector -> $0200
    cpu.reset();
    // Manually set state through public setters where available.
    cpu.set_nmi_line(true);
    cpu.set_irq_line(true);
    // Run one step so cycles and pc move.
    cpu.step();

    const auto before_regs = cpu.registers();
    const std::uint64_t before_cycles = cpu.cycles();
    check(before_cycles > 0, "cpu stepped some cycles");

    bluenes::ByteWriter w;
    check(cpu.serialize(w), "cpu serialize");
    std::vector<std::uint8_t> bytes = w.data();

    // New Cpu, attach callbacks that count reads, deserialize.
    Mem m2;
    bluenes::Cpu cpu2;
    int reads2_before = 0;
    cpu2.attach([&m2, &reads2_before](std::uint16_t a) {
        ++reads2_before; return m2.bytes[a];
    }, [&m2](std::uint16_t a, std::uint8_t v) { m2.bytes[a] = v; });
    bluenes::ByteReader r(bytes.data(), bytes.size());
    std::string err;
    check(cpu2.deserialize(r, &err), "cpu deserialize");
    check(cpu2.registers().a == before_regs.a &&
          cpu2.registers().x == before_regs.x &&
          cpu2.registers().y == before_regs.y &&
          cpu2.registers().s == before_regs.s &&
          cpu2.registers().p == before_regs.p &&
          cpu2.registers().pc == before_regs.pc, "cpu registers round-trip");
    check(cpu2.cycles() == before_cycles, "cpu cycles round-trip");

    // Callbacks preserved: stepping cpu2 must invoke our reader.
    cpu2.step();
    check(reads2_before > 0, "cpu2 callback preserved after deserialize");
}

void test_cpu_irq_continuation_after_load() {
    Mem m;
    bluenes::Cpu cpu;
    attach_cpu(cpu, m);
    // Program at $0200: CLI; NOP; IRQ vector -> $E000 (RTI).
    m.bytes[0x0200] = 0x58;  // CLI
    m.bytes[0x0201] = 0xEA;  // NOP
    m.bytes[0xE000] = 0x40;  // RTI
    m.bytes[0xFFFA] = 0x00; m.bytes[0xFFFB] = 0xE0;  // NMI (unused)
    m.bytes[0xFFFC] = 0x00; m.bytes[0xFFFD] = 0x02;  // reset -> $0200
    m.bytes[0xFFFE] = 0x00; m.bytes[0xFFFF] = 0xE0;  // IRQ -> $E000
    cpu.reset();
    check(cpu.registers().pc == 0x0200, "reset pc = $0200");
    cpu.step();  // CLI at $0200 clears I; pc becomes $0201
    check(cpu.registers().pc == 0x0201, "after CLI pc = $0201");
    check((cpu.registers().p & 0x04) == 0, "CLI cleared I");
    cpu.set_irq_line(true);
    // IRQ is serviced at the instruction boundary immediately after CLI,
    // pushing the current pc ($0201) as the return address.
    cpu.step();
    check(cpu.registers().pc == 0xE000, "IRQ taken in source cpu");

    // Save full machine state.
    bluenes::ByteWriter w;
    check(cpu.serialize(w), "cpu serialize with irq_line set");

    // Build a fresh Mem that contains the same program, vectors, and the
    // pushed stack contents from the source so RTI has somewhere to return
    // and the handler has an RTI opcode to execute.
    Mem m2;
    std::memcpy(m2.bytes, m.bytes, 0x0202);      // program bytes
    m2.bytes[0xE000] = 0x40;                     // RTI
    m2.bytes[0xFFFE] = 0x00; m2.bytes[0xFFFF] = 0xE0;
    // Copy the stack region where NMI/IRQ push occurs (page 1, $0100-$01FF).
    std::memcpy(m2.bytes + 0x0100, m.bytes + 0x0100, 0x0100);

    bluenes::Cpu cpu2;
    attach_cpu(cpu2, m2);
    bluenes::ByteReader r(w.data().data(), w.data().size());
    std::string err;
    check(cpu2.deserialize(r, &err), "cpu2 deserialize");
    check(cpu2.registers().pc == 0xE000, "cpu2 pc restored at handler");
    // The pushed return address is $0201 (the NOP), not $0202, because
    // IRQ was taken at the instruction boundary right after CLI.
    cpu2.step();  // RTI pops return address
    check(cpu2.registers().pc == 0x0201, "cpu2 RTI returns to $0201");
}

void test_cpu_rejection_keeps_state() {
    Mem m;
    bluenes::Cpu cpu;
    attach_cpu(cpu, m);
    cpu.reset();
    const auto before = cpu.registers();
    const std::uint64_t before_cycles = cpu.cycles();

    // Serialize normally, then corrupt one byte of the body.
    bluenes::ByteWriter w;
    check(cpu.serialize(w), "cpu serialize");
    std::vector<std::uint8_t> bytes = w.data();
    // Flag byte is at offset 5+2+8 = 15 (a..p=5, pc=2, cycles=8).
    check(bytes.size() > 15, "byte layout has flag byte at 15");
    bytes[15] |= 0x80;  // reserved flag bits set -> reject
    bluenes::ByteReader r(bytes.data(), bytes.size());
    std::string err;
    check(!cpu.deserialize(r, &err), "cpu rejects reserved flag bits");
    check(cpu.registers().a == before.a && cpu.registers().pc == before.pc,
          "cpu state unchanged on rejection");
    check(cpu.cycles() == before_cycles, "cpu cycles unchanged on rejection");

    // Truncated body.
    bytes.resize(10);
    bluenes::ByteReader r2(bytes.data(), bytes.size());
    check(!cpu.deserialize(r2, &err), "cpu rejects truncated body");
    check(cpu.registers().pc == before.pc, "cpu unchanged after truncation");
}

void test_controller_roundtrip_and_bounds() {
    bluenes::Controller c;
    c.set_button(bluenes::Controller::kA, true);
    c.set_button(bluenes::Controller::kStart, true);
    c.latch();
    (void)c.read();
    (void)c.read();

    bluenes::ByteWriter w;
    check(c.serialize(w), "controller serialize");
    std::vector<std::uint8_t> bytes = w.data();
    bluenes::Controller c2;
    bluenes::ByteReader r(bytes.data(), bytes.size());
    std::string err;
    check(c2.deserialize(r, &err), "controller deserialize");

    // Read the remaining bits and verify they match the source's next reads.
    std::uint8_t src_next[8], dst_next[8];
    for (int i = 0; i < 8; ++i) { src_next[i] = c.read(); dst_next[i] = c2.read(); }
    for (int i = 0; i < 8; ++i) {
        check(src_next[i] == dst_next[i], "controller continuation matches");
    }

    // Out-of-range reads_remaining rejected.
    bluenes::ByteWriter bad;
    bad.u8(0); bad.u8(0); bad.u8(0); bad.i32(99);
    bluenes::Controller c3;
    bluenes::ByteReader rbad(bad.data().data(), bad.data().size());
    check(!c3.deserialize(rbad, &err), "controller rejects reads_remaining=99");
}

void test_dma_roundtrip_and_bounds() {
    bluenes::Dma d;
    d.request_oam_dma(0x02, /*cpu_cycle=*/0);  // 513 stall
    // Partially consume.
    bluenes::Cartridge cart;
    bluenes::Controller pad;
    bluenes::Ppu ppu(cart);
    bluenes::Bus bus(cart, pad, ppu, &d);
    bluenes::ByteWriter w;
    check(d.serialize(w), "dma serialize active");
    std::vector<std::uint8_t> bytes = w.data();

    bluenes::Dma d2;
    bluenes::ByteReader r(bytes.data(), bytes.size());
    std::string err;
    check(d2.deserialize(r, &err), "dma deserialize active");
    check(d2.active() && d2.remaining_cycles() == d.remaining_cycles(),
          "dma active + remaining round-trip");

    // Bad combos rejected.
    auto expect_reject = [&](std::uint8_t active, std::uint64_t rem, std::uint8_t xfer, const char* msg) {
        bluenes::ByteWriter b;
        b.u8(active); b.u8(0x02); b.u64(rem); b.u8(xfer);
        bluenes::Dma t;
        bluenes::ByteReader tr(b.data().data(), b.data().size());
        std::string e;
        check(!t.deserialize(tr, &e), msg);
    };
    expect_reject(1, 0, 0, "reject active rem=0");
    expect_reject(1, 1000, 0, "reject active rem=1000");
    expect_reject(1, 100, 1, "reject active+transferred");
    expect_reject(0, 5, 0, "reject inactive rem=5");
    // Valid edge: inactive, 0, transferred (post-completion) and inactive,0,0.
    auto expect_accept = [&](std::uint8_t active, std::uint64_t rem, std::uint8_t xfer, const char* msg) {
        bluenes::ByteWriter b;
        b.u8(active); b.u8(0x02); b.u64(rem); b.u8(xfer);
        bluenes::Dma t;
        bluenes::ByteReader tr(b.data().data(), b.data().size());
        std::string e;
        check(t.deserialize(tr, &e), msg);
    };
    expect_accept(0, 0, 0, "accept initial inactive");
    expect_accept(0, 0, 1, "accept completed inactive");
    // Odd-parity request produces a 514-cycle stall; both live state and
    // the serialize/deserialize round-trip must accept it.
    bluenes::Dma d_odd;
    const std::uint64_t stall_odd = d_odd.request_oam_dma(0x03, /*cpu_cycle=*/1);
    check(stall_odd == 514, "odd-cycle DMA stall is 514");
    check(d_odd.active() && d_odd.remaining_cycles() == 514,
          "odd-cycle DMA active with 514 remaining");
    bluenes::ByteWriter w_odd;
    check(d_odd.serialize(w_odd), "odd-cycle DMA serialize");
    bluenes::Dma d_odd2;
    bluenes::ByteReader r_odd(w_odd.data().data(), w_odd.data().size());
    std::string err_odd;
    check(d_odd2.deserialize(r_odd, &err_odd), "odd-cycle DMA deserialize");
    check(d_odd2.active() && d_odd2.remaining_cycles() == 514,
          "odd-cycle DMA round-trip preserves 514");
    expect_accept(1, 514, 0, "accept active rem=514");
    expect_reject(1, 515, 0, "reject active rem=515");
}

void test_apu_and_bus_roundtrip() {
    bluenes::Apu a;
    a.tick(); a.tick();
    bluenes::ByteWriter w;
    check(a.serialize(w), "apu serialize");
    bluenes::Apu a2;
    bluenes::ByteReader r(w.data().data(), w.data().size());
    std::string err;
    check(a2.deserialize(r, &err), "apu deserialize");

    bluenes::Cartridge cart;
    bluenes::Controller pad;
    bluenes::Ppu ppu(cart);
    bluenes::Bus bus(cart, pad, ppu, nullptr);
    bus.reset();
    for (int i = 0; i < 2048; ++i) {
        bus.write(static_cast<std::uint16_t>(i), static_cast<std::uint8_t>(i & 0xFF));
    }
    bluenes::ByteWriter bw;
    check(bus.serialize(bw), "bus serialize");
    bluenes::Bus bus2(cart, pad, ppu, nullptr);
    bluenes::ByteReader br(bw.data().data(), bw.data().size());
    check(bus2.deserialize(br, &err), "bus deserialize");
    for (int i = 0; i < 2048; ++i) {
        check(bus2.read(static_cast<std::uint16_t>(i)) ==
              static_cast<std::uint8_t>(i & 0xFF),
              "bus ram round-trip byte " + std::to_string(i));
    }
    // Truncated bus chunk rejected and ram untouched.
    std::vector<std::uint8_t> short_bytes(bw.data().begin(), bw.data().begin() + 100);
    bluenes::ByteReader br2(short_bytes.data(), short_bytes.size());
    check(!bus2.deserialize(br2, &err), "bus rejects truncated ram");
    check(bus2.read(0) == 0x00, "bus unchanged after truncation (byte 0 = 0)");
}

}  // namespace

int main() {
    test_cpu_roundtrip_preserves_callbacks_and_state();
    test_cpu_irq_continuation_after_load();
    test_cpu_rejection_keeps_state();
    test_controller_roundtrip_and_bounds();
    test_dma_roundtrip_and_bounds();
    test_apu_and_bus_roundtrip();
    if (failures != 0) {
        std::cerr << "save_state_subsystems_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "save_state_subsystems_test: PASS\n";
    return 0;
}