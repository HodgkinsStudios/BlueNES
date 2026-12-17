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

// Build a synthetic NROM image whose CHR has two solid tiles:
//   tile 0: all pixels color 0 (transparent)
//   tile 1: all pixels color 1
//   tile 2: all pixels color 2
//   tile 3: all pixels color 3
// Each 8x8 tile occupies 16 bytes in CHR: 8 lo bytes then 8 hi bytes.
std::vector<std::uint8_t> make_nrom_with_tiles() {
    std::vector<std::uint8_t> bytes;
    bytes.reserve(16 + 32 * 1024 + 8 * 1024);
    bytes.push_back('N'); bytes.push_back('E');
    bytes.push_back('S'); bytes.push_back(0x1A);
    bytes.push_back(2); bytes.push_back(1);
    bytes.push_back(0); bytes.push_back(0);  // horizontal mirroring
    for (int i = 0; i < 8; ++i) bytes.push_back(0);

    for (int i = 0; i < 32 * 1024; ++i) bytes.push_back(0xEA);

    std::vector<std::uint8_t> chr(8 * 1024, 0);
    auto set_tile = [&chr](int tile, std::uint8_t lo, std::uint8_t hi) {
        for (int row = 0; row < 8; ++row) {
            chr[tile * 16 + row] = lo;
            chr[tile * 16 + 8 + row] = hi;
        }
    };
    set_tile(0, 0x00, 0x00);  // color 0
    set_tile(1, 0xFF, 0x00);  // color 1
    set_tile(2, 0x00, 0xFF);  // color 2
    set_tile(3, 0xFF, 0xFF);  // color 3

    bytes.insert(bytes.end(), chr.begin(), chr.end());
    return bytes;
}

// Build a synthetic NROM image with no CHR tiles (all zeros); used when
// the test wants a clean palette-only check.
std::vector<std::uint8_t> make_nrom_zero_chr() {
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

void test_framebuffer_basic() {
    bluenes::Framebuffer fb;
    fb.clear(0x10, 0x20, 0x30);
    check(fb.r(0, 0) == 0x10, "clear r");
    check(fb.g(0, 0) == 0x20, "clear g");
    check(fb.b(0, 0) == 0x30, "clear b");
    fb.set_pixel(10, 20, 1, 2, 3);
    check(fb.r(10, 20) == 1, "set r");
    check(fb.g(10, 20) == 2, "set g");
    check(fb.b(10, 20) == 3, "set b");
    // Out-of-bounds writes are ignored.
    fb.set_pixel(-1, 0, 9, 9, 9);
    fb.set_pixel(256, 0, 9, 9, 9);
    check(fb.r(0, 0) == 0x10, "OOB write ignored");
}

// Write a single nametable tile and its attribute byte through the real
// $2006/$2007 register path.
void write_vram(bluenes::Bus& bus, std::uint16_t addr, std::uint8_t value) {
    bus.write(0x2006, static_cast<std::uint8_t>((addr >> 8) & 0x3F));
    bus.write(0x2006, static_cast<std::uint8_t>(addr & 0xFF));
    bus.write(0x2007, value);
}

void test_background_color_via_palette() {
    // Set universal background color ($3F00) to a known palette index and
    // confirm the rendered background pixels use the corresponding RGB.
    bluenes::Cartridge cart;
    std::string err;
    check(cart.load_rom(make_nrom_zero_chr(), &err), "NROM loads");

    bluenes::Controller pad;
    bluenes::Ppu ppu(cart);
    bluenes::Dma dma;
    bluenes::Bus bus(cart, pad, ppu, &dma);
    ppu.reset();
    bus.reset();

    // Palette entry 0 = color index $0F (black in the simplified table).
    // Palette entry 1 = color index $16 (a reddish entry).
    write_vram(bus, 0x3F00, 0x0F);
    write_vram(bus, 0x3F01, 0x16);

    // Fill the first nametable with tile 0 (all transparent => universal bg).
    // Only the first row of tiles is needed for the first scanline.
    for (std::uint16_t addr = 0x2000; addr < 0x2000 + 32 * 30; ++addr) {
        write_vram(bus, addr, 0x00);
    }
    // Attribute table: all zero => palette 0 for every block.
    for (std::uint16_t addr = 0x23C0; addr < 0x2400; ++addr) {
        write_vram(bus, addr, 0x00);
    }

    // Enable background rendering and clear scroll.
    bus.write(0x2000, 0x00);
    bus.write(0x2005, 0x00);
    bus.write(0x2005, 0x00);
    bus.write(0x2001, 0x0A);  // show background + show background in left 8

    // Render one frame.
    for (std::uint64_t i = 0; i < 89342; ++i) ppu.tick();

    std::uint8_t r = 0, g = 0, b = 0;
    bluenes::Ppu::palette_rgb(0x0F, r, g, b);
    check(ppu.framebuffer().r(0, 0) == r, "bg universal color at (0,0) r");
    check(ppu.framebuffer().g(0, 0) == g, "bg universal color at (0,0) g");
    check(ppu.framebuffer().b(0, 0) == b, "bg universal color at (0,0) b");
    check(ppu.framebuffer().r(128, 100) == r, "bg universal color at (128,100) r");
}

void test_background_tile_pattern_and_palette() {
    // Tile 1 is color 1 in every pixel. With palette 0 and $3F01 = $16, the
    // background must render that color across the tiled region.
    bluenes::Cartridge cart;
    std::string err;
    check(cart.load_rom(make_nrom_with_tiles(), &err), "NROM with tiles loads");

    bluenes::Controller pad;
    bluenes::Ppu ppu(cart);
    bluenes::Dma dma;
    bluenes::Bus bus(cart, pad, ppu, &dma);
    ppu.reset();
    bus.reset();

    write_vram(bus, 0x3F00, 0x0F);  // universal bg
    write_vram(bus, 0x3F01, 0x16);  // bg color 1
    write_vram(bus, 0x3F02, 0x2A);  // bg color 2
    write_vram(bus, 0x3F03, 0x12);  // bg color 3

    // First tile row: tile 1 (color 1), 32 tiles wide.
    for (std::uint16_t i = 0; i < 32; ++i) {
        write_vram(bus, static_cast<std::uint16_t>(0x2000 + i), 0x01);
    }
    // Remaining tile rows: tile 2 (color 2).
    for (std::uint16_t row = 1; row < 30; ++row) {
        for (std::uint16_t col = 0; col < 32; ++col) {
            write_vram(bus, static_cast<std::uint16_t>(0x2000 + row * 32 + col), 0x02);
        }
    }
    for (std::uint16_t addr = 0x23C0; addr < 0x2400; ++addr) {
        write_vram(bus, addr, 0x00);
    }

    bus.write(0x2000, 0x00);
    bus.write(0x2005, 0x00);
    bus.write(0x2005, 0x00);
    bus.write(0x2001, 0x0A);

    for (std::uint64_t i = 0; i < 89342; ++i) ppu.tick();

    std::uint8_t r1 = 0, g1 = 0, b1 = 0;
    bluenes::Ppu::palette_rgb(0x16, r1, g1, b1);
    check(ppu.framebuffer().r(0, 0) == r1, "tile 1 color 1 at (0,0) r");
    check(ppu.framebuffer().g(0, 0) == g1, "tile 1 color 1 at (0,0) g");
    check(ppu.framebuffer().b(0, 0) == b1, "tile 1 color 1 at (0,0) b");

    std::uint8_t r2 = 0, g2 = 0, b2 = 0;
    bluenes::Ppu::palette_rgb(0x2A, r2, g2, b2);
    check(ppu.framebuffer().r(0, 16) == r2, "tile 2 color 2 at (0,16) r");
    check(ppu.framebuffer().g(0, 16) == g2, "tile 2 color 2 at (0,16) g");
    check(ppu.framebuffer().b(0, 16) == b2, "tile 2 color 2 at (0,16) b");
}

void test_background_disabled_renders_nothing() {
    // With PPUMASK show-background clear, the framebuffer must remain the
    // initial black (no rendering is performed).
    bluenes::Cartridge cart;
    std::string err;
    check(cart.load_rom(make_nrom_with_tiles(), &err), "NROM with tiles loads");

    bluenes::Controller pad;
    bluenes::Ppu ppu(cart);
    bluenes::Dma dma;
    bluenes::Bus bus(cart, pad, ppu, &dma);
    ppu.reset();
    bus.reset();

    write_vram(bus, 0x3F00, 0x0F);
    write_vram(bus, 0x3F01, 0x16);
    for (std::uint16_t i = 0; i < 32; ++i) {
        write_vram(bus, static_cast<std::uint16_t>(0x2000 + i), 0x01);
    }

    bus.write(0x2000, 0x00);
    bus.write(0x2001, 0x00);  // rendering disabled

    for (std::uint64_t i = 0; i < 89342; ++i) ppu.tick();

    check(ppu.framebuffer().r(0, 0) == 0 &&
          ppu.framebuffer().g(0, 0) == 0 &&
          ppu.framebuffer().b(0, 0) == 0,
          "rendering disabled leaves framebuffer black");
}

void test_ppm_dump_writes_header_and_data() {
    bluenes::Framebuffer fb;
    fb.clear(0x11, 0x22, 0x33);
    const char* path = "bluenes_video_test_tmp.ppm";
    check(fb.write_ppm(path), "PPM write succeeds");

    FILE* f = std::fopen(path, "rb");
    check(f != nullptr, "PPM file opens");
    if (f) {
        char header[32] = {};
        const std::size_t n = std::fread(header, 1, 15, f);
        check(n == 15, "PPM header length");
        check(header[0] == 'P' && header[1] == '6', "P6 magic");
        std::fclose(f);
    }
    std::remove(path);
}

}  // namespace

int main() {
    test_framebuffer_basic();
    test_background_color_via_palette();
    test_background_tile_pattern_and_palette();
    test_background_disabled_renders_nothing();
    test_ppm_dump_writes_header_and_data();

    if (failures != 0) {
        std::cerr << "video_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "video_test: PASS\n";
    return 0;
}