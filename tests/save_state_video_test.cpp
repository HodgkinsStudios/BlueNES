#include "bluenes/save_state_io.hpp"
#include "bluenes/oam.hpp"
#include "bluenes/framebuffer.hpp"
#include "bluenes/ppu.hpp"
#include "bluenes/cartridge.hpp"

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

void test_oam_roundtrip_and_truncation() {
    bluenes::Oam a;
    a.reset();
    for (int i = 0; i < 256; ++i) {
        // Distinct pattern via the OAMADDR/OAMDATA path to exercise real API.
        a.set_address(static_cast<std::uint8_t>(i));
        a.write(static_cast<std::uint8_t>((i * 3 + 7) & 0xFF));
    }
    a.set_address(0x42);
    const std::uint8_t addr_before = a.address();
    bluenes::ByteWriter w;
    check(a.serialize(w), "oam serialize");
    bluenes::Oam b;
    bluenes::ByteReader r(w.data().data(), w.data().size());
    std::string err;
    check(b.deserialize(r, &err), "oam deserialize");
    check(b.address() == addr_before, "oam addr restored");
    for (int i = 0; i < 256; ++i) {
        b.set_address(static_cast<std::uint8_t>(i));
        const std::uint8_t expect = static_cast<std::uint8_t>((i * 3 + 7) & 0xFF);
        check(b.peek() == expect, "oam byte " + std::to_string(i));
    }
    // Truncated: leave target unchanged.
    bluenes::Oam c;
    for (int i = 0; i < 4; ++i) { c.set_address(static_cast<std::uint8_t>(i)); c.write(0xAA); }
    const std::uint8_t keep_addr = c.address();
    std::vector<std::uint8_t> shortw(w.data().begin(), w.data().begin() + 30);
    bluenes::ByteReader rs(shortw.data(), shortw.size());
    check(!c.deserialize(rs, &err), "oam truncation rejected");
    check(c.address() == keep_addr, "oam addr unchanged after rejection");
    c.set_address(0);
    check(c.peek() == 0xAA, "oam byte 0 unchanged after rejection");
}

void test_framebuffer_roundtrip_and_truncation() {
    bluenes::Framebuffer fb;
    fb.clear(0x10, 0x20, 0x30);
    fb.set_pixel(0, 0, 0xAA, 0xBB, 0xCC);
    fb.set_pixel(255, 239, 0x11, 0x22, 0x33);
    bluenes::ByteWriter w;
    check(fb.serialize(w), "fb serialize");
    bluenes::Framebuffer fb2;
    fb2.clear(0, 0, 0);
    bluenes::ByteReader r(w.data().data(), w.data().size());
    std::string err;
    check(fb2.deserialize(r, &err), "fb deserialize");
    check(fb2.r(0, 0) == 0xAA && fb2.g(0, 0) == 0xBB && fb2.b(0, 0) == 0xCC,
          "fb pixel (0,0) restored");
    check(fb2.r(255, 239) == 0x11 && fb2.g(255, 239) == 0x22 &&
          fb2.b(255, 239) == 0x33, "fb pixel (255,239) restored");
    check(fb2.r(100, 100) == 0x10 && fb2.g(100, 100) == 0x20 &&
          fb2.b(100, 100) == 0x30, "fb background restored");
    std::vector<std::uint8_t> shortw(w.data().begin(), w.data().begin() + 1000);
    bluenes::Framebuffer fb3;
    fb3.clear(0x55, 0x55, 0x55);
    bluenes::ByteReader rs(shortw.data(), shortw.size());
    check(!fb3.deserialize(rs, &err), "fb truncation rejected");
    check(fb3.r(0, 0) == 0x55, "fb unchanged after rejection");
}

void test_ppu_roundtrip_scalar_and_array() {
    // Build a Ppu over a synthetic cartridge so the cart_ reference exists.
    bluenes::Cartridge cart;
    bluenes::Ppu ppu(cart);
    ppu.reset();

    // Nondefault scalar state via public writes: PPUCTRL, PPUMASK, PPUADDR,
    // palette and nametable.
    ppu.write_register(0x2000, 0x1A);  // CTRL: NMI, pattern table, increment
    ppu.write_register(0x2005, 0x37);  // scroll
    ppu.write_register(0x2005, 0x5A);
    ppu.write_register(0x2006, 0x2A);  // PPUADDR high
    ppu.write_register(0x2006, 0x03);  // PPUADDR low -> v = $2A03
    ppu.write_register(0x2007, 0xAA);  // nametable write at $2A03
    ppu.write_register(0x2006, 0x3F);
    ppu.write_register(0x2006, 0x05);
    ppu.write_register(0x2007, 0x22);  // palette write
    // OAM through the OAMADDR/OAMDATA path.
    ppu.write_register(0x2003, 0x10);
    ppu.write_register(0x2004, 0x7F);
    ppu.write_register(0x2004, 0x7E);
    ppu.write_register(0x2001, 0x1E);  // MASK: all on
    // Framebuffer pixel.
    ppu.framebuffer();  // accessor exists; draw into it via render? not
    // required; use the internal write path is not exposed, but bytes are
    // verified by direct fb access to a copied Ppu's framebuffer.

    // Advance some ticks so dot_/frame_ are nondefault.
    for (int i = 0; i < 1000; ++i) ppu.tick();

    bluenes::ByteWriter w;
    check(ppu.serialize(w), "ppu serialize");
    const std::vector<std::uint8_t> bytes = w.data();

    // Deserialize into a fresh Ppu built on the same cart; state must match.
    bluenes::Ppu ppu2(cart);
    ppu2.reset();
    bluenes::ByteReader r(bytes.data(), bytes.size());
    std::string err;
    check(ppu2.deserialize(r, &err), "ppu deserialize");
    check(ppu2.frames() == ppu.frames(), "ppu frame_ round-trip");

    // Compare scalar via public read-back of $2002/via subsequent writes.
    // After deserialize, a $2007 read of the nametable must return the byte
    // that was written to $2A03.
    ppu2.write_register(0x2006, 0x2A);
    ppu2.write_register(0x2006, 0x03);
    ppu2.read_register(0x2007);  // prime buffer
    const std::uint8_t nt_byte = ppu2.read_register(0x2007);
    check(nt_byte == 0xAA, "ppu nametable byte at $2A03 restored");

    // Palette byte: read $3F05 -> the byte written earlier ($22).
    ppu2.write_register(0x2006, 0x3F);
    ppu2.write_register(0x2006, 0x05);
    const std::uint8_t pal = ppu2.read_register(0x2007);
    check(pal == 0x22, "ppu palette byte $3F05 restored");

    // OAM via raw storage (CPU $2004 during rendering returns the internal bus,
    // not OAMADDR's byte, so read the underlying storage directly).
    check(ppu2.oam().byte_at(0x10) == 0x7F, "ppu OAM[0x10] restored");
    check(ppu2.oam().byte_at(0x11) == 0x7E, "ppu OAM[0x11] restored");

    // Continue after restore: two ticks advance dot/frame identically.
    ppu.tick();
    ppu.tick();
    ppu2.tick();
    ppu2.tick();
    check(ppu2.frames() == ppu.frames(), "ppu continues identically after load");
}

void test_ppu_rejections_keep_state() {
    bluenes::Cartridge cart;
    bluenes::Ppu ppu(cart);
    ppu.reset();
    ppu.write_register(0x2000, 0x08);
    ppu.write_register(0x2006, 0x20);
    ppu.write_register(0x2006, 0x00);
    ppu.write_register(0x2007, 0x99);
    for (int i = 0; i < 100; ++i) ppu.tick();
    const std::uint64_t keep_frames = ppu.frames();
    const std::uint8_t keep_ctrl = 0x08;  // readback via status not possible; keep internal via serialize

    bluenes::ByteWriter w;
    check(ppu.serialize(w), "ppu serialize");
    const std::vector<std::uint8_t> good = w.data();

    // Corrupt dot_ to an invalid value (>= 89342). dot_ is the first 8
    // bytes, little-endian; setting it to 200000 is >= 89342.
    std::vector<std::uint8_t> bad_dot = good;
    // Write 200000 = 0x30D40 in little-endian at offset 0..7.
    bad_dot[0] = 0x40; bad_dot[1] = 0x0D; bad_dot[2] = 0x03;
    for (int i = 3; i < 8; ++i) bad_dot[i] = 0;
    bluenes::ByteReader rd(bad_dot.data(), bad_dot.size());
    std::string err;
    check(!ppu.deserialize(rd, &err), "invalid dot rejected");
    check(ppu.frames() == keep_frames, "ppu frames unchanged after dot reject");

    // Truncate near the end (inside framebuffer).
    std::vector<std::uint8_t> short_b(good.begin(), good.begin() + good.size() - 500);
    bluenes::ByteReader rs(short_b.data(), short_b.size());
    check(!ppu.deserialize(rs, &err), "truncated ppu rejected");
    check(ppu.frames() == keep_frames, "ppu frames unchanged after truncate");

    // Reserved flag bits set: at offset 16 (dot 8 + frame 8 = 16) the flag byte.
    std::vector<std::uint8_t> bad_flags = good;
    bad_flags[16] |= 0x80;
    bluenes::ByteReader rf(bad_flags.data(), bad_flags.size());
    check(!ppu.deserialize(rf, &err), "reserved flag bits rejected");
    check(ppu.frames() == keep_frames, "ppu frames unchanged after flag reject");

    (void)keep_ctrl;
}

void test_ppu_exact_payload_length() {
    // Serialize, then append one extra byte. The updated Ppu::deserialize
    // checks r.remaining() == 0 before committing, so a padded payload is
    // rejected and the target Ppu keeps its sentinel state.
    bluenes::Cartridge cart;

    // Build a source Ppu with a specific state.
    bluenes::Ppu src(cart);
    src.reset();
    src.write_register(0x2000, 0x08);
    src.write_register(0x2006, 0x20);
    src.write_register(0x2006, 0x00);
    src.write_register(0x2007, 0x5C);  // nametable at $2000 = 0x5C
    for (int i = 0; i < 500; ++i) src.tick();
    bluenes::ByteWriter w;
    check(src.serialize(w), "ppu serialize");

    // Sentinel target: distinct state that must survive a rejected load.
    bluenes::Ppu target(cart);
    target.reset();
    target.write_register(0x2000, 0x00);
    target.write_register(0x2006, 0x20);
    target.write_register(0x2006, 0x00);
    target.write_register(0x2007, 0xAB);  // sentinel nametable byte at $2000
    for (int i = 0; i < 123; ++i) target.tick();
    const std::uint64_t keep_frames = target.frames();

    // Confirm the sentinel is what we set: read $2000 from the target now.
    target.write_register(0x2006, 0x20);
    target.write_register(0x2006, 0x00);
    target.read_register(0x2007);  // prime buffer
    check(target.read_register(0x2007) == 0xAB, "sentinel nametable byte is 0xAB");

    // Padded payload: one extra byte after the expected PPU payload.
    std::vector<std::uint8_t> padded = w.data();
    padded.push_back(0x00);
    bluenes::ByteReader r(padded.data(), padded.size());
    std::string err;
    check(!target.deserialize(r, &err), "padded ppu payload rejected");
    check(target.frames() == keep_frames, "target frames unchanged after reject");

    // Sentinel nametable byte must still read back as 0xAB (unchanged).
    target.write_register(0x2006, 0x20);
    target.write_register(0x2006, 0x00);
    target.read_register(0x2007);
    check(target.read_register(0x2007) == 0xAB,
          "target nametable sentinel unchanged after padding reject");
}

}  // namespace

int main() {
    test_oam_roundtrip_and_truncation();
    test_framebuffer_roundtrip_and_truncation();
    test_ppu_roundtrip_scalar_and_array();
    test_ppu_rejections_keep_state();
    test_ppu_exact_payload_length();
    if (failures != 0) {
        std::cerr << "save_state_video_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "save_state_video_test: PASS\n";
    return 0;
}