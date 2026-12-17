#include "bluenes/cartridge.hpp"
#include "bluenes/ppu.hpp"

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

constexpr std::uint64_t kDotsPerLine = 341;

// Tick exactly n dots from the current state. Callers use a fresh Ppu after
// reset() so the current state is dot_ == 0 and this is the only tick loop
// run on that instance before the sentinel / probe.
void advance_from_reset(std::uint64_t n, bluenes::Ppu& ppu) {
    for (std::uint64_t i = 0; i < n; ++i) ppu.tick();
}

// One case: at (scanline, dot), with PPUMASK = mask, the sequence is
//   1) advance to just-before the target dot from reset (line*341 + dot)
//   2) set OAMADDR to sentinel (0x55) through $2003
//   3) tick exactly once; this processes dot_before == target dot
//   4) assertion: expected OAMADDR after the tick.
// Because a fresh Ppu is used per case, the single advance is exact and there
// is no state carry-over between cases.
void run_case(int scanline, int dot, std::uint8_t mask,
              std::uint8_t expect_after, const char* why) {
    bluenes::Cartridge cart;
    bluenes::Ppu ppu(cart);
    ppu.reset();
    ppu.write_register(0x2001, mask);
    const std::uint64_t target = static_cast<std::uint64_t>(scanline) * kDotsPerLine
                               + static_cast<std::uint64_t>(dot);
    advance_from_reset(target, ppu);
    ppu.write_register(0x2003, 0x55);
    check(ppu.oam().address() == 0x55,
          std::string("precondition: OAMADDR=0x55 before tick ") + why);
    ppu.tick();  // processes dot_before == target
    check(ppu.oam().address() == expect_after,
          std::string("OAMADDR after processing dot ") + why +
          " expected=0x" + std::to_string(expect_after));
}

void test_matrix() {
    struct Mask { std::uint8_t v; const char* name; bool rendering; };
    const Mask masks[] = {
        {0x00, "mask=00", false},
        {0x08, "mask=08", true},
        {0x10, "mask=10", true},
        {0x18, "mask=18", true},
    };
    struct Line { int n; const char* name; bool window_line; };
    const Line lines[] = {
        {0,   "line0",   true},
        {239, "line239", true},
        {240, "line240", false},   // post-render, no clear
        {250, "line250", false},   // vblank, no clear
        {261, "line261", true},    // pre-render, clears when rendering on
    };
    struct Dot { int n; bool in_window; };
    const Dot dots[] = {
        {256, false},  // before window
        {257, true},   // first clear dot
        {320, true},   // last clear dot
        {321, false},  // after window
    };
    for (const auto& L : lines) {
        for (const auto& D : dots) {
            for (const auto& M : masks) {
                const bool should_clear =
                    L.window_line && D.in_window && M.rendering;
                const std::uint8_t expect = should_clear ? 0x00 : 0x55;
                char why[96];
                std::snprintf(why, sizeof(why), "%s %s %s",
                              L.name, std::to_string(D.n).c_str(), M.name);
                run_case(L.n, D.n, M.v, expect, why);
            }
        }
    }
}

void test_oam_memory_contents_unaffected() {
    bluenes::Cartridge cart;
    bluenes::Ppu ppu(cart);
    ppu.reset();
    // Seed OAM before enabling rendering (active-render $2004 writes do not
    // mutate OAM).
    for (int i = 0; i < 8; ++i) {
        ppu.write_register(0x2003, static_cast<std::uint8_t>(i));
        ppu.write_register(0x2004, static_cast<std::uint8_t>(0xA0 + i));
    }
    ppu.write_register(0x2001, 0x1E);
    // Advance to line 100 dot 256 from reset, set sentinel OAMADDR, tick
    // exactly once (processes 256, no clear), tick again (processes 257,
    // clears). OAM data bytes must remain.
    advance_from_reset(static_cast<std::uint64_t>(100) * kDotsPerLine + 256, ppu);
    ppu.write_register(0x2003, 0x55);
    ppu.tick();  // processes 256, no clear
    check(ppu.oam().address() == 0x55, "OAMADDR not cleared at dot 256");
    ppu.tick();  // processes 257, clears
    check(ppu.oam().address() == 0x00, "OAMADDR cleared at dot 257");
for (int i = 0; i < 8; ++i) {
    check(ppu.oam().byte_at(i) == static_cast<std::uint8_t>(0xA0 + i),
          "OAM byte " + std::to_string(i) + " unchanged by clear");
}
}

void test_prerender_is_not_vblank() {
    bluenes::Cartridge cart;
    bluenes::Ppu ppu(cart);
    ppu.reset();
    ppu.write_register(0x2001, 0x1E);
    // Advance to line 261 dot 257 from reset. This is the pre-render line,
    // not vblank; vblank() must be false.
    advance_from_reset(static_cast<std::uint64_t>(261) * kDotsPerLine + 257, ppu);
    check(!ppu.vblank(), "pre-render line 261 dot 257 is not vblank");
    ppu.write_register(0x2003, 0x44);
    ppu.tick();  // processes dot 257, clears
    check(ppu.oam().address() == 0x00,
          "OAMADDR cleared at pre-render line 261 dot 257");
}

}  // namespace

int main() {
    test_matrix();
    test_oam_memory_contents_unaffected();
    test_prerender_is_not_vblank();
    if (failures != 0) {
        std::cerr << "oamaddr_clear_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "oamaddr_clear_test: PASS\n";
    return 0;
}