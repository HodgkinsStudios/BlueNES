#include "bluenes/apu_channels.hpp"

namespace bluenes {

namespace {

// 4 duty sequences, 8 steps each.
constexpr std::uint8_t kDuty[4][8] = {
    {0, 1, 0, 0, 0, 0, 0, 0},
    {0, 1, 1, 0, 0, 0, 0, 0},
    {0, 1, 1, 1, 1, 0, 0, 0},
    {1, 0, 0, 1, 1, 1, 1, 1},
};

// Per-channel raw amplitude at level 15, before DC blocking and clamping.
// Chosen so a single channel at max level plus a second at max level stays
// within int16 without clipping and is audible (roughly -12 dBFS for one
// channel). One pulse channel at level 15 -> 4096, two pulse channels at
// max -> 8192 total (well below 32767).
constexpr std::uint16_t kNoisePeriods[16] = {
    4, 8, 16, 32, 64, 96, 128, 160, 202, 254, 380, 508, 762, 1016, 2034, 4068
};

constexpr std::int32_t kChannelScale = 273;  // level 15 * 273 = 4095

}  // namespace

int PulseChannel::sweep_target(bool first_channel) const {
    const int delta = period >> (sweep & 7u);
    return (sweep & 8u) ? int(period) - delta - (first_channel ? 1 : 0)
                       : int(period) + delta;
}

void PulseChannel::half_frame(bool first_channel) {
    const int target = sweep_target(first_channel);
    if (sweep_divider == 0 && (sweep & 0x80u) && (sweep & 7u) &&
        period >= 8 && target >= 0 && target <= 0x7FF) {
        period = static_cast<std::uint16_t>(target);
    }
    if (sweep_divider == 0 || sweep_reload) {
        sweep_divider = (sweep >> 4) & 7u;
        sweep_reload = false;
    } else {
        --sweep_divider;
    }
}

void TriangleChannel::tick(bool length_active) {
    if (timer != 0) {
        --timer;
    } else {
        timer = period;
        if (length_active && linear != 0) phase = (phase + 1u) & 31u;
    }
}

void TriangleChannel::quarter_frame() {
    if (reload) linear = reload_value;
    else if (linear != 0) --linear;
    if (!control) reload = false;
}

std::uint8_t TriangleChannel::output() const {
    return phase < 16 ? 15u - phase : phase - 16u;
}

void NoiseChannel::tick() {
    if (timer != 0) {
        --timer;
    } else {
        timer = kNoisePeriods[rate] - 1u;
        const unsigned tap = short_mode ? 6u : 1u;
        const unsigned feedback = (shift ^ (shift >> tap)) & 1u;
        shift = static_cast<std::uint16_t>((shift >> 1) | (feedback << 14));
    }
}

void NoiseChannel::quarter_frame() {
    if (env_start) {
        env_start = false;
        env_level = 15;
        env_divider = volume;
    } else if (env_divider == 0) {
        env_divider = volume;
        if (env_level != 0) --env_level;
        else if (length_halt) env_level = 15;
    } else {
        --env_divider;
    }
}

std::uint8_t NoiseChannel::output(bool length_active) const {
    return length_active && !(shift & 1u) ? (const_volume ? volume : env_level) : 0u;
}

std::int16_t PulseChannel::output(bool first_channel) const {
    if (!active) return 0;
    if (period < 8 || sweep_target(first_channel) > 0x7FF) return 0;
    if (kDuty[duty & 3u][phase & 7u] == 0) return 0;
    const std::uint8_t level = const_volume ? volume : env_level;
    if (level == 0) return 0;
    return static_cast<std::int16_t>(level * kChannelScale);
}

PulseMixer::PulseMixer() = default;

void PulseMixer::reset() {
    phase_ = 0;
    ring_head_ = 0;
    ring_tail_ = 0;
    ring_count_ = 0;
    dropped_ = 0;
    dc_x1_ = 0;
    dc_y1_ = 0;
}

void PulseMixer::enable_output(bool on) {
    if (output_enabled_ == on) {
        // Idempotent enable/disable: no state change, no filter reset.
        return;
    }
    output_enabled_ = on;
    if (!on) {
        ring_head_ = 0;
        ring_tail_ = 0;
        ring_count_ = 0;
        phase_ = 0;
        dc_x1_ = 0;
        dc_y1_ = 0;
    }
    // Enabling (off -> on): do NOT reset DC history. The filter state is a
    // function of the previously emitted samples; resetting it on an
    // idempotent enable would clear it every time the GUI polls
    // enable_audio(is_open()) on each ROM load.
}

bool PulseMixer::output_enabled() const { return output_enabled_; }

std::uint64_t PulseMixer::dropped() const { return dropped_; }

std::int32_t PulseMixer::dc_block(std::int32_t x) {
    // y[n] = x[n] - x[n-1] + (1 - 1/2^k) * y[n-1]
    const std::int32_t y = x - dc_x1_ + dc_y1_ - (dc_y1_ >> kDcShift);
    dc_x1_ = x;
    dc_y1_ = y;
    return y;
}

void PulseMixer::emit(std::int16_t s) {
    if (ring_count_ >= kRingCapacity) {
        ++dropped_;
        return;
    }
    ring_[ring_head_] = s;
    ring_head_ = (ring_head_ + 1) % kRingCapacity;
    ++ring_count_;
}

void PulseMixer::tick(PulseChannel& p1, PulseChannel& p2,
                      std::uint8_t triangle, std::uint8_t noise) {
    // Pulse timers clock every second CPU cycle (half-rate divider per
    // channel, independent phases). This always advances: guest state must
    // progress even when PCM output is disabled.
    p1.odd_cycle = !p1.odd_cycle;
    if (p1.odd_cycle) {
        if (p1.timer == 0) {
            p1.timer = p1.period;
            p1.phase = static_cast<std::uint8_t>((p1.phase + 1u) & 0x07u);
        } else {
            --p1.timer;
        }
    }
    p2.odd_cycle = !p2.odd_cycle;
    if (p2.odd_cycle) {
        if (p2.timer == 0) {
            p2.timer = p2.period;
            p2.phase = static_cast<std::uint8_t>((p2.phase + 1u) & 0x07u);
        } else {
            --p2.timer;
        }
    }

    // PCM path is gated on output_enabled_. When disabled, no accumulator
    // update, no DC-blocker update, no sample emission, no ring writes, no
    // dropped-sample counting.
    if (!output_enabled_) return;

    phase_ += kSampleRate;
    if (phase_ >= kCpuHz) {
        phase_ -= kCpuHz;
        const std::int32_t sum =
            static_cast<std::int32_t>(p1.output(true)) +
            static_cast<std::int32_t>(p2.output(false)) +
            // Approximate relative NES mixer weights, in the existing PCM scale.
            static_cast<std::int32_t>(triangle) * 310 +
            static_cast<std::int32_t>(noise) * 200;
        const std::int32_t blocked = dc_block(sum);
        std::int32_t clamped = blocked;
        if (clamped > 32767) clamped = 32767;
        if (clamped < -32768) clamped = -32768;
        emit(static_cast<std::int16_t>(clamped));
    }
}

void PulseMixer::quarter_frame(PulseChannel& p1, PulseChannel& p2) {
    auto clock_env = [](PulseChannel& c) {
        if (c.env_start) {
            c.env_start = false;
            c.env_level = 15;
            c.env_divider = c.volume;  // N+1 clocks: divider reaches 0 after N+1 quarter frames
            return;
        }
        if (c.env_divider == 0) {
            c.env_divider = c.volume;  // reload with programmed period
            if (c.env_level > 0) {
                --c.env_level;
            } else if (c.env_loop) {
                c.env_level = 15;
            }
        } else {
            --c.env_divider;
        }
    };
    clock_env(p1);
    clock_env(p2);
}

int PulseMixer::drain(std::int16_t* out, int max_samples) {
    if (out == nullptr || !output_enabled_ || max_samples <= 0) return 0;
    int n = 0;
    while (n < max_samples && ring_count_ > 0) {
        out[n++] = ring_[ring_tail_];
        ring_tail_ = (ring_tail_ + 1) % kRingCapacity;
        --ring_count_;
    }
    return n;
}

}  // namespace bluenes