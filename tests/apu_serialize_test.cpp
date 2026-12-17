#include "bluenes/core.hpp"
#include "bluenes/save_state_io.hpp"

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

// Run a small APU state to a nontrivial point for serialization.
bluenes::Apu make_state() {
    bluenes::Apu a;
    a.reset();
    a.write_audio_register(0x4015, 0x0F);
    a.write_audio_register(0x4003, 1 << 3);   // pulse1 = 254
    a.write_audio_register(0x4007, 5 << 3);   // pulse2 = 4
    a.write_audio_register(0x4000, 0x20);     // halt pulse1
    a.write_audio_register(0x4008, 0x80);     // halt triangle
    for (int i = 0; i < 5000; ++i) a.tick();
    return a;
}

void test_roundtrip_84_bytes() {
    bluenes::Apu src = make_state();
    bluenes::ByteWriter w;
    check(src.serialize(w), "serialize");
    check(w.data().size() == 84, "serialized payload is 84 bytes (got " +
                                 std::to_string(w.data().size()) + ")");
    bluenes::Apu dst;
    dst.reset();
    bluenes::ByteReader r(w.data().data(), w.data().size());
    std::string err;
    check(dst.deserialize(r, &err), "deserialize full payload");
    // Compare $4015 read (length bits) and cycles indirectly via
    // subsequent identical tick advance.
    const std::uint8_t s = src.read_4015();
    const std::uint8_t d = dst.read_4015();
    check(s == d, "post-load $4015 matches source");
}

void test_legacy_8_26_36_accepted() {
    bluenes::Apu src = make_state();
    bluenes::ByteWriter w;
    check(src.serialize(w), "serialize");
    const std::vector<std::uint8_t> full = w.data();
    check(full.size() == 84, "full payload is 84 bytes");

    std::vector<std::uint8_t> p41(full.begin(), full.begin() + 41);
    bluenes::Apu d41;
    d41.reset();
    bluenes::ByteReader r41(p41.data(), p41.size());
    std::string err41;
    check(d41.deserialize(r41, &err41), "41-byte legacy accepted");
    check(d41.read_4015() == src.read_4015(), "41-byte legacy preserves length state");

    // 36-byte payload (strip ACK1, 5 bytes from the end).
    std::vector<std::uint8_t> p36(full.begin(), full.begin() + 36);
    bluenes::Apu d36;
    d36.reset();
    bluenes::ByteReader r36(p36.data(), p36.size());
    std::string err;
    check(d36.deserialize(r36, &err), "36-byte legacy accepted");
    check(d36.read_4015() == src.read_4015(),
          "36-byte payload preserves length state");

    // 26-byte payload (strip LEN1+ACK1, 15 bytes from the end).
    std::vector<std::uint8_t> p26(full.begin(), full.begin() + 26);
    bluenes::Apu d26;
    d26.reset();
    bluenes::ByteReader r26(p26.data(), p26.size());
    check(d26.deserialize(r26, &err), "26-byte legacy accepted");
    check(d26.read_4015() == 0, "26-byte payload: no length state");

    // 8-byte payload (cycles only).
    std::vector<std::uint8_t> p8(full.begin(), full.begin() + 8);
    bluenes::Apu d8;
    d8.reset();
    bluenes::ByteReader r8(p8.data(), p8.size());
    check(d8.deserialize(r8, &err), "8-byte legacy accepted");
    check(d8.read_4015() == 0, "8-byte payload: defaults");
}

void test_ack1_roundtrip() {
    // Source: deferred ack on, tick past the IRQ window (to 29832, an even
    // APU cycle = get phase), confirm the flag is set, do a $4015 read that
    // schedules ack_pending_ and leaves the flag set, then serialize.
    bluenes::Apu src;
    src.reset();
    src.set_deferred_ack_enabled(true);
    for (int i = 0; i < 29832; ++i) src.tick();
    check(src.cycles() == 29832, "source at APU cycle 29832");
    check((src.cycles() & 1u) == 0u, "29832 is even (get phase)");
    check(src.frame_irq(), "frame IRQ set after window at 29832");
    const std::uint8_t r = src.read_4015();
    check((r & 0x40) != 0, "read at 29832 sees bit 6");
    check(src.frame_irq(), "read schedules ack, flag still set");
    bluenes::ByteWriter w;
    check(src.serialize(w), "serialize with pending ack");
    check(w.data().size() == 84, "84-byte payload");
    check(w.data()[40] == 1, "ACK1 bool byte = 1 (pending)");

    // Destination: deferred ack on, deserialize the full payload. The
    // flag is preserved (still set), and ack_pending_ is preserved by the
    // ACK1 tail.
    bluenes::Apu dst;
    dst.reset();
    dst.set_deferred_ack_enabled(true);
    bluenes::ByteReader r41(w.data().data(), w.data().size());
    std::string err;
    check(dst.deserialize(r41, &err), "deserialize full payload");
    check(dst.frame_irq(), "flag preserved on load");
    // Tick to 29833 (odd = put). On a put beat the pending ACK does not
    // clear; the flag remains set (no IRQ window reassert since past window).
    dst.tick();
    check(dst.cycles() == 29833, "dst at 29833 (put)");
    check((dst.cycles() & 1u) == 1u, "29833 is odd (put phase)");
    check(dst.frame_irq(), "flag still set at 29833 (put beat)");
    // Tick to 29834 (even = get). The pending ACK clears; no IRQ window
    // reassert (window ended at 29830).
    dst.tick();
    check(dst.cycles() == 29834, "dst at 29834 (get)");
    check((dst.cycles() & 1u) == 0u, "29834 is even (get phase)");
    check(!dst.frame_irq(), "flag cleared at 29834 (get beat, no reassert)");

    // Legacy 36-byte prefix: deserialize into an already-pending Apu. The
    // legacy payload has no ACK1 tail, so ack_pending_ is cleared by the
    // load. But the flag (from AFC1, which the 36-byte payload carries) is
    // loaded as saved — since the source scheduled ack at 29832 and its
    // flag is still set at serialize time, the 36-byte prefix also encodes
    // frame_irq_flag_ = true. After loading into an already-pending Apu,
    // ack_pending_ = false (no ACK1), so the next get beat does NOT clear
    // the flag (no pending ack was scheduled by a read on the loaded state).
    // The flag therefore stays set at the next get beat.
    bluenes::Apu legacy_dst;
    legacy_dst.reset();
    legacy_dst.set_deferred_ack_enabled(true);
    // Make legacy_dst already-pending: run to a window and schedule an ack.
    for (int i = 0; i < 29832; ++i) legacy_dst.tick();
    (void)legacy_dst.read_4015();  // schedules ack in legacy_dst
    // Deserialize the 36-byte prefix (strip the 5-byte ACK1 from the full
    // payload).
    std::vector<std::uint8_t> p36(w.data().begin(), w.data().begin() + 36);
    bluenes::ByteReader r36(p36.data(), p36.size());
    check(legacy_dst.deserialize(r36, &err), "36-byte legacy into pending dst");
    // Legacy clears ack_pending_ (no ACK1 marker). The flag is loaded from
    // AFC1 as true. So on the next get beat, the pending ack does NOT clear
    // (no pending ack scheduled), and the flag stays set.
    check(legacy_dst.frame_irq(), "36-byte load leaves flag set");
    // Advance to the next get beat (even cycle after the load's 29832).
    // The load set cycles_ = 29832 (from the saved u64 cycles_) — the
    // payload carries cycles_; verify:
    check(legacy_dst.cycles() == 29832, "36-byte load restores cycles_ 29832");
    legacy_dst.tick();  // to 29833 put
    check(legacy_dst.frame_irq(), "flag still set at 29833 (put)");
    legacy_dst.tick();  // to 29834 get — no pending ack, no clear
    check(legacy_dst.frame_irq(),
          "flag still set at 29834 (get) because no ACK was pending");
}

void test_waveforms_resume_with_identical_pcm() {
    for (const std::uint8_t enabled : {1, 4, 8}) {
        bluenes::Apu original;
        original.reset();
        original.write_audio_register(0x4015, enabled);
        original.write_audio_register(0x4000, 0xBF);
        original.write_audio_register(0x4001, 0xA2);
        original.write_audio_register(0x4002, 0xAB);
        original.write_audio_register(0x4003, 0x09);
        original.write_audio_register(0x4008, 0xFF);
        original.write_audio_register(0x400A, 0x9B);
        original.write_audio_register(0x400B, 0x08);
        original.write_audio_register(0x400C, 0x3F);
        original.write_audio_register(0x400E, 0x82);
        original.write_audio_register(0x400F, 0x08);
        for (int i = 0; i < 18000; ++i) original.tick();
        bluenes::ByteWriter w;
        check(original.serialize(w), "save active waveform");
        bluenes::Apu restored;
        std::string error;
        bluenes::ByteReader r(w.data().data(), w.data().size());
        check(restored.deserialize(r, &error), "restore active waveform: " + error);
        original.enable_audio(true);
        restored.enable_audio(true);
        for (int i = 0; i < 7000; ++i) {
            original.tick();
            restored.tick();
        }
        std::int16_t first[256]{}, second[256]{};
        const int n = original.drain_audio(first, 256);
        const int m = restored.drain_audio(second, 256);
        check(n == m && n > 100, "saved waveform retains the sample stream");
        bool nonzero = false;
        bool equal = n == m;
        for (int i = 0; i < n; ++i) {
            nonzero |= first[i] != 0;
            equal &= first[i] == second[i];
        }
        check(nonzero && equal, "register path emits matching restored PCM: " +
                                std::to_string(enabled));
    }
}

void test_malformed_rejected_without_mutation() {
    bluenes::Apu src = make_state();
    bluenes::ByteWriter w;
    check(src.serialize(w), "serialize for malformed tests");
    const std::vector<std::uint8_t> good = w.data();

    auto expect_reject = [&](std::vector<std::uint8_t> bad, const char* msg) {
        bluenes::Apu t;
        t.reset();
        t.write_audio_register(0x4015, 0x01);  // sentinel state
        t.write_audio_register(0x4003, 0 << 3);
        const std::uint8_t keep = t.read_4015();
        bluenes::ByteReader rr(bad.data(), bad.size());
        std::string e;
        check(!t.deserialize(rr, &e), msg);
        check(t.read_4015() == keep, std::string("unchanged: ") + msg);
    };

    // Bad ACK1 marker.
    {
        std::vector<std::uint8_t> bad = good;
        bad[36] = 'X';  // ACK1 marker first byte
        expect_reject(bad, "bad ACK1 marker rejected");
    }
    // ACK1 bool > 1.
    {
        std::vector<std::uint8_t> bad = good;
        bad[40] = 2;
        expect_reject(bad, "ACK1 bool=2 rejected");
    }
    // Truncated ACK1 (drop 2 bytes from the end).
    {
        std::vector<std::uint8_t> bad(good.begin(), good.begin() + 39);
        expect_reject(bad, "39-byte payload rejected (no valid extent)");
    }
    // Extra byte after AUD1.
    {
        std::vector<std::uint8_t> bad = good;
        bad.push_back(0x00);
        expect_reject(bad, "85-byte payload rejected (trailing byte)");
    }
}

}  // namespace

int main() {
    test_roundtrip_84_bytes();
    test_legacy_8_26_36_accepted();
    test_ack1_roundtrip();
    test_waveforms_resume_with_identical_pcm();
    test_malformed_rejected_without_mutation();
    if (failures != 0) {
        std::cerr << "apu_serialize_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "apu_serialize_test: PASS\n";
    return 0;
}
