#include "bluenes/cartridge.hpp"
#include "bluenes/ppu.hpp"
#include "bluenes/save_state_io.hpp"
#include "bluenes/save_state_file.hpp"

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

void advance_ppu(bluenes::Ppu& ppu, std::uint64_t dots) {
    for (std::uint64_t i = 0; i < dots; ++i) ppu.tick();
}

// Helper: serialize and return bytes; strip `n` bytes from the end.
std::vector<std::uint8_t> strip_tail(const std::vector<std::uint8_t>& in, std::size_t n) {
    if (n >= in.size()) return {};
    return std::vector<std::uint8_t>(in.begin(), in.begin() + (in.size() - n));
}

void test_six_bit_storage_and_grayscale() {
    bluenes::Cartridge cart;
    bluenes::Ppu ppu(cart);
    ppu.reset();
    ppu.write_register(0x2006, 0x3F);
    ppu.write_register(0x2006, 0x00);
    ppu.write_register(0x2007, 0xFF);
    ppu.write_register(0x2006, 0x3F);
    ppu.write_register(0x2006, 0x00);
    const std::uint8_t v = ppu.read_register(0x2007);
    check((v & 0x3F) == 0x3F, "palette write 0xFF stores as 6-bit 0x3F");
    check((v & 0xC0) == 0x00, "palette read top two bits are 0 when latch is 0");

    // Grayscale mask: PPUMASK bit 0 set returns low 6 bits & 0x30.
    ppu.write_register(0x2006, 0x3F);
    ppu.write_register(0x2006, 0x1C);
    ppu.write_register(0x2007, 0x1A);
    ppu.write_register(0x2001, 0x01);
    ppu.write_register(0x2006, 0x3F);
    ppu.write_register(0x2006, 0x1C);
    const std::uint8_t g = ppu.read_register(0x2007);
    check(g == 0x10, "grayscale read masks stored value with 0x30");
}

void test_write_only_read_does_not_refresh() {
    // Drive latch via write-only $2006 with a byte. Then read $2006 repeatedly;
    // reading must not refresh the hold. After hold dots elapse, the bit is gone.
    bluenes::Cartridge cart;
    bluenes::Ppu ppu(cart);
    ppu.reset();
    ppu.write_register(0x2006, 0xFF);  // drive all 8 bits to 1
    // Immediately readable.
    check(ppu.read_register(0x2006) == 0xFF, "latch full after write");
    // Advance one dot short of hold: still fresh.
    advance_ppu(ppu, bluenes::Ppu::kIoLatchHoldDots - 1);
    check(ppu.read_register(0x2006) == 0xFF, "latch fresh at hold-1");
    // One more dot: decayed to 0.
    advance_ppu(ppu, 1);
    check(ppu.read_register(0x2006) == 0x00, "latch decayed at hold");
}

void test_2002_low_bits_no_refresh() {
    // $2002 drives bits 7-5 only. Write $FF to $2006 to fill latch; wait until
    // bits 0-4 are nearly decayed; read $2002 (which should NOT refresh bits
    // 0-4); then advance past their hold and check they read 0.
    bluenes::Cartridge cart;
    bluenes::Ppu ppu(cart);
    ppu.reset();
    ppu.write_register(0x2006, 0xFF);
    advance_ppu(ppu, bluenes::Ppu::kIoLatchHoldDots - 1);
    // Read $2002 now; its low bits come from the still-fresh latch (0x1F),
    // and this read does not refresh those bits.
    const std::uint8_t st = ppu.read_register(0x2002);
    check((st & 0x1F) == 0x1F, "$2002 low bits from fresh latch");
    // Advance past hold; low bits must be 0 now.
    advance_ppu(ppu, 2);
    const std::uint8_t st2 = ppu.read_register(0x2002);
    check((st2 & 0x1F) == 0x00, "$2002 low bits decayed (read did not refresh)");
}

void test_palette_undriven_top_two_age() {
    bluenes::Cartridge cart;
    bluenes::Ppu ppu(cart);
    ppu.reset();
    // Store $15 at $3F00.
    ppu.write_register(0x2006, 0x3F);
    ppu.write_register(0x2006, 0x00);
    ppu.write_register(0x2007, 0x15);
    // Point v back at $3F00.
    ppu.write_register(0x2006, 0x3F);
    ppu.write_register(0x2006, 0x00);
    // Prime the latch's upper two bits by writing $C0 to $2002.
    ppu.write_register(0x2002, 0xC0);
    // Half hold for the upper two bits.
    const std::uint32_t half = bluenes::Ppu::kIoLatchHoldDots / 2;
    const std::uint32_t rest = bluenes::Ppu::kIoLatchHoldDots - half;
    advance_ppu(ppu, half);
    // Palette read: low 6 from palette RAM ($15), top 2 from the latch
    // (still fresh at 0xC0), giving $D5.
    const std::uint8_t pal = ppu.read_register(0x2007);
    check(pal == 0xD5, "palette read $D5: stored $15 | latch top two $C0");
    // The palette read drove only the low 6 bits and did not refresh the
    // upper two. Advance the remaining half hold of the upper two bits
    // (rest, not half, because hold is odd). The upper two decay; the low
    // 6 (driven by the palette read) stay fresh.
    advance_ppu(ppu, rest);
    const std::uint8_t latch_mid = ppu.read_register(0x2006);
    check(latch_mid == 0x15, "write-only read after upper-two decay: low 6 fresh, upper 2 decayed");
    // Advance a second half hold: the low 6 bits decay too.
    advance_ppu(ppu, half);
    const std::uint8_t latch_after = ppu.read_register(0x2006);
    check(latch_after == 0x00, "write-only read after full hold: all bits decayed");
}

void test_oam_attr_cpu_read_mask() {
    // $2004 CPU-visible mask: sprite attribute bytes (OAMADDR & 3 == 2) have
    // bits 2..4 unimplemented and read 0. All other OAM bytes read as stored.
    // Writes to OAM are not masked (storage retains the full byte; rendering
    // behavior unaffected in this pass).
    bluenes::Cartridge cart;
    bluenes::Ppu ppu(cart);
    ppu.reset();

    // Write 0xFF to OAM bytes 0x00 (Y byte, non-attr), 0x01 (tile, non-attr),
    // 0x02 (attribute, masked), 0x05 (Y byte of sprite 1), 0x06 (attribute of
    // sprite 1), and 0xFE (attribute, masked).
    const int addr_list[] = {0x00, 0x01, 0x02, 0x05, 0x06, 0xFE};
    for (int a : addr_list) {
        ppu.write_register(0x2003, static_cast<std::uint8_t>(a));
        ppu.write_register(0x2004, 0xFF);
    }
    // Read back through $2004 (CPU-visible port).
    ppu.write_register(0x2003, 0x00);
    check(ppu.read_register(0x2004) == 0xFF, "OAM[0x00] non-attr reads 0xFF");
    ppu.write_register(0x2003, 0x01);
    check(ppu.read_register(0x2004) == 0xFF, "OAM[0x01] non-attr reads 0xFF");
    ppu.write_register(0x2003, 0x02);
    check(ppu.read_register(0x2004) == 0xE3, "OAM[0x02] attr byte masked to 0xE3");
    ppu.write_register(0x2003, 0x05);
    check(ppu.read_register(0x2004) == 0xFF, "OAM[0x05] non-attr reads 0xFF");
    ppu.write_register(0x2003, 0x06);
    check(ppu.read_register(0x2004) == 0xE3, "OAM[0x06] attr byte masked to 0xE3");
    ppu.write_register(0x2003, 0xFE);
    check(ppu.read_register(0x2004) == 0xE3, "OAM[0xFE] attr byte masked to 0xE3");

    // The latch is driven with the masked value, not the raw byte. Read
    // $2004 at attribute 0x02, then read write-only $2006 immediately: the
    // latch should hold 0xE3, not 0xFF.
    ppu.write_register(0x2003, 0x02);
    const std::uint8_t attr = ppu.read_register(0x2004);
    check(attr == 0xE3, "OAM[0x02] attr read gives 0xE3");
    const std::uint8_t latch_after_attr = ppu.read_register(0x2006);
    check(latch_after_attr == 0xE3,
          "write-only read after attr drives latch with masked 0xE3");

    // Sanity: after a non-attr read (0x00), latch holds 0xFF.
    ppu.write_register(0x2003, 0x00);
    (void)ppu.read_register(0x2004);
    const std::uint8_t latch_after_y = ppu.read_register(0x2006);
    check(latch_after_y == 0xFF, "write-only read after non-attr gives 0xFF");
}

void test_tail_layouts_roundtrip() {
    // 37-byte IOD2 roundtrip.
    bluenes::Cartridge cart;
    bluenes::Ppu src(cart);
    src.reset();
    src.write_register(0x2006, 0x5A);
    bluenes::ByteWriter w;
    check(src.serialize(w), "serialize src");
    std::vector<std::uint8_t> bytes = w.data();
    check(bytes.size() >= 80, "IOD2+OAM2 tail present");
    const std::size_t t = bytes.size() - 80;
    check(bytes[t] == 'I' && bytes[t+1] == 'O' && bytes[t+2] == 'D' && bytes[t+3] == '2',
          "IOD2 marker");
    bluenes::ByteReader r(bytes.data(), bytes.size());
    bluenes::Ppu dst(cart);
    dst.reset();
    std::string err;
    check(dst.deserialize(r, &err), "IOD2 roundtrip");
    check(dst.read_register(0x2006) == 0x5A, "latch roundtrips via IOD2");

    // 5-byte IOLT legacy roundtrip: strip 32 bytes from end to turn IOD2 into IOLT+1.
    // Build a synthetic legacy payload by taking the IOD2 body and replacing the
    // 37-byte tail with a 5-byte IOLT tail.
    std::vector<std::uint8_t> iolt_body(bytes.begin(), bytes.begin() + (bytes.size() - 80));
    iolt_body.push_back('I'); iolt_body.push_back('O'); iolt_body.push_back('L'); iolt_body.push_back('T');
    iolt_body.push_back(0x5A);
    bluenes::ByteReader riolt(iolt_body.data(), iolt_body.size());
    bluenes::Ppu dst2(cart);
    dst2.reset();
    check(dst2.deserialize(riolt, &err), "IOLT legacy accepted");
    check(dst2.read_register(0x2006) == 0x5A, "IOLT latch restored");
    // IOLT sets full hold on set bits; after hold-1 still fresh, after hold gone.
    advance_ppu(dst2, bluenes::Ppu::kIoLatchHoldDots - 1);
    check(dst2.read_register(0x2006) == 0x5A, "IOLT hold fresh at hold-1");
    advance_ppu(dst2, 1);
    check(dst2.read_register(0x2006) == 0x00, "IOLT hold decayed at hold");

    // 0-byte legacy (strip entire tail): latch defaults to 0.
    std::vector<std::uint8_t> no_tail(bytes.begin(), bytes.begin() + (bytes.size() - 80));
    bluenes::ByteReader rnt(no_tail.data(), no_tail.size());
    bluenes::Ppu dst3(cart);
    dst3.reset();
    dst3.write_register(0x2006, 0xAA);
    check(dst3.deserialize(rnt, &err), "legacy 0-byte accepted");
    check(dst3.read_register(0x2006) == 0x00, "legacy default latch 0");
}

void test_legacy_exact_37_iod2_still_accepted() {
    bluenes::Cartridge cart;
    bluenes::Ppu src(cart);
    src.reset();
    src.write_register(0x2006, 0x5A);
    bluenes::ByteWriter w;
    check(src.serialize(w), "serialize src");
    const std::vector<std::uint8_t> full = w.data();
    check(full.size() >= 80, "combined tail present");
    // Strip the 43-byte OAM2 tail to leave exactly the 37-byte IOD2 tail.
    std::vector<std::uint8_t> legacy_iod2(full.begin(), full.begin() + (full.size() - 43));
    bluenes::ByteReader r(legacy_iod2.data(), legacy_iod2.size());
    bluenes::Ppu dst(cart);
    dst.reset();
    std::string err;
    check(dst.deserialize(r, &err), "exact 37-byte IOD2 accepted (legacy)");
    check(dst.read_register(0x2006) == 0x5A, "IOD2 latch roundtrips");
    // The tracker must be neutral (odd=true, inactive) after a legacy load.
    // This is observable through $2004 on visible lines: without a tracker
    // the primary OAM path applies; the test does not assert bus values here,
    // only that the load succeeded and the latch roundtripped.
}

void test_invalid_tails_rejected_and_rollback() {
    bluenes::Cartridge cart;
    bluenes::Ppu src(cart);
    src.reset();
    src.write_register(0x2006, 0xA5);
    bluenes::ByteWriter w;
    check(src.serialize(w), "serialize src");
    const std::vector<std::uint8_t> good = w.data();

    auto expect_reject = [&](const std::vector<std::uint8_t>& bad, const char* msg) {
        bluenes::Ppu t(cart);
        t.reset();
        t.write_register(0x2006, 0x77);  // sentinel latch
        bluenes::ByteReader r(bad.data(), bad.size());
        std::string err;
        check(!t.deserialize(r, &err), msg);
        check(t.read_register(0x2006) == 0x77, std::string("rollback: ") + msg);
    };

    // Wrong marker 'XOD2'.
    std::vector<std::uint8_t> bad_marker = good;
    bad_marker[bad_marker.size() - 80] = 'X';
    expect_reject(bad_marker, "bad IOD2 marker rejected");

    // Wrong extent: one extra byte appended.
    std::vector<std::uint8_t> extra = good;
    extra.push_back(0x00);
    expect_reject(extra, "extra byte past IOD2 rejected");

    // Remaining > hold (bit 7 of remaining exceeds 134233).
    std::vector<std::uint8_t> big_rem = good;
    const std::size_t roff = big_rem.size() - 80 + 5 + 7 * 4;  // last u32
    big_rem[roff] = 0xFF; big_rem[roff+1] = 0xFF;
    big_rem[roff+2] = 0x02; big_rem[roff+3] = 0x00;  // 0x2FFFF > 134233
    expect_reject(big_rem, "remaining > hold rejected");

    // Latch/remaining disagree: set bit 1 of latch without setting remaining 0.
    std::vector<std::uint8_t> disagree = good;
    const std::size_t loff = disagree.size() - 80 + 4;  // latch byte
    disagree[loff] |= 0x02;  // set bit 1 of latch while its remaining is 0
    expect_reject(disagree, "latch/remaining disagree rejected");
}

void test_mid_interval_save_without_intervening_read() {
    // Drive latch, advance to nonzero remaining, save with no read since
    // drive, and reload. Remaining at save must equal remaining at load
    // (deterministic), and after reload a reloaded wait of that remaining
    // must decay the bit at the exact boundary.
    bluenes::Cartridge cart;
    bluenes::Ppu src(cart);
    src.reset();
    src.write_register(0x2006, 0xC3);
    const std::uint64_t half = bluenes::Ppu::kIoLatchHoldDots / 2;
    advance_ppu(src, half);
    bluenes::ByteWriter w;
    check(src.serialize(w), "serialize mid-interval");
    bluenes::ByteReader r(w.data().data(), w.data().size());
    bluenes::Ppu dst(cart);
    dst.reset();
    std::string err;
    check(dst.deserialize(r, &err), "deserialize mid-interval");
    // Immediately after load: latch still set (remaining > 0).
    check(dst.read_register(0x2006) == 0xC3, "latch set at reload (mid-interval)");
    // The load has consumed 1 dot via the read above (io_advance); remaining
    // should be half - 1 at most. Advance to just before the hold boundary
    // and check still fresh, then one past and check decayed.
    const std::uint64_t left = bluenes::Ppu::kIoLatchHoldDots - half;
    // After the read above, delta of 0 was computed (now == io_now_).
    // Advance `left - 1` dots from here: still fresh.
    advance_ppu(dst, left - 2);  // the read itself consumed ~1 dot
    check(dst.read_register(0x2006) == 0xC3, "still fresh just before hold end");
    advance_ppu(dst, 3);
    check(dst.read_register(0x2006) == 0x00, "decayed just after hold end");

    // Deterministic re-load: a second deserialize of the same bytes with the
    // same dot advance must produce the same outcome.
    bluenes::Ppu dst2(cart);
    dst2.reset();
    bluenes::ByteReader r2(w.data().data(), w.data().size());
    check(dst2.deserialize(r2, &err), "re-load mid-interval");
    check(dst2.read_register(0x2006) == 0xC3, "re-load latch set");
    advance_ppu(dst2, left - 2);
    check(dst2.read_register(0x2006) == 0xC3, "re-load fresh before hold end");
    advance_ppu(dst2, 3);
    check(dst2.read_register(0x2006) == 0x00, "re-load decayed after hold end");
}

}  // namespace

int main() {
    test_six_bit_storage_and_grayscale();
    test_write_only_read_does_not_refresh();
    test_2002_low_bits_no_refresh();
    test_palette_undriven_top_two_age();
    test_oam_attr_cpu_read_mask();
    test_tail_layouts_roundtrip();
    test_legacy_exact_37_iod2_still_accepted();
    test_invalid_tails_rejected_and_rollback();
    test_mid_interval_save_without_intervening_read();
    if (failures != 0) {
        std::cerr << "palette_quirks_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "palette_quirks_test: PASS\n";
    return 0;
}
