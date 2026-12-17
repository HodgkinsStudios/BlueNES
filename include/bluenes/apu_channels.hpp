#ifndef BLUENES_APU_CHANNELS_HPP
#define BLUENES_APU_CHANNELS_HPP

#include <cstdint>

namespace bluenes {

// Guest-clock NES pulse channels.
// Pure C++17, no SDL, no allocation in the per-cycle path.
//
// Supported:
//   - 11-bit timer and sequencer (phase 0..7 within a duty cycle)
//   - 4 duty sequences
//   - real pulse envelope: start flag, decay level, divider, period, loop
//   - envelope clocking on the frame counter's quarter-frame events
//   - bipolar output with DC blocking (single-pole high-pass)
//
// Not supported (and not claimed):
//   - DMC (not part of the waveform channels below)
//   - band-limiting filter (raw per-sample values are emitted)
//
// Length gating is external: the caller sets `active` from the shared
// length-counter state (Apu::len_[n] != 0). This module does not own length.
struct PulseChannel {
    // $4000/$4004 control.
    std::uint8_t duty = 0;          // bits 7-6
    bool length_halt = false;       // bit 5
    bool const_volume = false;      // bit 4
    std::uint8_t volume = 0;        // bits 3-0 (envelope period when not constant)

    // Envelope state.
    std::uint8_t env_level = 0;
    std::uint8_t env_divider = 0;
    bool env_start = false;         // set by $4003/$4007 write
    bool env_loop = false;          // mirrors length_halt

    // Oscillator.
    std::uint16_t period = 0;       // 11-bit timer reload value
    std::uint16_t timer = 0;        // down-counter; clocks every 2 CPU cycles
    std::uint8_t phase = 0;         // 0..7 within duty sequence
    bool odd_cycle = false;         // half-rate divider: only advance on every 2nd CPU cycle

    // External length gate (set by the owner).
    bool active = false;

    std::uint8_t sweep = 0;
    std::uint8_t sweep_divider = 0;
    bool sweep_reload = false;

    int sweep_target(bool first_channel) const;
    void half_frame(bool first_channel);
    std::int16_t output(bool first_channel = false) const;
};

struct TriangleChannel {
    std::uint16_t period = 0;
    std::uint16_t timer = 0;
    std::uint8_t reload_value = 0;
    std::uint8_t linear = 0;
    std::uint8_t phase = 15;   // Initial DAC level is zero.
    bool control = false;
    bool reload = false;

    void tick(bool length_active);
    void quarter_frame();
    std::uint8_t output() const;
};

struct NoiseChannel {
    std::uint16_t timer = 0;
    std::uint16_t shift = 1;
    std::uint8_t rate = 0;
    std::uint8_t volume = 0;
    std::uint8_t env_level = 0;
    std::uint8_t env_divider = 0;
    bool short_mode = false;
    bool length_halt = false;
    bool const_volume = false;
    bool env_start = false;

    void tick();
    void quarter_frame();
    std::uint8_t output(bool length_active) const;
};

// Mixer with a fixed integer sample accumulator and a bounded ring.
// Sample rate is fixed at 48000 Hz; guest rate is 1789773 Hz (NTSC).
class PulseMixer {
public:
    static constexpr int kSampleRate = 48000;
    static constexpr std::int64_t kCpuHz = 1789773;
    static constexpr int kRingCapacity = 4096;

    PulseMixer();

    void reset();
    void enable_output(bool on);
    bool output_enabled() const;

    // Called once per CPU cycle by Apu::tick(); advances per-cycle channel
    // state and the sample accumulator. Never allocates.
    void tick(PulseChannel& p1, PulseChannel& p2,
              std::uint8_t triangle = 0, std::uint8_t noise = 0);

    // Non-allocating drain into `out` (caller-owned buffer, capacity
    // `max_samples`). Returns the number of samples written; may be less
    // than max_samples if the ring does not yet hold enough. Dropped
    // samples due to a full ring are counted in `dropped()`.
    int drain(std::int16_t* out, int max_samples);

    // Quarter-frame clock: advance envelope for both channels.
    void quarter_frame(PulseChannel& p1, PulseChannel& p2);

    std::uint64_t dropped() const;

private:
    // Sample accumulator: guest cycles * kSampleRate, reduced by kCpuHz per
    // emitted sample. Leftover fractional state is preserved.
    std::int64_t phase_ = 0;

    // Ring buffer of emitted samples (fixed size).
    std::int16_t ring_[kRingCapacity] = {};
    int ring_head_ = 0;
    int ring_tail_ = 0;
    int ring_count_ = 0;

    std::uint64_t dropped_ = 0;
    bool output_enabled_ = false;

    // DC-blocking filters per channel (single-pole high-pass at ~20 Hz).
    // Fixed-point state: y[n] = x[n] - x[n-1] + (1 - alpha) * y[n-1].
    std::int32_t dc_x1_ = 0;
    std::int32_t dc_y1_ = 0;
    // alpha ~ 20 Hz / (48000 Hz) * 2*pi ≈ 0.0026; use fixed-point 1/256 ≈ 0.004.
    static constexpr std::int32_t kDcShift = 8;   // 1 - 1/256 = 255/256 decay
    std::int32_t dc_block(std::int32_t x);

    void emit(std::int16_t s);
};

}  // namespace bluenes

#endif  // BLUENES_APU_CHANNELS_HPP