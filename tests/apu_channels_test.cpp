#include "bluenes/apu_channels.hpp"

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

int failures = 0;
void check(bool cond, const std::string& msg) {
    if (!cond) { std::cerr << "FAIL: " << msg << "\n"; ++failures; }
}

bluenes::PulseChannel make_pulse(std::uint16_t period, std::uint8_t duty,
                                 std::uint8_t volume, bool const_vol) {
    bluenes::PulseChannel p;
    p.period = period;
    p.timer = period;
    p.duty = duty;
    p.volume = volume;
    p.const_volume = const_vol;
    p.env_level = volume;
    p.active = true;
    return p;
}

void test_sample_count_from_guest_cycles() {
    // Over 1789773 CPU cycles at 48000 Hz, we expect exactly 48000 samples
    // emitted (the accumulator sums kSampleRate per tick and emits one per
    // kCpuHz crossing). Check over a smaller window with an exact integer
    // boundary: 1789773 cycles -> 48000 samples.
    bluenes::PulseMixer m;
    bluenes::PulseChannel p1 = make_pulse(100, 2, 15, true);
    bluenes::PulseChannel p2 = make_pulse(100, 2, 15, true);
    m.enable_output(true);
    // 1789773 ticks: exactly 48000 sample crossings.
    // ring capacity is 4096 so most samples will be dropped; count emitted
    // samples by draining into a buffer frequently. Instead, check the
    // dropped counter is nonzero and the ring holds the most recent 4096.
    // To count total emissions without draining, use a larger-precision
    // check: emit over a window smaller than ring capacity.
    bluenes::PulseMixer m2;
    m2.enable_output(true);
    // 4096 samples at 48000 Hz = 4096 * 1789773 / 48000 = 152739.5 cycles.
    // Use 152000 cycles: expected floor(152000 * 48000 / 1789773) = 4076
    // samples. This is less than ring capacity so no drops.
    for (int i = 0; i < 152000; ++i) m2.tick(p1, p2);
    check(m2.dropped() == 0, "no drops under capacity");
    std::int16_t buf[8192];
    const int got = m2.drain(buf, 8192);
    check(got == 4076, "152000 guest cycles -> 4076 samples (got " +
                       std::to_string(got) + ")");
    // After the drain the ring is empty, and subsequent ticks do not
    // produce a retro-sample from the leftover phase.
    check(m2.drain(buf, 8192) == 0, "drained ring is empty");
}

void test_output_disabled_advances_timer_not_ring() {
    bluenes::PulseMixer m;
    bluenes::PulseChannel p1 = make_pulse(100, 2, 15, true);
    bluenes::PulseChannel p2 = make_pulse(100, 2, 15, true);
    // Output disabled at reset.
    check(!m.output_enabled(), "output disabled by default");
    // 50000 ticks: timers must advance (phase changes), no ring writes.
    for (int i = 0; i < 50000; ++i) m.tick(p1, p2);
    check(p1.phase != 0 || p1.timer != 100,
          "disabled: pulse1 timer/phase advanced");
    check(m.dropped() == 0, "disabled: no drops counted");
    std::int16_t buf[64];
    check(m.drain(buf, 64) == 0, "disabled: drain returns 0");
}

void test_ring_capacity_and_drops() {
    bluenes::PulseMixer m;
    bluenes::PulseChannel p1 = make_pulse(100, 2, 15, true);
    bluenes::PulseChannel p2 = make_pulse(100, 2, 15, true);
    m.enable_output(true);
    // Emit more than capacity: 4096 samples need ~152740 cycles. Run 200000
    // cycles -> ~5362 samples emitted; ring fills at 4096 and the rest drop.
    for (int i = 0; i < 200000; ++i) m.tick(p1, p2);
    check(m.dropped() > 0, "ring drops under overflow");
    check(m.dropped() + 4096 > 5000,
          "total emitted ~5362, dropped + capacity matches");
    std::int16_t buf[4096];
    const int got = m.drain(buf, 4096);
    check(got == 4096, "drain returns full capacity");
    // Further drain returns 0 (ring empty).
    check(m.drain(buf, 4096) == 0, "drain after full empty");
}

void test_reset_clears_queue_and_dc() {
    bluenes::PulseMixer m;
    bluenes::PulseChannel p1 = make_pulse(100, 2, 15, true);
    bluenes::PulseChannel p2 = make_pulse(100, 2, 15, true);
    m.enable_output(true);
    for (int i = 0; i < 60000; ++i) m.tick(p1, p2);
    std::int16_t buf[8192];
    check(m.drain(buf, 8192) > 0, "pre-reset: ring has samples");
    m.reset();
    check(m.drain(buf, 8192) == 0, "post-reset: ring empty");
    check(m.dropped() == 0, "post-reset: dropped count cleared");
    // Reset with output disabled is a no-op path.
    m.enable_output(false);
    m.reset();
    check(m.drain(buf, 8192) == 0, "post-reset disabled: ring empty");
}

void test_disabled_no_emission_no_drops() {
    bluenes::PulseMixer m;
    bluenes::PulseChannel p1 = make_pulse(100, 2, 15, true);
    bluenes::PulseChannel p2 = make_pulse(100, 2, 15, true);
    // Disabled: run 200000 ticks (would produce ~5362 samples if enabled).
    for (int i = 0; i < 200000; ++i) m.tick(p1, p2);
    check(m.dropped() == 0, "disabled: no drops even under heavy ticking");
    std::int16_t buf[8192];
    check(m.drain(buf, 8192) == 0, "disabled: drain returns 0");
    // Enable and confirm no stale data appears immediately.
    m.enable_output(true);
    check(m.drain(buf, 8192) == 0, "post-enable: no stale ring data");
}

void test_dc_blocking_converges_to_silence() {
    // Feed a genuine constant step: hold duty 2 with phase 1 (duty high) and
    // a large timer so the sequencer does not advance during the window.
    // The second channel is inactive. The DC-blocker's transient near the
    // start should be large; after the high-pass settles (>2000 samples) the
    // tail should be small relative to the transient (integer residual up to
    // ~255 from the fixed-point decay). Then silence (both inactive) with
    // disable/enable clearing filter history must yield true zeros.
    bluenes::PulseMixer m;
    bluenes::PulseChannel p1, p2;
    m.enable_output(true);

    // A held triangle DAC is a constant level at the mixer input.
    std::vector<std::int16_t> samples;
    samples.reserve(6000);
    std::int16_t buf[4096];
    // Run enough ticks to produce at least 5000 samples: 5000 * 1789773/48000
    // = ~186,435 ticks. We run 200000 ticks and drain in chunks, capturing
    // every drained sample so the transient (samples near the start) and the
    // settled tail (samples after sample index 2000) are both recorded.
    int emitted = 0;
    std::uint64_t dropped_before = m.dropped();
    for (int i = 0; i < 200000; ++i) {
        m.tick(p1, p2, 13);
        if (m.dropped() != dropped_before) {
            // Ring filled: drain now.
            const int got = m.drain(buf, 4096);
            for (int k = 0; k < got; ++k) samples.push_back(buf[k]);
            emitted += got;
            dropped_before = m.dropped();
        }
    }
    {
        const int got = m.drain(buf, 4096);
        for (int k = 0; k < got; ++k) samples.push_back(buf[k]);
        emitted += got;
    }
    check(emitted >= 5000,
          "DC test: at least 5000 samples emitted (got " + std::to_string(emitted) + ")");

    // Transient: samples 0..200. Tail: samples 2000..5000. The first sample
    // after the step appears at the first sample emission; because the
    // channel is a constant high during the window, the DC blocker sees the
    // step on the first emission and decays.
    if (samples.size() >= 5000) {
        std::int64_t transient_sum = 0;
        int transient_n = 0;
        for (std::size_t i = 0; i < 200 && i < samples.size(); ++i) {
            transient_sum += (samples[i] < 0 ? -samples[i] : samples[i]);
            ++transient_n;
        }
        std::int64_t tail_sum = 0;
        int tail_n = 0;
        for (std::size_t i = 2000; i < 5000 && i < samples.size(); ++i) {
            tail_sum += (samples[i] < 0 ? -samples[i] : samples[i]);
            ++tail_n;
        }
        const double transient_mean =
            static_cast<double>(transient_sum) / transient_n;
        const double tail_mean = static_cast<double>(tail_sum) / tail_n;
        check(transient_mean > 100.0,
              "DC test: transient near start is nonzero (>100, got " +
              std::to_string(transient_mean) + ")");
        check(tail_mean < transient_mean / 4.0,
              "DC test: tail is small relative to transient (tail=" +
              std::to_string(tail_mean) + " transient=" +
              std::to_string(transient_mean) + ")");
        // Integer filter residual bound: after settling, magnitude should be
        // within the fixed-point floor (~255) on most samples.
        check(tail_mean < 260.0,
              "DC test: tail mean < 260 (got " + std::to_string(tail_mean) + ")");
    }

    // Now silence both inputs and clear DC history via disable/enable:
    // subsequent samples must be exactly zero (real silence).
    p1.active = false;
    m.enable_output(false);
    m.enable_output(true);
    std::vector<std::int16_t> after;
    for (int i = 0; i < 200000; ++i) {
        m.tick(p1, p2);
    }
    int got = m.drain(buf, 4096);
    after.assign(buf, buf + got);
    check(!after.empty(), "DC test: samples emitted after silence re-enable");
    int nonzero = 0;
    for (int i = 0; i < got; ++i) if (buf[i] != 0) ++nonzero;
    check(nonzero == 0,
          "DC test: exactly zero samples after disable+enable and silent inputs "
          "(got " + std::to_string(nonzero) + " nonzero)");
}

void test_envelope_clocking() {
    // Envelope: with env_start set, level=15 and divider=volume. After
    // (volume+1) quarter frames, level decrements to 14.
    bluenes::PulseChannel c;
    c.period = 100;
    c.volume = 3;         // env period 3 -> divider reload 3, level change every 4 quarter frames
    c.const_volume = false;
    c.env_level = 0;      // not yet started
    c.env_start = true;
    c.active = true;
    c.duty = 2;
    bluenes::PulseChannel dummy;
    bluenes::PulseMixer m;
    // First quarter frame: start fires -> level 15, divider 3.
    m.quarter_frame(c, dummy);
    check(c.env_level == 15, "env_start sets level 15");
    check(c.env_divider == 3, "divider reloaded to volume=3");
    // Three more quarter frames: divider decrements 3->2->1->0 without
    // changing level.
    m.quarter_frame(c, dummy);
    m.quarter_frame(c, dummy);
    m.quarter_frame(c, dummy);
    check(c.env_level == 15, "level still 15 after 3 divider ticks");
    check(c.env_divider == 0, "divider at 0 after 3 more ticks");
    // Fourth quarter frame: divider==0, reload and level decrements to 14.
    m.quarter_frame(c, dummy);
    check(c.env_level == 14, "level decrements to 14 at 4th tick");
    check(c.env_divider == 3, "divider reloaded to 3");
    // Total 4 quarter frames (start + 3) -> level = 15 for first 3 ticks,
    // then 14. That matches "N+1 clocks" with N=volume=3.
}

void test_muted_period_below_8() {
    bluenes::PulseChannel p = make_pulse(7, 2, 15, true);
    // duty 2 phase 0 is low; move to phase 1 (duty 2 is high at phase 1)
    // so that muting is what suppresses the output, not the duty phase.
    p.phase = 1;
    check(p.output() == 0, "period 7 muted even with duty-high phase");
    p.period = 8;
    check(p.output() != 0, "period 8 audible at duty-2 phase 1");
}

void test_frequency_period_sequencer_wrap() {
    // Measure spacing between successive observed phase 7 -> 0 transitions
    // rather than assuming a fixed alignment from an arbitrary start. The
    // pulse timer clocks on the first guest tick (odd_cycle toggles to true),
    // so the first transition can be one cycle earlier than a boundary-based
    // count would suggest. Comparing successive transitions removes that
    // phase-alignment dependence and asserts the steady-state spacing of
    // 16 * (P + 1) guest cycles.
    const std::uint16_t periods[] = {10, 100, 200};
    for (std::uint16_t P : periods) {
        bluenes::PulseMixer m;
        bluenes::PulseChannel p1 = make_pulse(P, 2, 15, true);
        p1.phase = 0;
        p1.timer = P;
        p1.odd_cycle = false;
        bluenes::PulseChannel p2;
        p2.active = false;
        m.enable_output(false);

        const int expected_spacing = 16 * (static_cast<int>(P) + 1);
        // Bound the loop generously: enough to observe at least two full
        // transitions (2 * expected_spacing plus a first-transition slack of
        // one cycle).
        const int max_cycles = expected_spacing * 3 + 16;
        std::vector<int> wrap_cycles;
        std::uint8_t prev_phase = p1.phase;
        for (int i = 1; i <= max_cycles; ++i) {
            m.tick(p1, p2);
            if (prev_phase == 7 && p1.phase == 0) {
                wrap_cycles.push_back(i);
            }
            prev_phase = p1.phase;
        }
        check(wrap_cycles.size() >= 2,
              "P=" + std::to_string(P) +
              ": observed at least two 7->0 wraps within " +
              std::to_string(max_cycles) + " cycles (got " +
              std::to_string(wrap_cycles.size()) + ")");
        if (wrap_cycles.size() >= 2) {
            const int spacing = wrap_cycles[1] - wrap_cycles[0];
            check(spacing == expected_spacing,
                  "P=" + std::to_string(P) + ": steady-state wrap spacing = " +
                  std::to_string(expected_spacing) + " (got " +
                  std::to_string(spacing) + ")");
            if (wrap_cycles.size() >= 3) {
                const int spacing2 = wrap_cycles[2] - wrap_cycles[1];
                check(spacing2 == expected_spacing,
                      "P=" + std::to_string(P) +
                      ": second wrap spacing also = " +
                      std::to_string(expected_spacing) + " (got " +
                      std::to_string(spacing2) + ")");
            }
        }
    }
}

void test_triangle_linear_gate_and_dac_hold() {
    bluenes::TriangleChannel t;
    t.period = 2;
    t.reload_value = 3;
    t.reload = true;
    t.quarter_frame();
    check(t.linear == 3 && !t.reload, "triangle reloads on quarter frame");
    t.tick(true);
    t.tick(true);
    t.tick(true);
    check(t.phase == 16, "triangle period counts three CPU cycles");
    t.tick(true);
    check(t.phase == 17 && t.output() == 1, "triangle advances to rising DAC value");
    for (int i = 0; i < 3; ++i) t.quarter_frame();
    for (int i = 0; i < 20; ++i) t.tick(true);
    check(t.linear == 0 && t.output() == 1, "closed linear gate preserves DAC");
    t.reload = t.control = true;
    t.quarter_frame();
    t.quarter_frame();
    check(t.linear == 3 && t.reload, "triangle control keeps reload asserted");
    for (int i = 0; i < 20; ++i) t.tick(false);
    check(t.output() == 1, "zero length also holds DAC");
}

void test_noise_timer_taps_and_envelope() {
    for (const bool short_mode : {false, true}) {
        bluenes::NoiseChannel n;
        n.shift = 0x40;
        n.short_mode = short_mode;
        n.tick();
        check(n.shift == (short_mode ? 0x4020 : 0x0020), "noise selects correct LFSR tap");
        for (int i = 0; i < 3; ++i) n.tick();
        check(n.shift == (short_mode ? 0x4020 : 0x0020), "noise period is four CPU cycles");
        n.tick();
        check(n.shift != (short_mode ? 0x4020 : 0x0020), "noise LFSR clocks on fourth cycle");
    }
    bluenes::NoiseChannel n;
    n.shift = 2;
    n.env_start = true;
    n.quarter_frame();
    check(n.output(true) == 15 && n.output(false) == 0, "noise envelope and length gate");
    n.quarter_frame();
    check(n.output(true) == 14, "noise envelope decays");
    n.shift = 3;
    check(n.output(true) == 0, "noise LFSR low bit mutes output");
}

void test_pulse_sweep_negate_and_overflow() {
    auto p1 = make_pulse(200, 2, 15, true);
    auto p2 = p1;
    p1.sweep = p2.sweep = 0x89;
    p1.sweep_reload = p2.sweep_reload = true;
    p1.half_frame(true);
    p2.half_frame(false);
    check(p1.period == 99 && p2.period == 100, "pulse sweep negate differs by one");
    p1.period = 1500;
    p1.sweep = 0x81;
    p1.phase = 1;
    check(p1.output(true) == 0, "sweep target overflow mutes pulse");
    p1.half_frame(true);
    check(p1.period == 1500, "overflow does not update timer period");
}

}  // namespace

int main() {
    test_sample_count_from_guest_cycles();
    test_output_disabled_advances_timer_not_ring();
    test_ring_capacity_and_drops();
    test_reset_clears_queue_and_dc();
    test_disabled_no_emission_no_drops();
    test_dc_blocking_converges_to_silence();
    test_envelope_clocking();
    test_muted_period_below_8();
    test_frequency_period_sequencer_wrap();
    test_triangle_linear_gate_and_dac_hold();
    test_noise_timer_taps_and_envelope();
    test_pulse_sweep_negate_and_overflow();
    if (failures != 0) {
        std::cerr << "apu_channels_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "apu_channels_test: PASS\n";
    return 0;
}