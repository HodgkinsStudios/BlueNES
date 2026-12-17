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

// Advance a fresh Ppu to the target frame-relative dot from reset.
void advance_from_reset(std::uint64_t n, bluenes::Ppu& ppu) {
    for (std::uint64_t i = 0; i < n; ++i) ppu.tick();
}

// Set a known OAM byte via the real $2003/$2004 write path, then position
// OAMADDR at that byte and read $2004.
//   - expected_val: what $2004 should return in the tested condition
//   - expect_oamaddr_after: what OAMADDR should be after the read
void run_case(int line, int dot, std::uint8_t mask,
              std::uint8_t sentinel_addr, std::uint8_t sentinel_oam_byte,
              std::uint8_t expected_val, const char* why) {
    bluenes::Cartridge cart;
    bluenes::Ppu ppu(cart);
    ppu.reset();
    // Seed OAM BEFORE enabling rendering: with the new active-render $2004
    // write rule, a seed at dot 0 of visible line 0 with rendering enabled
    // would not mutate OAM. Setting PPUMASK after the seed keeps the seed a
    // legitimate write.
    ppu.write_register(0x2003, sentinel_addr);
    ppu.write_register(0x2004, sentinel_oam_byte);
    ppu.write_register(0x2001, mask);
    const std::uint64_t target =
        static_cast<std::uint64_t>(line) * kDotsPerLine + static_cast<std::uint64_t>(dot);
    advance_from_reset(target, ppu);
    ppu.write_register(0x2003, sentinel_addr);  // re-position OAMADDR (write-only $2003 is fine anytime)
    const std::uint8_t got = ppu.read_register(0x2004);
    check(got == expected_val,
          std::string("line ") + std::to_string(line) + " dot " +
          std::to_string(dot) + " " + why + " expected=0x" +
          std::to_string(expected_val) + " got=0x" + std::to_string(got));
    check(ppu.oam().address() == sentinel_addr,
          std::string("OAMADDR stable after read at line ") +
          std::to_string(line) + " dot " + std::to_string(dot));
}

void test_visible_clear_window_dots_1_to_64() {
    // Visible line 0 and 239, dots 0, 1, 64, 65; mask has bg+spr (0x1E).
    // Rendering enabled:
    //   dot 0  -> outside clear -> primary OAM byte returned
    //   dot 1  -> inside clear  -> 0xFF
    //   dot 64 -> inside clear  -> 0xFF
    //   dot 65 -> outside clear -> primary OAM byte returned
    const int lines[] = {0, 239};
    const int dots[] = {0, 1, 64, 65};
    for (int line : lines) {
        for (int dot : dots) {
            const bool in_clear = (dot >= 1 && dot <= 64);
            const std::uint8_t expected = in_clear ? 0xFF : 0x5A;
            run_case(line, dot, 0x1E, /*sentinel_addr=*/0x10,
                     /*sentinel_oam_byte=*/0x5A, expected,
                     in_clear ? "visible clear window"
                              : "visible outside clear window");
        }
    }
}

void test_forced_blank_and_vblank_return_primary() {
    // Forced blank (mask 0x00): even inside dots 1..64 the primary OAM byte
    // is returned. Vblank line 250 dot 30: primary OAM byte returned.
    for (int dot : {1, 30, 64}) {
        run_case(0, dot, 0x00, 0x10, 0x5A, 0x5A, "forced blank in clear window");
    }
    run_case(250, 30, 0x1E, 0x10, 0x5A, 0x5A, "vblank line 250 dot 30");
}

void test_bg_only_and_sprite_only_both_clear() {
    // Either background or sprites enabled triggers the clear.
    for (std::uint8_t m : { static_cast<std::uint8_t>(0x08),   // bg only
                            static_cast<std::uint8_t>(0x10) }) {  // sprite only
        for (int dot : {1, 32, 64}) {
            run_case(100, dot, m, 0x10, 0x5A, 0xFF,
                     m == 0x08 ? "bg-only clear" : "sprite-only clear");
        }
        // Outside clear window returns primary.
        run_case(100, 65, m, 0x10, 0x5A, 0x5A,
                 m == 0x08 ? "bg-only outside" : "sprite-only outside");
        run_case(100, 0, m, 0x10, 0x5A, 0x5A,
                 m == 0x08 ? "bg-only dot0" : "sprite-only dot0");
    }
}

void test_latch_drive_in_clear_window() {
    // In the clear window, the read drives the latch with $FF.
    bluenes::Cartridge cart;
    bluenes::Ppu ppu(cart);
    ppu.reset();
    ppu.write_register(0x2001, 0x1E);
    // Seed latch to 0x00 by writing $00 to $2006.
    ppu.write_register(0x2006, 0x00);
    // Advance to visible line 50 dot 1 (inside clear).
    const std::uint64_t target =
        static_cast<std::uint64_t>(50) * kDotsPerLine + 1;
    advance_from_reset(target, ppu);
    const std::uint8_t v = ppu.read_register(0x2004);
    check(v == 0xFF, "$2004 read in clear window returns $FF");
    // Write-only read immediately observes the latch: $FF was driven.
    const std::uint8_t latch = ppu.read_register(0x2006);
    check(latch == 0xFF, "$2004 clear-window read drives full latch to $FF");
}

void test_attributes_unaffected_outside_clear_window() {
    // Outside clear window, an attribute byte ($12) still reads with bits 2..4
    // masked (0xE3), just as before the secondary-clear pass.
    bluenes::Cartridge cart;
    bluenes::Ppu ppu(cart);
    ppu.reset();
    ppu.write_register(0x2003, 0x12);
    ppu.write_register(0x2004, 0xFF);
    ppu.write_register(0x2001, 0x1E);
    // Outside clear window (dot 65 of line 10): attribute read returns 0xE3.
    const std::uint64_t target =
        static_cast<std::uint64_t>(10) * kDotsPerLine + 65;
    advance_from_reset(target, ppu);
    ppu.write_register(0x2003, 0x12);
    const std::uint8_t v = ppu.read_register(0x2004);
    check(v == 0xE3, "attribute byte outside clear window returns 0xE3");
    // Inside clear window: $2004 returns $FF regardless of OAMADDR.
    bluenes::Cartridge cart2;
    bluenes::Ppu ppu2(cart2);
    ppu2.reset();
    ppu2.write_register(0x2003, 0x12);
    ppu2.write_register(0x2004, 0xFF);
    ppu2.write_register(0x2001, 0x1E);
    const std::uint64_t target2 =
        static_cast<std::uint64_t>(10) * kDotsPerLine + 10;
    advance_from_reset(target2, ppu2);
    ppu2.write_register(0x2003, 0x12);
    const std::uint8_t v2 = ppu2.read_register(0x2004);
    check(v2 == 0xFF, "attribute byte inside clear window reads $FF");
}

}  // namespace

int main() {
    test_visible_clear_window_dots_1_to_64();
    test_forced_blank_and_vblank_return_primary();
    test_bg_only_and_sprite_only_both_clear();
    test_latch_drive_in_clear_window();
    test_attributes_unaffected_outside_clear_window();
    if (failures != 0) {
        std::cerr << "oam_secondary_clear_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "oam_secondary_clear_test: PASS\n";
    return 0;
}
