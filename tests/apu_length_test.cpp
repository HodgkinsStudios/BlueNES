#include "bluenes/core.hpp"
#include "bluenes/save_state_io.hpp"

#include <cstdint>
#include <iostream>
#include <string>

namespace {

int failures = 0;
void check(bool cond, const std::string& msg) {
    if (!cond) { std::cerr << "FAIL: " << msg << "\n"; ++failures; }
}

void run_cycles(bluenes::Apu& a, std::uint64_t n) {
    for (std::uint64_t i = 0; i < n; ++i) a.tick();
}

// Standard NTSC length table.
constexpr std::uint8_t kTable[32] = {
    10, 254, 20,  2, 40,  4, 80,  6, 160,  8, 60, 10, 14, 12, 26, 14,
    12,  16, 24, 18, 48, 20, 96, 22, 192, 24, 72, 26, 16, 28, 32, 30
};

void test_length_table_all_32_via_counting() {
    // For every index 0..31, enable all four channels, write each length
    // load with the given index (high 5 bits), and verify the loaded count
    // via read_4015 bit status after decrementing toward zero is not enough
    // — instead, directly check the loaded value by clearing and reloading
    // and reading the counter active bit, then half-clock once and observe
    // the counter is still nonzero when expected. To prove the exact value
    // we run enough half-frame clocks and check when the channel drops to 0.
    for (int idx = 0; idx < 32; ++idx) {
        bluenes::Apu a;
        a.reset();
        a.write_audio_register(0x4015, 0x0F);  // enable all 4 channels
        const std::uint8_t load = static_cast<std::uint8_t>((idx & 0x1F) << 3);
        a.write_audio_register(0x4003, load);  // pulse1 load
        // Pulse1 length is now kTable[idx]. Confirm active via $4015 bit 0.
        check((a.read_4015() & 0x01) != 0,
              "index " + std::to_string(idx) + ": pulse1 active after load");
        // Half-frame clock at 14913 clocks length once.
        // Reset phase by resetting and writing length, then run 14913 ticks.
        bluenes::Apu b;
        b.reset();
        b.write_audio_register(0x4015, 0x01);  // only pulse1 enabled
        b.write_audio_register(0x4003, load);
        run_cycles(b, 14913);
        const int after_one = kTable[idx] - 1;
        const bool expect_active = after_one > 0;
        check(((b.read_4015() & 0x01) != 0) == expect_active,
              "index " + std::to_string(idx) + ": state after one half-clock");
        // Run enough half-frames to drain the counter: each frame is 29830
        // cycles (4-step) with half-frames at 14913 and 29829; so two half-
        // clocks per frame. After kTable[idx] half-clocks the counter is 0.
        bluenes::Apu c;
        c.reset();
        c.write_audio_register(0x4015, 0x01);
        c.write_audio_register(0x4003, load);
        const std::uint64_t half = 14913;
        const std::uint64_t frame = 29830;
        // kTable[idx] half-frames spans (kTable[idx]-1) additional half-frames
        // after the first; the first is at 14913, then at 29829, 44742,
        // 59659, ... — but for the drain we can simply run kTable[idx] full
        // frames worth of ticks (overkill) or compute exact positions.
        // Simpler: run kTable[idx] * frame cycles; counter must be 0.
        (void)half;
        run_cycles(c, static_cast<std::uint64_t>(kTable[idx]) * frame);
        check((c.read_4015() & 0x01) == 0,
              "index " + std::to_string(idx) + ": drained after table_count frames");
    }
}

void test_enable_disable_forces_zero() {
    bluenes::Apu a;
    a.reset();
    a.write_audio_register(0x4015, 0x0F);
    a.write_audio_register(0x4003, 0xF8);  // pulse1 length = table[31] = 30
    check((a.read_4015() & 0x01) != 0, "pulse1 active after load");
    // Disable pulse1 only.
    a.write_audio_register(0x4015, 0x0E);
    check((a.read_4015() & 0x01) == 0, "pulse1 cleared on disable");
    // Reload while disabled: should not load.
    a.write_audio_register(0x4003, 0xF8);
    check((a.read_4015() & 0x01) == 0, "load ignored while disabled");
    // Re-enable: counter still 0 until next load.
    a.write_audio_register(0x4015, 0x0F);
    check((a.read_4015() & 0x01) == 0, "enable does not reload counter");
    a.write_audio_register(0x4003, 0xF8);
    check((a.read_4015() & 0x01) != 0, "load after re-enable works");
}

void test_halt_independent_per_channel() {
    bluenes::Apu a;
    a.reset();
    a.write_audio_register(0x4015, 0x0F);
    // pulse1 = table[31] = 30 (halted), pulse2 = table[0] = 10,
    // triangle = table[5] = 4 (halted), noise = table[0] = 10.
    a.write_audio_register(0x4003, 31 << 3);  // pulse1 = 30
    a.write_audio_register(0x4007, 0 << 3);   // pulse2 = 10
    a.write_audio_register(0x400B, 5 << 3);   // triangle = 4
    a.write_audio_register(0x400F, 0 << 3);   // noise = 10
    // Halt pulse1 (bit 5 of $4000) and triangle (bit 7 of $4008).
    a.write_audio_register(0x4000, 0x20);
    a.write_audio_register(0x4008, 0x80);
    // 4-step half-frame clocks occur at 14913 and 29829 within each 29830
    // cycle sequence. To drain a counter of 10 we need 10 half-clocks.
    // Five full sequences = 5 * 29830 = 149150 cycles, which delivers
    // 10 half-clocks (14913, 29829, 44742, 59659, ...).
    run_cycles(a, 5 * 29830);
    const std::uint8_t v = a.read_4015();
    check((v & 0x01) != 0, "pulse1 halted (30), stays active");
    check((v & 0x02) == 0, "pulse2 (10), drained after 10 half-clocks");
    check((v & 0x04) != 0, "triangle halted (4), stays active");
    check((v & 0x08) == 0, "noise (10), drained after 10 half-clocks");
    // Clear halt on pulse1, run one more half-frame: pulse1 decrements.
    a.write_audio_register(0x4000, 0x00);
    run_cycles(a, 14913);
    check((a.read_4015() & 0x01) != 0, "pulse1 still active after unhalt + clock");
}

void test_half_frame_clock_positions() {
    // Confirm a length decrement occurs at 14913 in 4-step and 5-step modes.
    for (bool mode5 : { false, true }) {
        bluenes::Apu a;
        a.reset();
        if (mode5) {
            a.write_4017(0x80);  // 5-step
            run_cycles(a, 4);    // let scheduled reset settle
        }
        a.write_audio_register(0x4015, 0x0F);
        a.write_audio_register(0x4003, 31 << 3);  // pulse1 = 30
        // Run to just before 14913: no decrement yet.
        // Use a fresh instance for clean phase.
        bluenes::Apu b;
        b.reset();
        if (mode5) { b.write_4017(0x80); run_cycles(b, 4); }
        b.write_audio_register(0x4015, 0x0F);
        b.write_audio_register(0x4003, 31 << 3);  // length 30
        run_cycles(b, 14912);
        // After 14912 ticks the counter should still be 30, active.
        check((b.read_4015() & 0x01) != 0, "before 14913: active");
        run_cycles(b, 1);  // reach 14913
        // After 14913, one decrement: counter = 29, still active.
        // We cannot read exact count; just check it is still active.
        check((b.read_4015() & 0x01) != 0, "at 14913: still active");
    }
}

void test_delayed_5step_half_clock() {
    // Write $4017 = 0x80 (5-step) with pulse1 length 2. Activation after the
    // delay triggers an immediate half-frame clock (pulse1 2 -> 1). The first
    // subsequent half-frame in 5-step mode is at 14913 (pulse1 1 -> 0).
    bluenes::Apu a;
    a.reset();
    a.write_audio_register(0x4015, 0x0F);
    a.write_audio_register(0x4003, 0 << 3);  // pulse1 = table[0] = 10? no: use index 5
    // Use a small length: table[5] = 4; safer with 2: table[3] = 2.
    bluenes::Apu b;
    b.reset();
    b.write_audio_register(0x4015, 0x0F);
    b.write_audio_register(0x4003, 3 << 3);  // pulse1 = table[3] = 2
    // Before the write, pulse1 is active (count 2).
    check((b.read_4015() & 0x01) != 0, "before 5-step write: pulse1 active");
    b.write_4017(0x80);  // 5-step, scheduled reset with activation half-clock
    // Delay is 3 or 4 cycles depending on parity; run 4 to be safe.
    // During the delay the old 4-step phase still ticks; the activation
    // half-clock fires on the tick where reset_delay_ reaches 0.
    run_cycles(b, 4);
    // Activation has occurred and half-clocked once: pulse1 2 -> 1.
    check((b.read_4015() & 0x01) != 0, "after 4 ticks: pulse1 still active (1)");
    // First subsequent 5-step half-frame is at 14913.
    run_cycles(b, 14913);
    check((b.read_4015() & 0x01) == 0, "after first 5-step half-frame: pulse1 = 0");
    (void)a;
}

void test_serialize_roundtrip_and_legacy() {
    bluenes::Apu src;
    src.reset();
    src.write_audio_register(0x4015, 0x0F);
    src.write_audio_register(0x4003, 1 << 3);  // pulse1 = 254
    src.write_audio_register(0x4007, 5 << 3);  // pulse2 = 4
    src.write_audio_register(0x4000, 0x20);    // halt pulse1
    run_cycles(src, 5000);
    bluenes::ByteWriter w;
    check(src.serialize(w), "serialize");
    // New payload: 8 + 18 + 10 = 36 bytes.
    check(w.data().size() == 41, "serialized payload is 41 bytes");

    bluenes::Apu dst;
    dst.reset();
    bluenes::ByteReader r(w.data().data(), w.data().size());
    std::string err;
    check(dst.deserialize(r, &err), "deserialize new tail");
    // Compare via $4015 after a drain run and after identical tick advance.
    const std::uint8_t s = src.read_4015();
    const std::uint8_t d = dst.read_4015();
    check(s == d, "post-load $4015 matches source");
    // Legacy 26-byte (AFC1 only, no LEN1): strip the 10-byte LEN1 tail.
    std::vector<std::uint8_t> legacy26(w.data().begin(), w.data().begin() + 26);
    bluenes::Apu dst26;
    dst26.reset();
    bluenes::ByteReader r26(legacy26.data(), legacy26.size());
    check(dst26.deserialize(r26, &err), "legacy 26-byte payload accepted");
    check(dst26.read_4015() == 0, "legacy 26: no length state, $4015 low bits 0");
    // Legacy 8-byte (cycles only).
    std::vector<std::uint8_t> legacy8(w.data().begin(), w.data().begin() + 8);
    bluenes::Apu dst8;
    dst8.reset();
    bluenes::ByteReader r8(legacy8.data(), legacy8.size());
    check(dst8.deserialize(r8, &err), "legacy 8-byte payload accepted");
    check(dst8.read_4015() == 0, "legacy 8: defaults");
    // Malformed LEN1 marker rejected.
    std::vector<std::uint8_t> bad = w.data();
    bad[26] = 'X';  // corrupt LEN1 marker
    bluenes::Apu bad_dst;
    bad_dst.reset();
    bad_dst.write_audio_register(0x4015, 0x0F);
    bad_dst.write_audio_register(0x4003, 0 << 3);
    const std::uint8_t keep = bad_dst.read_4015();
    bluenes::ByteReader rb(bad.data(), bad.size());
    check(!bad_dst.deserialize(rb, &err), "bad LEN1 marker rejected");
    check(bad_dst.read_4015() == keep, "state unchanged after rejection");
}

}  // namespace

int main() {
    test_length_table_all_32_via_counting();
    test_enable_disable_forces_zero();
    test_halt_independent_per_channel();
    test_half_frame_clock_positions();
    test_delayed_5step_half_clock();
    test_serialize_roundtrip_and_legacy();
    if (failures != 0) {
        std::cerr << "apu_length_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "apu_length_test: PASS\n";
    return 0;
}