#include "bluenes/cartridge.hpp"
#include "bluenes/ppu.hpp"

#include <cstdint>
#include <iostream>
#include <string>

namespace {

int failures = 0;
void check(bool cond, const std::string& msg) {
    if (!cond) { std::cerr << "FAIL: " << msg << "\n"; ++failures; }
}

constexpr std::uint64_t kDotsPerLine = 341;

void advance_from_reset(std::uint64_t n, bluenes::Ppu& ppu) {
    for (std::uint64_t i = 0; i < n; ++i) ppu.tick();
}

void test_active_render_high_only_increment() {
    struct Case { std::uint8_t start; std::uint8_t expect; };
    const Case cases[] = {
        {0x00, 0x04}, {0x01, 0x05}, {0x02, 0x06}, {0x03, 0x07},
        {0x04, 0x08}, {0x11, 0x15}, {0x12, 0x16},
        {0xFC, 0x00}, {0xFD, 0x01}, {0xFE, 0x02}, {0xFF, 0x03},
    };
    for (const auto& c : cases) {
        bluenes::Cartridge cart;
        bluenes::Ppu ppu(cart);
        ppu.reset();
        // Seed OAM at c.start with 0x77 while PPUMASK is blank (0x00), so
        // the seed is a legitimate write; the active-render write later must
        // not mutate this stored byte.
        ppu.write_register(0x2003, c.start);
        ppu.write_register(0x2004, 0x77);
        check(ppu.oam().byte_at(c.start) == 0x77,
              "seed: OAM[0x" + std::to_string(c.start) + "] = 0x77 while blank");
        // Enable rendering, advance to visible line 100 dot 100 (active).
        ppu.write_register(0x2001, 0x1E);
        advance_from_reset(static_cast<std::uint64_t>(100) * kDotsPerLine + 100, ppu);
        // Reposition OAMADDR to c.start for the measured write.
        ppu.write_register(0x2003, c.start);
        check(ppu.oam().address() == c.start,
              "precondition: OAMADDR = 0x" + std::to_string(c.start));
        // Active-render $2004 write: no OAM mutation; OAMADDR high 6 +4 with
        // wrap, low 2 preserved. Drives the full latch with 0xAA.
        ppu.write_register(0x2004, 0xAA);
        check(ppu.oam().address() == c.expect,
              "active-render $2004 write from OAMADDR=0x" +
              std::to_string(c.start) + " -> 0x" + std::to_string(c.expect) +
              " (got 0x" + std::to_string(ppu.oam().address()) + ")");
        check(ppu.oam().byte_at(c.start) == 0x77,
              "active-render $2004 write does not mutate OAM[0x" +
              std::to_string(c.start) + "] (still 0x77)");
        // The write drove the latch with 0xAA; a write-only read observes it.
        const std::uint8_t latch = ppu.read_register(0x2006);
        check(latch == 0xAA,
              "active-render $2004 write drives latch with 0xAA "
              "(write-only read gives 0xAA)");
    }
}

void test_forced_blank_writes_and_increments() {
    // Forced blank (mask=0): $2004 write mutates OAM and OAMADDR increments by 1.
    bluenes::Cartridge cart;
    bluenes::Ppu ppu(cart);
    ppu.reset();
    ppu.write_register(0x2001, 0x00);  // forced blank
    ppu.write_register(0x2003, 0x10);
    ppu.write_register(0x2004, 0x5A);
    check(ppu.oam().address() == 0x11, "forced blank write increments by 1");
    check(ppu.oam().byte_at(0x10) == 0x5A, "forced blank write mutates OAM");
}

void test_vblank_writes_and_increments() {
    // VBlank line 250: $2004 write mutates OAM and increments by 1.
    bluenes::Cartridge cart;
    bluenes::Ppu ppu(cart);
    ppu.reset();
    ppu.write_register(0x2001, 0x1E);
    advance_from_reset(static_cast<std::uint64_t>(250) * kDotsPerLine + 30, ppu);
    ppu.write_register(0x2003, 0x20);
    ppu.write_register(0x2004, 0x6B);
    check(ppu.oam().address() == 0x21, "VBlank $2004 write increments by 1");
    check(ppu.oam().byte_at(0x20) == 0x6B, "VBlank $2004 write mutates OAM");
}

void test_fetch_window_writes_do_not_mutate_and_clear_addr() {
    // Fetch window dots 257..320 of visible lines: a $2004 write with
    // rendering enabled suppresses OAM mutation and applies the +4 high
    // increment at port entry; but the tick-level forced-zero overrides
    // OAMADDR to 0 during its own dots. Test dot 257 and dot 320.
    for (int dot : {257, 320}) {
        bluenes::Cartridge cart;
        bluenes::Ppu ppu(cart);
        ppu.reset();
        // Seed OAM before enabling rendering, so the seed is a legitimate write.
        ppu.write_register(0x2003, 0x30);
        ppu.write_register(0x2004, 0x7C);
        ppu.write_register(0x2001, 0x1E);
        advance_from_reset(static_cast<std::uint64_t>(100) * kDotsPerLine + dot, ppu);
        ppu.write_register(0x2003, 0x30);
        // Confirm the write is active-render (line 100 visible + rendering on).
        // It should NOT mutate OAM[0x30] (which holds 0x7C from the seed).
        const std::uint8_t before = ppu.oam().byte_at(0x30);
        ppu.write_register(0x2004, 0x7E);
        check(ppu.oam().byte_at(0x30) == before && before == 0x7C,
              "fetch window dot " + std::to_string(dot) +
              ": $2004 write does not mutate OAM[0x30]");
        // Port entry applies +4 high: from 0x30 -> 0x34 at the moment of
        // write. Then the tick forced-zero (next tick, dot_before still in
        // 257..320) will set OAMADDR to 0.
        // After the write, OAMADDR may be 0x34 if the tick-level clear has
        // not yet run for the current dot, or 0x00 if the write landed such
        // that the current tick's clear already ran. Assert either the +4
        // result or 0x00, then advance one tick and assert 0x00.
        const std::uint8_t mid = ppu.oam().address();
        check(mid == 0x34 || mid == 0x00,
              "fetch window dot " + std::to_string(dot) +
              ": OAMADDR after write is 0x34 (+4) or 0x00 (cleared), got 0x" +
              std::to_string(mid));
        ppu.tick();
        check(ppu.oam().address() == 0x00,
              "fetch window dot " + std::to_string(dot) +
              ": next tick clears OAMADDR to 0");
    }
}

void test_rendering_disabled_writes_and_increments() {
    // Active visible line but rendering disabled (mask 0): normal write.
    bluenes::Cartridge cart;
    bluenes::Ppu ppu(cart);
    ppu.reset();
    ppu.write_register(0x2001, 0x00);
    advance_from_reset(static_cast<std::uint64_t>(100) * kDotsPerLine + 100, ppu);
    ppu.write_register(0x2003, 0x40);
    ppu.write_register(0x2004, 0x8D);
    check(ppu.oam().address() == 0x41, "rendering disabled visible line write +1");
    check(ppu.oam().byte_at(0x40) == 0x8D, "rendering disabled visible line write mutates OAM");
}

void test_prerender_active_render_write_increments_high() {
    // Pre-render line 261 outside the forced-zero fetch window (e.g., dot 100):
    // rendering enabled -> active-render write (no mutation, +4 high wrap).
    bluenes::Cartridge cart;
    bluenes::Ppu ppu(cart);
    ppu.reset();
    ppu.write_register(0x2001, 0x1E);
    advance_from_reset(static_cast<std::uint64_t>(261) * kDotsPerLine + 100, ppu);
    ppu.write_register(0x2003, 0x50);
    const std::uint8_t before = ppu.oam().byte_at(0x50);
    ppu.write_register(0x2004, 0x9E);
    check(ppu.oam().address() == 0x54,
          "pre-render dot 100 active-render $2004 write +4 high wrap");
    check(ppu.oam().byte_at(0x50) == before,
          "pre-render dot 100 active-render write does not mutate OAM");
}

}  // namespace

int main() {
    test_active_render_high_only_increment();
    test_forced_blank_writes_and_increments();
    test_vblank_writes_and_increments();
    test_fetch_window_writes_do_not_mutate_and_clear_addr();
    test_rendering_disabled_writes_and_increments();
    test_prerender_active_render_write_increments_high();
    if (failures != 0) {
        std::cerr << "oam_write_active_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "oam_write_active_test: PASS\n";
    return 0;
}
