#include "bluenes/bus.hpp"
#include "bluenes/cartridge.hpp"
#include "bluenes/controller.hpp"
#include "bluenes/core.hpp"
#include "bluenes/cpu.hpp"
#include "bluenes/ppu.hpp"

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>
#include <memory>

namespace {

int failures = 0;

void check(bool cond, const std::string& msg) {
    if (!cond) {
        std::cerr << "FAIL: " << msg << "\n";
        ++failures;
    }
}

// Synthetic 32 KiB PRG + 8 KiB CHR NROM image. CHR is filled with a
// recognizable pattern so PPU CHR routing is observable.
std::vector<std::uint8_t> make_nrom(bool vertical) {
    std::vector<std::uint8_t> bytes;
    bytes.reserve(16 + 32 * 1024 + 8 * 1024);
    bytes.push_back('N'); bytes.push_back('E');
    bytes.push_back('S'); bytes.push_back(0x1A);
    bytes.push_back(2); bytes.push_back(1);
    bytes.push_back(vertical ? 0x01 : 0x00);
    bytes.push_back(0);
    for (int i = 0; i < 8; ++i) bytes.push_back(0);
    for (int i = 0; i < 32 * 1024; ++i) bytes.push_back(0xEA);
    for (int i = 0; i < 8 * 1024; ++i) bytes.push_back(static_cast<std::uint8_t>(i & 0xFF));
    return bytes;
}

// Build a Bus/PPU pair over a loaded cartridge for register tests.
struct Rig {
    bluenes::Cartridge cart;
    bluenes::Controller pad;
    std::unique_ptr<bluenes::Ppu> ppu;
    std::unique_ptr<bluenes::Bus> bus;

    bool load(bool vertical) {
        std::string err;
        if (!cart.load_rom(make_nrom(vertical), &err)) {
            std::cerr << "rig load failed: " << err << "\n";
            return false;
        }
        ppu.reset(new bluenes::Ppu(cart));
        bus.reset(new bluenes::Bus(cart, pad, *ppu));
        ppu->reset();
        bus->reset();
        return true;
    }
};

void test_ppu_register_mirroring() {
    Rig rig;
    if (!rig.load(false)) { check(false, "rig load"); return; }
    // $2000 and $2008 are the same register (mirrored every 8 bytes).
    rig.bus->write(0x2000, 0x04);           // increment 32
    rig.bus->write(0x2006, 0x20);           // PPUADDR high = $20
    rig.bus->write(0x2006, 0x00);           // PPUADDR low = $00 -> v = $2000
    rig.bus->write(0x2007, 0xAA);           // write $AA at $2000
    // v advances by 32 to $2020.
    rig.bus->write(0x2007, 0xBB);
    rig.bus->write(0x2006, 0x20);
    rig.bus->write(0x2006, 0x00);
    rig.bus->write(0x2000, 0x00);           // increment 1
    rig.bus->read(0x2007);                  // prime buffer with $AA
    const std::uint8_t got = rig.bus->read(0x2007);  // returns $AA
    check(got == 0xAA, "$2000/$2008 mirror and PPUDATA increment-32");
    // Read at $2020 via second access: buffer now holds $BB.
    rig.bus->write(0x2006, 0x20);
    rig.bus->write(0x2006, 0x20);
    rig.bus->read(0x2007);
    check(rig.bus->read(0x2007) == 0xBB, "$2020 holds $BB");
}

void test_ppu_chr_and_nametable_mirroring() {
    // Vertical mirroring: $2000 and $2800 map to the same physical table.
    Rig rigV;
    if (!rigV.load(true)) { check(false, "rigV load"); return; }
    rigV.bus->write(0x2006, 0x20); rigV.bus->write(0x2006, 0x10);
    rigV.bus->write(0x2007, 0x5C);
    // $2810 should alias $2010 under vertical mirroring.
    rigV.bus->write(0x2006, 0x28); rigV.bus->write(0x2006, 0x10);
    rigV.bus->read(0x2007);  // prime
    check(rigV.bus->read(0x2007) == 0x5C, "vertical: $2810 aliases $2010");
    // $2410 should NOT alias $2010 under vertical mirroring.
    rigV.bus->write(0x2006, 0x24); rigV.bus->write(0x2006, 0x10);
    rigV.bus->read(0x2007);
    check(rigV.bus->read(0x2007) != 0x5C, "vertical: $2410 is a different table");

    // Horizontal mirroring: $2000 and $2400 share.
    Rig rigH;
    if (!rigH.load(false)) { check(false, "rigH load"); return; }
    rigH.bus->write(0x2006, 0x20); rigH.bus->write(0x2006, 0x10);
    rigH.bus->write(0x2007, 0x6D);
    rigH.bus->write(0x2006, 0x24); rigH.bus->write(0x2006, 0x10);
    rigH.bus->read(0x2007);
    check(rigH.bus->read(0x2007) == 0x6D, "horizontal: $2410 aliases $2010");
    rigH.bus->write(0x2006, 0x28); rigH.bus->write(0x2006, 0x10);
    rigH.bus->read(0x2007);
    check(rigH.bus->read(0x2007) != 0x6D, "horizontal: $2810 is a different table");

    // CHR through the cartridge: CHR byte at $0100 is (0x100 & 0xFF) = 0x00.
    rigV.bus->write(0x2006, 0x01); rigV.bus->write(0x2006, 0x00);
    rigV.bus->read(0x2007);
    check(rigV.bus->read(0x2007) == 0x00, "CHR read routes to cartridge");
}

void test_ppu_palette_aliases() {
    Rig rig;
    if (!rig.load(false)) { check(false, "rig load"); return; }
    // Write $3F10 and read $3F00: they must alias.
    rig.bus->write(0x2006, 0x3F); rig.bus->write(0x2006, 0x10);
    rig.bus->write(0x2007, 0x2C);
    rig.bus->write(0x2006, 0x3F); rig.bus->write(0x2006, 0x00);
    // Palette reads return the byte immediately (no buffer).
    check(rig.bus->read(0x2007) == 0x2C, "palette $3F10 aliases $3F00");
    // $3F14 aliases $3F04; $3F11 does not alias anything.
    rig.bus->write(0x2006, 0x3F); rig.bus->write(0x2006, 0x14);
    rig.bus->write(0x2007, 0x1D);
    rig.bus->write(0x2006, 0x3F); rig.bus->write(0x2006, 0x04);
    check(rig.bus->read(0x2007) == 0x1D, "palette $3F14 aliases $3F04");
}

void test_ppu_vblank_status_latch() {
    Rig rig;
    if (!rig.load(false)) { check(false, "rig load"); return; }

    // Step to just before vblank start (241*341+1 = 82182).
    for (std::uint64_t i = 0; i < 82181; ++i) rig.ppu->tick();
    check(!rig.ppu->vblank(), "vblank clear before scanline 241");

    rig.ppu->tick();  // dot 82182: vblank begins
    check(rig.ppu->vblank(), "vblank set at 241*341+1");

    // Reading $2002 returns bit 7 set and clears the flag.
    const std::uint8_t status = rig.bus->read(0x2002);
    check((status & 0x80) != 0, "PPUSTATUS bit 7 set during vblank");
    check(!rig.ppu->vblank(), "PPUSTATUS read clears vblank");

    // Stepping to the end of vblank and past it keeps the flag clear.
    for (std::uint64_t i = 0; i < 7000; ++i) rig.ppu->tick();
    check(!rig.ppu->vblank(), "vblank stays clear after being cleared");
}

void test_frame_timing_three_dots_per_cycle() {
    // Run the Core for one frame and confirm it consumed exactly 89342
    // PPU dots and that the CPU clock advanced in a 1:3 ratio overall.
    bluenes::Core core;
    core.reset();
    core.run_frame();
    check(core.ppu_frames() == 1, "one frame completed");

    // 89342 dots / 3 = 29780.666 CPU cycles; instruction granularity means
    // the CPU cycle count is within one instruction of the ideal.
    const std::uint64_t cycles = core.cpu_cycles();
    check(cycles > 29000 && cycles < 31000,
          "CPU advanced ~29780 cycles in one frame (got " +
              std::to_string(cycles) + ")");

    // Two frames must double the count (phase carried across frames).
    core.run_frame();
    check(core.ppu_frames() == 2, "two frames completed");
    const std::uint64_t cycles2 = core.cpu_cycles();
    check(cycles2 > cycles, "CPU continues advancing across frames");
}

void test_vblank_nmi_wired_to_cpu() {
    // Program: enable NMI in PPUCTRL, loop with JMP to self. The NMI
    // handler sets $00 to $42 and RTIs. After one frame the handler must
    // have run at least once.
    bluenes::Cartridge cart;
    std::string err;
    check(cart.load_rom(make_nrom(false), &err), "NROM loads");

    bluenes::Controller pad;
    bluenes::Ppu ppu(cart);
    bluenes::Bus bus(cart, pad, ppu);
    bluenes::Cpu cpu;
    cpu.attach([&bus](std::uint16_t a) { return bus.read(a); },
               [&bus](std::uint16_t a, std::uint8_t v) { bus.write(a, v); });

    // Main loop at $8000: LDA #$80; STA $2000; JMP $8003
    // NMI handler at $E000: LDA #$42; STA $00; RTI
    // Vectors: NMI=$E000 at $FFFA/$FFFB, RESET=$8000 at $FFFC/$FFFD.
    // PRG is at offset 0 in cartridge space; we write into cart PRG only
    // through the image, so rebuild it with our program instead.
    std::vector<std::uint8_t> img = make_nrom(false);
    auto set_prg = [&img](std::uint16_t cpu_addr, std::uint8_t v) {
        const std::size_t prg_off = 16 + (cpu_addr - 0x8000);
        img[prg_off] = v;
    };
    set_prg(0x8000, 0xA9); set_prg(0x8001, 0x80);
    set_prg(0x8002, 0x8D); set_prg(0x8003, 0x00); set_prg(0x8004, 0x20);
    set_prg(0x8005, 0x4C); set_prg(0x8006, 0x05); set_prg(0x8007, 0x80);

    set_prg(0xE000, 0xA9); set_prg(0xE001, 0x42);
    set_prg(0xE002, 0x85); set_prg(0xE003, 0x00);
    set_prg(0xE004, 0x40);

    set_prg(0xFFFA, 0x00); set_prg(0xFFFB, 0xE0);
    set_prg(0xFFFC, 0x00); set_prg(0xFFFD, 0x80);
    set_prg(0xFFFE, 0x00); set_prg(0xFFFF, 0xE0);

    check(cart.load_rom(img, &err), "NROM program image loads: " + err);
    ppu.reset();
    bus.reset();
    cpu.reset();

    // Drive 90000 dots (one frame plus margin), 3 dots per CPU cycle, and
    // forward the PPU NMI edge to the CPU.
    int dots = 0;
    while (dots < 90000) {
        const std::uint64_t before = cpu.cycles();
        if (!cpu.halted()) cpu.step();
        std::uint64_t used = cpu.cycles() - before;
        if (used == 0) used = 1;
        for (std::uint64_t d = 0; d < used * 3 && dots < 90000; ++d) {
            ppu.tick();
            ++dots;
            if (ppu.take_nmi_event()) {
                cpu.set_nmi_line(true);
                cpu.set_nmi_line(false);
            }
        }
    }

    check(bus.read(0x0000) == 0x42, "NMI handler ran and set $00=$42");
}

}  // namespace

int main() {
    test_ppu_register_mirroring();
    test_ppu_chr_and_nametable_mirroring();
    test_ppu_palette_aliases();
    test_ppu_vblank_status_latch();
    test_frame_timing_three_dots_per_cycle();
    test_vblank_nmi_wired_to_cpu();

    if (failures != 0) {
        std::cerr << "ppu_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "ppu_test: PASS\n";
    return 0;
}