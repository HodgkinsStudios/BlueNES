#include "bluenes/bus.hpp"
#include "bluenes/cartridge.hpp"
#include "bluenes/controller.hpp"
#include "bluenes/dma.hpp"
#include "bluenes/framebuffer.hpp"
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

    std::vector<std::uint8_t> chr(8 * 1024, 0);
    auto solid = [&chr](int tile, std::uint8_t lo, std::uint8_t hi) {
        for (int row = 0; row < 8; ++row) {
            chr[tile * 16 + row] = lo;
            chr[tile * 16 + 8 + row] = hi;
        }
    };
    solid(0, 0x00, 0x00);  // transparent
    solid(1, 0xFF, 0x00);  // color 1
    solid(2, 0x00, 0xFF);  // color 2
    solid(3, 0xFF, 0xFF);  // color 3
    solid(4, 0xFF, 0x00);
    for (int y = 0; y < 8; ++y) chr[0x1000 + 16 + 8 + y] = 0xFF;
    bytes.insert(bytes.end(), chr.begin(), chr.end());
    return bytes;
}

void write_vram(bluenes::Bus& bus, std::uint16_t addr, std::uint8_t value) {
    bus.write(0x2006, static_cast<std::uint8_t>((addr >> 8) & 0x3F));
    bus.write(0x2006, static_cast<std::uint8_t>(addr & 0xFF));
    bus.write(0x2007, value);
}

// Visible scanlines are 0..239, each 341 dots. A flag set during scanline Y
// is readable after that scanline completes and before the pre-render clear
// at scanline 261, dot 0. These helpers stop right at that boundary.
constexpr std::uint64_t kDotsPerScanline = 341;
constexpr std::uint64_t kPrerenderClearDot = 261u * 341u;

struct Rig {
    bluenes::Cartridge cart;
    bluenes::Controller pad;
    bluenes::Ppu ppu;
    bluenes::Dma dma;
    bluenes::Bus bus;

    Rig() : ppu(cart), bus(cart, pad, ppu, &dma) {}

    bool load() {
        std::string err;
        if (!cart.load_rom(make_nrom(), &err)) {
            std::cerr << "rig load: " << err << "\n";
            return false;
        }
        ppu.reset();
        bus.reset();
        return true;
    }

    void run_dots(std::uint64_t n) {
        for (std::uint64_t i = 0; i < n; ++i) ppu.tick();
    }

    void run_frame() { run_dots(89342); }

    // Advance to just before the pre-render clear (scanline 261 dot 0).
    // Flags set during visible scanlines are still latched here.
    void run_until_before_prerender() { run_dots(kPrerenderClearDot); }

    // Advance past the pre-render clear to the start of the next visible
    // frame. Flags latched in the previous frame are now cleared.
    void run_past_prerender() {
        run_dots(kDotsPerScanline);  // past scanline 261 dot 0 and its row
    }
};

void set_sprite(bluenes::Bus& bus, int index, std::uint8_t y, std::uint8_t tile,
                std::uint8_t attr, std::uint8_t x) {
    bus.write(0x2003, static_cast<std::uint8_t>((index * 4) & 0xFF));
    bus.write(0x2004, y);
    bus.write(0x2004, tile);
    bus.write(0x2004, attr);
    bus.write(0x2004, x);
}

void setup_blank_bg(bluenes::Bus& bus) {
    for (std::uint16_t a = 0x2000; a < 0x23C0; ++a) write_vram(bus, a, 0x00);
    for (std::uint16_t a = 0x23C0; a < 0x2400; ++a) write_vram(bus, a, 0x00);
    write_vram(bus, 0x3F00, 0x0F);
    write_vram(bus, 0x3F01, 0x16);
    write_vram(bus, 0x3F11, 0x2A);
    write_vram(bus, 0x3F12, 0x12);
}

// Fill background rows 0..N with opaque tile 1 (color 1) so a scanline
// sample anywhere in 0..(N*8+7) sees a nontransparent background.
void setup_opaque_bg_rows(bluenes::Bus& bus, int tile_rows) {
    for (int row = 0; row < tile_rows; ++row) {
        for (int col = 0; col < 32; ++col) {
            write_vram(bus,
                       static_cast<std::uint16_t>(0x2000 + row * 32 + col),
                       0x01);
        }
    }
    for (std::uint16_t a = 0x23C0; a < 0x2400; ++a) write_vram(bus, a, 0x00);
    write_vram(bus, 0x3F00, 0x0F);
    write_vram(bus, 0x3F01, 0x16);
    write_vram(bus, 0x3F11, 0x2A);
}

void test_sprite_renders_over_background() {
    Rig r;
    if (!r.load()) { check(false, "rig load"); return; }
    setup_blank_bg(r.bus);
    set_sprite(r.bus, 0, 10, 1, 0x00, 20);  // covers y=11..18, x=20..27

    r.bus.write(0x2000, 0x00);
    r.bus.write(0x2005, 0x00);
    r.bus.write(0x2005, 0x00);
    r.bus.write(0x2001, 0x1E);
    r.run_frame();

    std::uint8_t r1 = 0, g1 = 0, b1 = 0;
    bluenes::Ppu::palette_rgb(0x2A, r1, g1, b1);
    check(r.ppu.framebuffer().r(24, 14) == r1, "sprite pixel at (24,14) r");
    check(r.ppu.framebuffer().g(24, 14) == g1, "sprite pixel at (24,14) g");
    check(r.ppu.framebuffer().b(24, 14) == b1, "sprite pixel at (24,14) b");

    std::uint8_t rb = 0, gb = 0, bb = 0;
    bluenes::Ppu::palette_rgb(0x0F, rb, gb, bb);
    check(r.ppu.framebuffer().r(10, 14) == rb, "bg pixel at (10,14)");
}

void test_sprite_pattern_table_is_independent_of_background() {
    for (const auto ctrl : {0x00u, 0x08u, 0x10u, 0x18u}) {
        Rig r;
        if (!r.load()) { check(false, "rig load"); return; }
        setup_blank_bg(r.bus);
        set_sprite(r.bus, 0, 10, 1, 0, 20);
        r.bus.write(0x2000, static_cast<std::uint8_t>(ctrl));
        r.bus.write(0x2005, 0);
        r.bus.write(0x2005, 0);
        r.bus.write(0x2001, 0x1E);
        r.run_frame();
        std::uint8_t red = 0, green = 0, blue = 0;
        bluenes::Ppu::palette_rgb((ctrl & 8) ? 0x12 : 0x2A, red, green, blue);
        const auto& fb = r.ppu.framebuffer();
        check(fb.r(24, 14) == red && fb.g(24, 14) == green && fb.b(24, 14) == blue,
              "8x8 sprite table follows only PPUCTRL bit 3, ctrl=" + std::to_string(ctrl));
    }
}

void test_sprite_priority_behind_background() {
    Rig r;
    if (!r.load()) { check(false, "rig load"); return; }
    // Background opaque on rows 0..23 (three tile rows), so the sampled
    // scanline y=14 is genuinely covered.
    setup_opaque_bg_rows(r.bus, 3);

    // Sprite 0 at OAM y=10 (top row 11), attribute bit 5 => behind background.
    set_sprite(r.bus, 0, 10, 2, 0x20, 20);

    r.bus.write(0x2000, 0x00);
    r.bus.write(0x2005, 0x00);
    r.bus.write(0x2005, 0x00);
    r.bus.write(0x2001, 0x1E);
    r.run_frame();

    std::uint8_t bg = 0, gg = 0, bb = 0;
    bluenes::Ppu::palette_rgb(0x16, bg, gg, bb);
    check(r.ppu.framebuffer().r(24, 14) == bg,
          "behind-bg sprite shows bg color at (24,14) r");
    check(r.ppu.framebuffer().g(24, 14) == gg,
          "behind-bg sprite shows bg color at (24,14) g");
    check(r.ppu.framebuffer().b(24, 14) == bb,
          "behind-bg sprite shows bg color at (24,14) b");
}

void test_sprite_zero_hit_requires_both_opaque() {
    Rig r;
    if (!r.load()) { check(false, "rig load"); return; }
    setup_opaque_bg_rows(r.bus, 3);
    set_sprite(r.bus, 0, 10, 1, 0x00, 20);  // over opaque bg row 14

    r.bus.write(0x2000, 0x00);
    r.bus.write(0x2005, 0x00);
    r.bus.write(0x2005, 0x00);
    r.bus.write(0x2001, 0x1E);

    // Stop before pre-render so the flag is still latched.
    r.run_until_before_prerender();
    const std::uint8_t status = r.bus.read(0x2002);
    check((status & 0x40) != 0, "sprite-0 hit set on opaque overlap");

    // Cross the pre-render clear and confirm the flag goes away.
    r.run_past_prerender();
    const std::uint8_t status_after = r.bus.read(0x2002);
    check((status_after & 0x40) == 0,
          "sprite-0 hit cleared by pre-render");
}

void test_sprite_zero_no_hit_on_transparent_bg() {
    Rig r;
    if (!r.load()) { check(false, "rig load"); return; }
    setup_blank_bg(r.bus);
    set_sprite(r.bus, 0, 10, 1, 0x00, 20);

    r.bus.write(0x2000, 0x00);
    r.bus.write(0x2005, 0x00);
    r.bus.write(0x2005, 0x00);
    r.bus.write(0x2001, 0x1E);

    r.run_until_before_prerender();
    const std::uint8_t status = r.bus.read(0x2002);
    check((status & 0x40) == 0, "no sprite-0 hit on transparent bg");
}

void test_sprite_zero_no_hit_at_x255() {
    Rig r;
    if (!r.load()) { check(false, "rig load"); return; }
    setup_opaque_bg_rows(r.bus, 3);

    // Sprite 0 at x=255: only the single pixel at x=255 is on screen, and
    // that pixel must not trigger sprite-0 hit.
    set_sprite(r.bus, 0, 10, 1, 0x00, 255);

    r.bus.write(0x2000, 0x00);
    r.bus.write(0x2005, 0x00);
    r.bus.write(0x2005, 0x00);
    r.bus.write(0x2001, 0x1E);

    r.run_until_before_prerender();
    const std::uint8_t status = r.bus.read(0x2002);
    check((status & 0x40) == 0, "no sprite-0 hit for pixel at x=255");
}

void test_sprite_zero_no_hit_in_masked_left_column() {
    Rig r;
    if (!r.load()) { check(false, "rig load"); return; }
    setup_opaque_bg_rows(r.bus, 3);

    // Sprite 0 at x=2 with sprites enabled but left-column sprites masked
    // (PPUMASK bit 2 clear). It should not trigger hit.
    set_sprite(r.bus, 0, 10, 1, 0x00, 0); // covers x=0..7, fully inside masked left column

    r.bus.write(0x2000, 0x00);
    r.bus.write(0x2005, 0x00);
    r.bus.write(0x2005, 0x00);
    r.bus.write(0x2001, 0x18);  // bg + sprites, no left columns

    r.run_until_before_prerender();
    const std::uint8_t status = r.bus.read(0x2002);
    check((status & 0x40) == 0,
          "no sprite-0 hit when sprite is in masked left column");
}

void test_sprite_overflow_on_ninth_sprite() {
    Rig r;
    if (!r.load()) { check(false, "rig load"); return; }
    setup_blank_bg(r.bus);
    // 9 sprites covering scanline 20.
    for (int i = 0; i < 9; ++i) {
        set_sprite(r.bus, i, 15, 1, 0x00,
                   static_cast<std::uint8_t>(10 + i * 8));
    }
    r.bus.write(0x2000, 0x00);
    r.bus.write(0x2005, 0x00);
    r.bus.write(0x2005, 0x00);
    r.bus.write(0x2001, 0x1E);

    r.run_until_before_prerender();
    const std::uint8_t status = r.bus.read(0x2002);
    check((status & 0x20) != 0, "sprite overflow set on 9th in-range sprite");

    r.run_past_prerender();
    const std::uint8_t status_after = r.bus.read(0x2002);
    check((status_after & 0x20) == 0, "sprite overflow cleared by pre-render");
}

void test_sprite_flags_cleared_at_prerender() {
    Rig r;
    if (!r.load()) { check(false, "rig load"); return; }
    setup_opaque_bg_rows(r.bus, 3);
    set_sprite(r.bus, 0, 10, 1, 0x00, 20);

    r.bus.write(0x2000, 0x00);
    r.bus.write(0x2005, 0x00);
    r.bus.write(0x2005, 0x00);
    r.bus.write(0x2001, 0x1E);

    // Read before pre-render: hit latched.
    r.run_until_before_prerender();
    const std::uint8_t s1 = r.bus.read(0x2002);
    check((s1 & 0x40) != 0, "sprite-0 hit set before pre-render");

    // Cross pre-render: cleared.
    r.run_past_prerender();
    const std::uint8_t s2 = r.bus.read(0x2002);
    check((s2 & 0x40) == 0, "sprite-0 hit cleared after pre-render");

    // A subsequent full frame with sprites disabled must not re-set hit.
    r.bus.write(0x2001, 0x0A);
    r.run_until_before_prerender();
    const std::uint8_t s3 = r.bus.read(0x2002);
    check((s3 & 0x40) == 0, "sprite-0 hit stays clear with sprites disabled");
}

}  // namespace

int main() {
    test_sprite_renders_over_background();
    test_sprite_pattern_table_is_independent_of_background();
    test_sprite_priority_behind_background();
    test_sprite_zero_hit_requires_both_opaque();
    test_sprite_zero_no_hit_on_transparent_bg();
    test_sprite_zero_no_hit_at_x255();
    test_sprite_zero_no_hit_in_masked_left_column();
    test_sprite_overflow_on_ninth_sprite();
    test_sprite_flags_cleared_at_prerender();

    if (failures != 0) {
        std::cerr << "sprite_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "sprite_test: PASS\n";
    return 0;
}