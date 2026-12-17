#include "bluenes/cartridge.hpp"
#include "bluenes/ppu.hpp"
#include "bluenes/save_state_io.hpp"

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

int failures = 0;
void check(bool cond, const std::string& msg) {
    if (!cond) { std::cerr << "FAIL: " << msg << "\n"; ++failures; }
}

constexpr std::uint64_t kDotsPerLine = 341;

void advance_from_reset(std::uint64_t n, bluenes::Ppu& ppu) {
    for (std::uint64_t i = 0; i < n; ++i) ppu.tick();
}

// Write one OAM byte via $2003/$2004 while PPUMASK is still 0 (blank) so
// the write is a normal write, not an active-render high-increment.
void seed_oam_byte(bluenes::Ppu& ppu, int addr, std::uint8_t v) {
    ppu.write_register(0x2003, static_cast<std::uint8_t>(addr & 0xFF));
    ppu.write_register(0x2004, v);
}

void test_clear_window_and_dot_65_primary() {
    bluenes::Cartridge cart;
    bluenes::Ppu ppu(cart);
    ppu.reset();
    // Seed OAM[0] = Y = 0x40 (so sprite 0 sits at line 0x41..0x48; line 1
    // is out of range — used only to keep primary values distinct). Seed
    // OAM[4] = Y = 0x00 (next-line target line 1: spr_y = 1, line 1 >= 1
    // and 1 < 1+8 -> in range for sprite 1).
    seed_oam_byte(ppu, 0, 0x40);
    seed_oam_byte(ppu, 4, 0x00);
    seed_oam_byte(ppu, 5, 0xA1);  // tile
    seed_oam_byte(ppu, 6, 0x03);  // attr
    seed_oam_byte(ppu, 7, 0x77);  // X
    ppu.write_register(0x2001, 0x1E);  // rendering on
    // Advance to visible line 0 dot 1, tick through to dot 64.
    advance_from_reset(1, ppu);  // dot_before 0 processed -> dot_ = 1
    check(ppu.read_register(0x2004) == 0xFF, "dot 1 $2004 = FF (clear window)");
    for (int i = 2; i <= 64; ++i) {
        ppu.tick();
        check(ppu.read_register(0x2004) == 0xFF,
              "dot " + std::to_string(i) + " $2004 = FF (clear window)");
    }
    // dot 65: tick to 65 first.
    ppu.tick();  // dot_before 64 processed -> dot_ = 65
    // dot 65 uses primary OAM path (per the current $2004 branch: di=65 is
    // not in clear_window, is not >= 66, falls to primary).
    ppu.write_register(0x2003, 0x04);
    const std::uint8_t at65 = ppu.read_register(0x2004);
    check(at65 == 0x00, "dot 65 $2004 = primary OAM[0x04] = 0x00");
}

void test_evaluation_pairs_for_selected_sprite() {
    // Seed sprite at n=1 with Y=0x00 (in range for line 1) and non-zero
    // tile/attr/X. After line 0 evaluation runs, sprite 1 should land in
    // secondary slot 0. Check the eval bus on the odd/even pairs of n=1.
    bluenes::Cartridge cart;
    bluenes::Ppu ppu(cart);
    ppu.reset();
    // Fill every sprite's Y byte out of range first; Oam::reset leaves all
    // bytes 0, which would place every sprite in range. Sprite overrides
    // below are applied after this fill.
    for (int i = 0; i < 64; ++i) {
        seed_oam_byte(ppu, i * 4, 0x40);  // Y = 0x40 out of range for line 1
    }
    // Sprite 0: Y=0x40 (out of range for line 1).
    seed_oam_byte(ppu, 0, 0x40);
    seed_oam_byte(ppu, 1, 0x11);
    seed_oam_byte(ppu, 2, 0x01);
    seed_oam_byte(ppu, 3, 0x22);
    // Sprite 1: Y=0x00 (in range for line 1), tile=0xA1, attr=0x03, X=0x77.
    seed_oam_byte(ppu, 4, 0x00);
    seed_oam_byte(ppu, 5, 0xA1);
    seed_oam_byte(ppu, 6, 0x03);
    seed_oam_byte(ppu, 7, 0x77);
    ppu.write_register(0x2001, 0x1E);
    // Advance to line 0 dot 66 so that dot_before=65 was already processed
    // (n_ = 0, m_ = 0, pair for sprite 0 Y). Tick to dot 66 (n=0 odd->even
    // pair for sprite 0 completes at dot 66).
    advance_from_reset(66, ppu);
    // Now dot_ = 66; the previous tick processed dot_before = 65 which is
    // the odd dot for sprite 0 Y = 0x40. So evaluation is at n=0 even dot.
    // Advance one more tick to complete the pair, then observe.
    ppu.tick();  // dot_before 66 processed -> dot_ = 67
    // dot 67 samples the latch after dot 66 even dot. bus = 0x40 (Y of s0).
    check(ppu.read_register(0x2004) == 0x40,
          "dot 67 $2004 = eval latch Y of sprite 0 (0x40)");

    // Advance to dot 69: dot 67 is odd dot for sprite 1 Y (n=1, m=0),
    // dot 68 is its even dot. Tick to 69 to see the latch = Y of sprite 1.
    advance_from_reset(69 - 67, ppu);  // dot_ = 69
    check(ppu.read_register(0x2004) == 0x00,
          "dot 69 $2004 = eval latch Y of sprite 1 (0x00)");

    // Continue: dot 70 is odd, dot 71 even for tile of sprite 1 (0xA1).
    ppu.tick();  // dot_ = 70
    ppu.tick();  // dot_ = 71, latch after dot 70 odd (tile 0xA1)
    check(ppu.read_register(0x2004) == 0xA1,
          "dot 71 $2004 = eval latch tile of sprite 1 (0xA1)");

    // dot 72 odd, 73 even for attr of sprite 1 (0x03). Wait — attr byte at
    // index 6 stored as 0x03. But Oam::byte_at reads raw storage; the
    // attribute mask (0xE3) only applies on CPU $2004 reads via the primary
    // path, not on the eval bus. So the bus shows the raw stored 0x03.
    ppu.tick();  // dot_ = 72
    ppu.tick();  // dot_ = 73
    check(ppu.read_register(0x2004) == 0x03,
          "dot 73 $2004 = eval latch attr of sprite 1 (0x03 raw)");

    // dot 74 odd, 75 even for X of sprite 1 (0x77).
    ppu.tick();  // dot_ = 74
    ppu.tick();  // dot_ = 75
    check(ppu.read_register(0x2004) == 0x77,
          "dot 75 $2004 = eval latch X of sprite 1 (0x77)");

    // After X is stored, sprite 1 is complete in slot 0. Advance to fetch.
    // Fetch window is dots 258..321 for the CPU read sampling (with the
    // tracker advancing the latch for dot_before and the sample happening
    // at dot_ after the tick). The first fetch slot uses dots 257..264; a
    // CPU read at dot 258 samples the latch after dot 257 odd fetch = Y.
    // The tracker's per-dot fetch pattern follows the same 8-cycle layout.
    advance_from_reset((258) - 75, ppu);  // dot_ = 258
    // Slot 0 is filled (sprite 1). Fetch byte at dot_before 257 = byte 0 =
    // Y = 0x00. Sample at dot 258.
    check(ppu.read_register(0x2004) == 0x00,
          "dot 258 $2004 = fetch slot 0 Y (0x00)");
    // dot 259 samples after dot_before 258 = byte 1 = tile 0xA1.
    ppu.tick();
    check(ppu.read_register(0x2004) == 0xA1,
          "dot 259 $2004 = fetch slot 0 tile (0xA1)");
    // dot 260 -> attr 0x03.
    ppu.tick();
    check(ppu.read_register(0x2004) == 0x03,
          "dot 260 $2004 = fetch slot 0 attr (0x03)");
    // dot 261..265 -> X repeated 5 times (bytes 3..7 of slot 0).
    for (int k = 261; k <= 265; ++k) {
        ppu.tick();
        check(ppu.read_register(0x2004) == 0x77,
              "dot " + std::to_string(k) + " $2004 = fetch slot 0 X (0x77)");
    }
    // dot 266: slot 1 is empty (only sprite 1 was selected); $FF for the
    // entire 8-dot window of slot 1.
    ppu.tick();  // dot_ = 266
    check(ppu.read_register(0x2004) == 0xFF,
          "dot 266 $2004 = fetch slot 1 empty ($FF)");
}

void test_empty_secondary_slot_fetch() {
    // No sprites in range for line 1: all fetch slots return $FF.
    bluenes::Cartridge cart;
    bluenes::Ppu ppu(cart);
    ppu.reset();
    for (int i = 0; i < 64; ++i) {
        seed_oam_byte(ppu, i * 4, 0x40);  // Y = 0x40 out of range for line 1
    }
    ppu.write_register(0x2001, 0x1E);
    advance_from_reset(258, ppu);  // dot_ = 258, past eval
    check(ppu.read_register(0x2004) == 0xFF,
          "empty secondary: dot 258 $2004 = $FF");
    ppu.tick();
    check(ppu.read_register(0x2004) == 0xFF,
          "empty secondary: dot 259 $2004 = $FF");
}

void test_next_line_resets_secondary() {
    // Line 0 eval targets line 1: sprite 0 Y=0 (range 1..8) is selected,
    // sprite 1 Y=8 (range 9..16) is not. Line 7 eval targets line 8:
    // sprite 0 is still in range (8 <= 8 < 8+8), sprite 1 not. Line 8 eval
    // targets line 9: sprite 0 out of range (9 > 8), sprite 1 in range
    // (9 <= 9 < 9+8) — slot 0 must be rebuilt with sprite 1's bytes, proving
    // secondary was reset and re-evaluated (no stale sprite 0 bytes).
    bluenes::Cartridge cart;
    bluenes::Ppu ppu(cart);
    ppu.reset();
    // Pre-fill all Y out of range, then override sprite 0 and 1.
    for (int i = 0; i < 64; ++i) {
        seed_oam_byte(ppu, i * 4, 0x40);
    }
    seed_oam_byte(ppu, 0, 0x00);  // sprite 0 Y=0 -> rows 1..8
    seed_oam_byte(ppu, 1, 0xA1);  // tile
    seed_oam_byte(ppu, 2, 0x01);  // attr
    seed_oam_byte(ppu, 3, 0x11);  // X
    seed_oam_byte(ppu, 4, 0x08);  // sprite 1 Y=8 -> rows 9..16
    seed_oam_byte(ppu, 5, 0xB2);
    seed_oam_byte(ppu, 6, 0x02);
    seed_oam_byte(ppu, 7, 0x22);
    ppu.write_register(0x2001, 0x1E);
    // Advance to line 7 dot 259: line 7's eval targets line 8. Fetch slot 0
    // begins at dot 257, so at dot 259 the latch holds tile of sprite 0
    // (byte 1 of slot 0) = 0xA1.
    advance_from_reset(static_cast<std::uint64_t>(7) * kDotsPerLine + 259, ppu);
    check(ppu.read_register(0x2004) == 0xA1,
          "line 7 dot 259: fetch slot 0 tile = sprite 0 (0xA1)");
    // Advance to line 8 dot 259: line 8's eval targets line 9. Sprite 0 is
    // out of range; sprite 1 is in range. Slot 0's tile must be 0xB2.
    advance_from_reset(kDotsPerLine, ppu);  // +341 dots from dot 259
    // After the advance, dot_ = 8*341 + 259 -> line 8, dot 259.
    check(ppu.read_register(0x2004) == 0xB2,
          "line 8 dot 259: fetch slot 0 tile = sprite 1 (0xB2), no stale");
}

void test_forced_blank_fallback() {
    // Forced blank: $2004 falls through to primary OAM at OAMADDR.
    bluenes::Cartridge cart;
    bluenes::Ppu ppu(cart);
    ppu.reset();
    seed_oam_byte(ppu, 0x10, 0xAA);
    ppu.write_register(0x2001, 0x00);  // forced blank
    advance_from_reset(100, ppu);
    ppu.write_register(0x2003, 0x10);
    check(ppu.read_register(0x2004) == 0xAA,
          "forced blank: $2004 = primary OAM[0x10] = 0xAA");
}

void test_enabled_bg_vs_sprites() {
    // Only bg enabled: rendering still on for the bus per the current runtime
    // check (mask & (kMaskShowBg | kMaskShowSprites)). Verify the bus is
    // active at dot 66+ with bg-only mask.
    for (std::uint8_t m : { static_cast<std::uint8_t>(0x08),
                            static_cast<std::uint8_t>(0x10) }) {
        bluenes::Cartridge cart;
        bluenes::Ppu ppu(cart);
        ppu.reset();
        seed_oam_byte(ppu, 0, 0x00);  // sprite 0 Y=0 in range for line 1
        seed_oam_byte(ppu, 1, 0x5A);
        seed_oam_byte(ppu, 2, 0x01);
        seed_oam_byte(ppu, 3, 0x33);
        ppu.write_register(0x2001, m);
        advance_from_reset(67, ppu);  // dot 66 processed
        // Dot 67 samples latch after dot 66 even dot (Y of sprite 0 = 0x00).
        check(ppu.read_register(0x2004) == 0x00,
              std::string("mask=") + std::to_string(m) +
              " dot 67 $2004 = eval latch Y (0x00)");
    }
}

void test_oam2_mid_pair_and_malformed() {
    // Save at a bus-latched odd dot in evaluation, reload into a fresh Ppu,
    // and confirm the subsequent fetch matches an unbroken run. Also mutate
    // the OAM2 tail (bad marker, reserved flags, exhausted/full mismatch,
    // trailing bytes) and confirm rejection with rollback.
    bluenes::Cartridge cart;

    auto build_src = [&cart]() {
        bluenes::Ppu p(cart);
        p.reset();
        for (int i = 0; i < 64; ++i) {
            seed_oam_byte(p, i * 4, 0x40);
        }
        seed_oam_byte(p, 0, 0x00);  // sprite 0 Y=0 in range for line 1
        seed_oam_byte(p, 1, 0xA1);  // tile
        seed_oam_byte(p, 2, 0x01);  // attr
        seed_oam_byte(p, 3, 0x77);  // X
        p.write_register(0x2001, 0x1E);
        return p;
    };

    // Reference: run an unbroken Ppu to line 0 dot 259 and read the fetch
    // latch for slot 0 tile = 0xA1.
    bluenes::Ppu ref = build_src();
    advance_from_reset(259, ref);
    const std::uint8_t ref_fetch_tile = ref.read_register(0x2004);
    check(ref_fetch_tile == 0xA1,
          "reference: line 0 dot 259 latch = tile 0xA1");

    // Source: run to dot 68 (mid-pair: dot 67 odd consumed byte 1 of slot 0,
    // so at dot 68 the eval latch holds the tile byte 0xA1 after the odd
    // tick). Save at dot 68.
    bluenes::Ppu src = build_src();
    advance_from_reset(68, src);
    // Confirm the mid-pair latch at dot 68 is the tile byte.
    check(src.read_register(0x2004) == 0xA1,
          "src: line 0 dot 68 latch = tile 0xA1 (mid-pair)");

    bluenes::ByteWriter w;
    check(src.serialize(w), "serialize mid-pair source");
    const std::vector<std::uint8_t> bytes = w.data();

    // Reload into a fresh Ppu and continue to dot 259; the subsequent fetch
    // must match the reference.
    bluenes::Ppu dst = build_src();
    bluenes::ByteReader r(bytes.data(), bytes.size());
    std::string err;
    check(dst.deserialize(r, &err), "deserialize mid-pair source");
    // Advance from dot 68 to dot 259 (the tick advances the tracker for
    // dot_before each step, so continuing from the saved dot matches).
    advance_from_reset(259 - 68, dst);
    const std::uint8_t dst_fetch_tile = dst.read_register(0x2004);
    check(dst_fetch_tile == ref_fetch_tile,
          "reloaded Ppu: line 0 dot 259 fetch latch matches reference");

    // Build a baseline snapshot to detect rollback after malformed tails.
    bluenes::Ppu before = build_src();
    advance_from_reset(68, before);
    bluenes::ByteWriter wb;
    check(before.serialize(wb), "serialize baseline for rollback check");
    const std::vector<std::uint8_t> baseline = wb.data();

    // The combined tail is the final 80 bytes: IOD2 (37) + OAM2 (43).
    // OAM2 starts at size() - 43.
    const std::size_t oam2_off = baseline.size() - 43;

    auto expect_reject_rollback = [&](const std::vector<std::uint8_t>& bad,
                                      const char* what) {
        bluenes::Ppu t = build_src();
        advance_from_reset(68, t);
        // Snapshot t's state before the load attempt.
        bluenes::ByteWriter w1;
        check(t.serialize(w1), "serialize pre-attempt state");
        const std::vector<std::uint8_t> pre = w1.data();
        bluenes::ByteReader rr(bad.data(), bad.size());
        std::string e;
        check(!t.deserialize(rr, &e), what);
        bluenes::ByteWriter w2;
        check(t.serialize(w2), "serialize post-attempt state");
        check(w2.data() == pre, std::string("rollback preserved state: ") + what);
    };

    // Bad OAM2 marker.
    {
        std::vector<std::uint8_t> bad = baseline;
        bad[oam2_off] = 'X';
        expect_reject_rollback(bad, "OAM2 bad marker rejected");
    }
    // Reserved flag bits set (bits 6-7 of flags byte, which is last byte of OAM2).
    {
        std::vector<std::uint8_t> bad = baseline;
        bad[bad.size() - 1] |= 0x40;
        expect_reject_rollback(bad, "OAM2 reserved flags rejected");
    }
    // Trailing extra byte.
    {
        std::vector<std::uint8_t> bad = baseline;
        bad.push_back(0x00);
        expect_reject_rollback(bad, "OAM2 trailing byte rejected");
    }
    // n == 64 but exhausted flag clear (invalid: exhausted iff n==64).
    // OAM2 layout: marker[4], secondary[32], valid[1], n[1], m[1], sec[1],
    // latch[1], bus[1], flags[1]. n is at offset oam2_off + 4 + 32 + 1 = +37.
    // flags is at oam2_off + 42.
    {
        std::vector<std::uint8_t> bad = baseline;
        bad[oam2_off + 37] = 64;                 // n = 64
        bad[oam2_off + 42] &= static_cast<std::uint8_t>(~0x10u);  // clear exhausted
        expect_reject_rollback(bad, "OAM2 n=64 without exhausted rejected");
    }
    // sec == 8 but full clear (invalid: full iff sec==8).
    // sec is at oam2_off + 4 + 32 + 1 + 1 + 1 = +39.
    {
        std::vector<std::uint8_t> bad = baseline;
        bad[oam2_off + 39] = 8;                  // sec = 8
        bad[oam2_off + 42] &= static_cast<std::uint8_t>(~0x08u);  // clear full
        expect_reject_rollback(bad, "OAM2 sec=8 without full rejected");
    }
}

}  // namespace

int main() {
    test_clear_window_and_dot_65_primary();
    test_evaluation_pairs_for_selected_sprite();
    test_empty_secondary_slot_fetch();
    test_next_line_resets_secondary();
    test_forced_blank_fallback();
    test_enabled_bg_vs_sprites();
    test_oam2_mid_pair_and_malformed();
    if (failures != 0) {
        std::cerr << "oam_evaluation_bus_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "oam_evaluation_bus_test: PASS\n";
    return 0;
}