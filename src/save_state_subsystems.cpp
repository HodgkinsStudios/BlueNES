#include "bluenes/save_state_io.hpp"
#include "bluenes/cpu.hpp"
#include "bluenes/controller.hpp"
#include "bluenes/dma.hpp"
#include "bluenes/bus.hpp"
#include "bluenes/core.hpp"

#include <string>

namespace bluenes {

namespace {

constexpr std::size_t kMaxHaltDetail = 64;

bool write_bool(ByteWriter& w, bool v) {
    w.u8(v ? 1 : 0);
    return true;
}
bool read_bool(ByteReader& r, bool& out, std::string* err, const char* what) {
    const std::uint8_t b = r.u8();
    if (!r.ok() || b > 1) {
        if (err) *err = std::string("bad bool for ") + what;
        return false;
    }
    out = (b != 0);
    return true;
}

}  // namespace

// --- Cpu -------------------------------------------------------------------

bool Cpu::serialize(ByteWriter& w) const {
    w.u8(r_.a); w.u8(r_.x); w.u8(r_.y); w.u8(r_.s); w.u8(r_.p);
    w.u16(r_.pc);
    w.u64(cycles_);
    std::uint8_t flags = 0;
    if (nmi_line_)    flags |= 0x01;
    if (irq_line_)    flags |= 0x02;
    if (nmi_prev_)    flags |= 0x04;
    if (nmi_pending_) flags |= 0x08;
    if (halted_)      flags |= 0x10;
    w.u8(flags);
    w.u8(static_cast<std::uint8_t>(halt_reason_));
    const std::size_t n = halt_detail_.size();
    if (n > kMaxHaltDetail) {
        // Serialize cannot encode an oversized detail; caller should not
        // have one, but if it does, write the truncated length so the load
        // side rejects. This path is a defensive marker, not a normal one.
        w.u8(static_cast<std::uint8_t>(kMaxHaltDetail + 1));
        return false;
    }
    w.u8(static_cast<std::uint8_t>(n));
    if (n) w.bytes(halt_detail_.data(), n);
    return true;
}

bool Cpu::deserialize(ByteReader& r, std::string* error) {
    Registers nr;
    nr.a = r.u8(); nr.x = r.u8(); nr.y = r.u8(); nr.s = r.u8(); nr.p = r.u8();
    nr.pc = r.u16();
    const std::uint64_t ncycles = r.u64();
    const std::uint8_t flags = r.u8();
    const std::uint8_t reason = r.u8();
    const std::uint8_t nlen = r.u8();
    if (!r.ok()) { if (error) *error = "cpu: truncated"; return false; }
    if (flags & 0xE0) { if (error) *error = "cpu: reserved flag bits set"; return false; }
    if (reason > 2) { if (error) *error = "cpu: bad halt reason"; return false; }
    if (nlen > kMaxHaltDetail) { if (error) *error = "cpu: halt detail too long"; return false; }
    std::string ndetail;
    if (nlen) {
        ndetail.resize(nlen);
        if (!r.bytes(&ndetail[0], nlen)) {
            if (error) *error = "cpu: truncated halt detail";
            return false;
        }
    }
    // All validated; commit.
    r_ = nr;
    cycles_ = ncycles;
    nmi_line_    = (flags & 0x01) != 0;
    irq_line_    = (flags & 0x02) != 0;
    nmi_prev_    = (flags & 0x04) != 0;
    nmi_pending_ = (flags & 0x08) != 0;
    halted_      = (flags & 0x10) != 0;
    halt_reason_ = static_cast<Halt>(reason);
    halt_detail_ = std::move(ndetail);
    // read_, write_, rmw_second_write_callback_ intentionally not touched.
    return true;
}

// --- Controller -------------------------------------------------------------

bool Controller::serialize(ByteWriter& w) const {
    w.u8(buttons_);
    w.u8(shift_);
    w.u8(strobe_ ? 1 : 0);
    w.i32(reads_remaining_);
    return true;
}

bool Controller::deserialize(ByteReader& r, std::string* error) {
    const std::uint8_t btn = r.u8();
    const std::uint8_t sh = r.u8();
    bool stb = false;
    if (!read_bool(r, stb, error, "controller strobe")) return false;
    const std::int32_t rr = r.i32();
    if (!r.ok()) { if (error) *error = "controller: truncated"; return false; }
    if (rr < -1 || rr > 8) { if (error) *error = "controller: reads_remaining out of range"; return false; }
    buttons_ = btn;
    shift_ = sh;
    strobe_ = stb;
    reads_remaining_ = rr;
    return true;
}

// --- Dma --------------------------------------------------------------------

bool Dma::serialize(ByteWriter& w) const {
    w.u8(active_ ? 1 : 0);
    w.u8(page_);
    w.u64(remaining_);
    w.u8(transferred_ ? 1 : 0);
    return true;
}

bool Dma::deserialize(ByteReader& r, std::string* error) {
    bool act = false;
    if (!read_bool(r, act, error, "dma active")) return false;
    const std::uint8_t pg = r.u8();
    const std::uint64_t rem = r.u64();
    bool xfer = false;
    if (!read_bool(r, xfer, error, "dma transferred")) return false;
    if (!r.ok()) { if (error) *error = "dma: truncated"; return false; }
    // Consistency guard: an active DMA has 1..514 cycles remaining and is
    // never yet transferred; a completed DMA has 0 remaining and is
    // transferred; an inactive, not-yet-run DMA has 0 remaining and is not
    // transferred. Any other combination is rejected before commit.
    if (act) {
        if (xfer) {
            if (error) *error = "dma: active DMA marked transferred";
            return false;
        }
        if (rem < 1 || rem > 514) {
            if (error) *error = "dma: active DMA remaining out of range";
            return false;
        }
    } else {
        if (rem != 0) {
            if (error) *error = "dma: inactive DMA has nonzero remaining";
            return false;
        }
        // xfer may be true (completed) or false (never started); both valid.
    }
    active_ = act;
    page_ = pg;
    remaining_ = rem;
    transferred_ = xfer;
    return true;
}

// --- Apu --------------------------------------------------------------------

bool Apu::serialize(ByteWriter& w) const {
    w.u64(cycles_);
    // AFC1 tail: frame-counter state (18 bytes after the u64: marker + 5
    // bools + 1 delay + 8 phase).
    w.u8('A'); w.u8('F'); w.u8('C'); w.u8('1');
    w.u8(active_mode5_    ? 1 : 0);
    w.u8(pending_mode5_   ? 1 : 0);
    w.u8(irq_inhibit_     ? 1 : 0);
    w.u8(frame_irq_flag_  ? 1 : 0);
    w.u8(pending_reset_   ? 1 : 0);
    w.u8(reset_delay_);
    w.u64(phase_);
    // LEN1 tail: length-counter state (10 bytes: marker + 4 counters + enable
    // + halt).
    w.u8('L'); w.u8('E'); w.u8('N'); w.u8('1');
    w.u8(len_[0]); w.u8(len_[1]); w.u8(len_[2]); w.u8(len_[3]);
    w.u8(len_enable_);
    w.u8(len_halt_);
    // ACK1 tail: deferred $4015 acknowledge pending flag (5 bytes: marker +
    // 1 bool). Total payload: 8 + 18 + 10 + 5 = 41 bytes.
    w.u8('A'); w.u8('C'); w.u8('K'); w.u8('1');
    w.u8(ack_pending_ ? 1 : 0);
    // AUD1 preserves oscillator and envelope state, not queued host audio.
    w.u8('A'); w.u8('U'); w.u8('D'); w.u8('1');
    auto pulse = [&w](const PulseChannel& z) {
        w.u8(static_cast<std::uint8_t>(z.duty | (z.length_halt ? 4 : 0) |
             (z.const_volume ? 8 : 0) | (z.env_start ? 16 : 0) |
             (z.odd_cycle ? 32 : 0) | (z.sweep_reload ? 64 : 0)));
        w.u8(z.volume); w.u8(z.env_level); w.u8(z.env_divider);
        w.u8(z.phase); w.u8(z.sweep); w.u8(z.sweep_divider);
        w.u16(z.period); w.u16(z.timer);
    };
    pulse(pulse1_); pulse(pulse2_);
    w.u8(static_cast<std::uint8_t>((triangle_.control ? 1 : 0) | (triangle_.reload ? 2 : 0)));
    w.u8(triangle_.reload_value); w.u8(triangle_.linear); w.u8(triangle_.phase);
    w.u16(triangle_.period); w.u16(triangle_.timer);
    w.u8(static_cast<std::uint8_t>((noise_.short_mode ? 1 : 0) | (noise_.length_halt ? 2 : 0) |
                                 (noise_.const_volume ? 4 : 0) | (noise_.env_start ? 8 : 0)));
    w.u8(noise_.rate); w.u8(noise_.volume); w.u8(noise_.env_level); w.u8(noise_.env_divider);
    w.u16(noise_.timer); w.u16(noise_.shift);
    return true;
}

bool Apu::deserialize(ByteReader& r, std::string* error) {
    const std::uint64_t c = r.u64();
    if (!r.ok()) { if (error) *error = "apu: truncated"; return false; }
    // Accepted payload sizes after the u64 cycles_ word:
    //   0  bytes -> 8-byte legacy (cycles only)
    //   18 bytes -> 26-byte (AFC1 only)
    //   28 bytes -> 36-byte (AFC1 + LEN1)
    //   33 bytes -> 41-byte (AFC1 + LEN1 + ACK1)
    //   76 bytes -> 84-byte (previous tails plus AUD1)
    // Any other extent is rejected before commit.
    const std::size_t ext = r.remaining();
    if (ext != 0 && ext != 18 && ext != 28 && ext != 33 && ext != 76) {
        if (error) *error = "apu: malformed tail extent";
        return false;
    }
    // Scratch locals; commit only after all checks pass.
    bool n_active_mode5 = false;
    bool n_pending_mode5 = false;
    bool n_irq_inhibit = false;
    bool n_frame_irq_flag = false;
    bool n_pending_reset = false;
    std::uint8_t n_delay = 0;
    std::uint64_t n_phase = 0;
    std::uint8_t n_len[4] = {0, 0, 0, 0};
    std::uint8_t n_en = 0;
    std::uint8_t n_halt = 0;
    bool n_ack = false;

    if (ext == 0) {
        // 8-byte legacy: leave all defaults (0/false).
    } else {
        // AFC1 (18 bytes) is always present for ext >= 18.
        const std::uint8_t m0 = r.u8();
        const std::uint8_t m1 = r.u8();
        const std::uint8_t m2 = r.u8();
        const std::uint8_t m3 = r.u8();
        const std::uint8_t b_am5   = r.u8();
        const std::uint8_t b_pm5   = r.u8();
        const std::uint8_t b_inh   = r.u8();
        const std::uint8_t b_flag  = r.u8();
        const std::uint8_t b_pres  = r.u8();
        const std::uint8_t b_delay = r.u8();
        const std::uint64_t c_phase = r.u64();
        if (!r.ok()) { if (error) *error = "apu: truncated AFC1 tail"; return false; }
        if (m0 != 'A' || m1 != 'F' || m2 != 'C' || m3 != '1') {
            if (error) *error = "apu: bad AFC1 marker";
            return false;
        }
        if (b_am5 > 1 || b_pm5 > 1 || b_inh > 1 || b_flag > 1 || b_pres > 1) {
            if (error) *error = "apu: AFC1 boolean not 0/1";
            return false;
        }
        if (b_delay > 4) {
            if (error) *error = "apu: AFC1 reset delay out of range";
            return false;
        }
        const std::uint64_t end = b_am5 ? 37282u : 29830u;
        if (c_phase >= end) {
            if (error) *error = "apu: AFC1 phase beyond end-of-sequence";
            return false;
        }
        n_active_mode5 = (b_am5 != 0);
        n_pending_mode5 = (b_pm5 != 0);
        n_irq_inhibit = (b_inh != 0);
        n_frame_irq_flag = (b_flag != 0);
        n_pending_reset = (b_pres != 0);
        n_delay = b_delay;
        n_phase = c_phase;

        // LEN1 (10 bytes) is present when ext is 28 or 33; absent when ext
        // is 18.
        if (ext >= 28) {
            const std::uint8_t l0 = r.u8();
            const std::uint8_t l1 = r.u8();
            const std::uint8_t l2 = r.u8();
            const std::uint8_t l3 = r.u8();
            if (!r.ok()) { if (error) *error = "apu: truncated LEN1 marker"; return false; }
            if (l0 != 'L' || l1 != 'E' || l2 != 'N' || l3 != '1') {
                if (error) *error = "apu: bad LEN1 marker";
                return false;
            }
            n_len[0] = r.u8();
            n_len[1] = r.u8();
            n_len[2] = r.u8();
            n_len[3] = r.u8();
            n_en   = r.u8();
            n_halt = r.u8();
            if (!r.ok()) { if (error) *error = "apu: truncated LEN1 body"; return false; }
            if ((n_en & 0xF0) != 0 || (n_halt & 0xF0) != 0) {
                if (error) *error = "apu: LEN1 enable/halt high bits set";
                return false;
            }
            for (int i = 0; i < 4; ++i) {
                if ((n_en & (1u << i)) == 0 && n_len[i] != 0) {
                    if (error) *error = "apu: LEN1 disabled channel nonzero count";
                    return false;
                }
            }
        }

        // ACK1 (5 bytes) is present when ext is 33.
        if (ext >= 33) {
            const std::uint8_t a0 = r.u8();
            const std::uint8_t a1 = r.u8();
            const std::uint8_t a2 = r.u8();
            const std::uint8_t a3 = r.u8();
            const std::uint8_t b_ack = r.u8();
            if (!r.ok()) { if (error) *error = "apu: truncated ACK1 tail"; return false; }
            if (a0 != 'A' || a1 != 'C' || a2 != 'K' || a3 != '1') {
                if (error) *error = "apu: bad ACK1 marker";
                return false;
            }
            if (b_ack > 1) {
                if (error) *error = "apu: ACK1 bool not 0/1";
                return false;
            }
            n_ack = (b_ack != 0);
        }
    }

    PulseChannel p1, p2;
    TriangleChannel tr;
    NoiseChannel no;
    if (ext == 76) {
        const auto a = r.u8(), u = r.u8(), d = r.u8(), v = r.u8();
        auto fail_audio = [error] {
            if (error) *error = "apu: invalid AUD1 waveform state";
            return false;
        };
        if (a != 'A' || u != 'U' || d != 'D' || v != '1') return fail_audio();
        auto read_pulse = [&r](PulseChannel& z) {
            const auto flags = r.u8();
            z.duty = flags & 3u;
            z.length_halt = z.env_loop = (flags & 4u) != 0;
            z.const_volume = (flags & 8u) != 0;
            z.env_start = (flags & 16u) != 0;
            z.odd_cycle = (flags & 32u) != 0;
            z.sweep_reload = (flags & 64u) != 0;
            z.volume = r.u8(); z.env_level = r.u8(); z.env_divider = r.u8();
            z.phase = r.u8(); z.sweep = r.u8(); z.sweep_divider = r.u8();
            z.period = r.u16(); z.timer = r.u16();
            return r.ok() && !(flags & 0x80u) && z.volume <= 15 &&
                   z.env_level <= 15 && z.env_divider <= 15 && z.phase <= 7 &&
                   z.sweep_divider <= 7 && z.period <= 2047 && z.timer <= 2047;
        };
        if (!read_pulse(p1) || !read_pulse(p2)) return fail_audio();
        const auto tf = r.u8();
        tr.control = (tf & 1u) != 0;
        tr.reload = (tf & 2u) != 0;
        tr.reload_value = r.u8(); tr.linear = r.u8(); tr.phase = r.u8();
        tr.period = r.u16(); tr.timer = r.u16();
        const auto nf = r.u8();
        no.short_mode = (nf & 1u) != 0;
        no.length_halt = (nf & 2u) != 0;
        no.const_volume = (nf & 4u) != 0;
        no.env_start = (nf & 8u) != 0;
        no.rate = r.u8(); no.volume = r.u8(); no.env_level = r.u8(); no.env_divider = r.u8();
        no.timer = r.u16(); no.shift = r.u16();
        if (!r.ok() || tf > 3 || tr.reload_value > 127 || tr.linear > 127 ||
            tr.phase > 31 || tr.period > 2047 || tr.timer > 2047 ||
            nf > 15 || no.rate > 15 || no.volume > 15 || no.env_level > 15 ||
            no.env_divider > 15 || no.timer > 4067 || no.shift == 0 || no.shift >= 0x8000) {
            return fail_audio();
        }
    }

    if (r.remaining() != 0) {
        if (error) *error = "apu: trailing bytes after tail";
        return false;
    }

    // Commit only after full validation. Legacy loads (ext 0/18/28) leave
    // ack_pending_ false.
    cycles_ = c;
    active_mode5_ = n_active_mode5;
    pending_mode5_ = n_pending_mode5;
    irq_inhibit_ = n_irq_inhibit;
    frame_irq_flag_ = n_frame_irq_flag;
    pending_reset_ = n_pending_reset;
    reset_delay_ = n_delay;
    phase_ = n_phase;
    for (int i = 0; i < 4; ++i) len_[i] = n_len[i];
    len_enable_ = n_en;
    len_halt_ = n_halt;
    ack_pending_ = n_ack;
    pulse1_ = p1; pulse2_ = p2;
    triangle_ = tr; noise_ = no;
    mixer_.reset();
    return true;
}

// --- Bus --------------------------------------------------------------------

bool Bus::serialize(ByteWriter& w) const {
    // Payload: 2048-byte RAM, then a 5-byte tagged tail (open-bus latch).
    // Legacy 2048-byte payloads (no tail) are accepted on load with
    // latch default 0.
    w.bytes(ram_, sizeof(ram_));
    w.u8('O'); w.u8('B'); w.u8('U'); w.u8('S');
    w.u8(open_bus_);
    return true;
}

bool Bus::deserialize(ByteReader& r, std::string* error) {
    // Decode into scratch first; commit only after every check passes.
    std::uint8_t nram[sizeof(ram_)] = {};
    if (!r.bytes(nram, sizeof(nram))) {
        if (error) *error = "bus: truncated ram";
        return false;
    }
    std::uint8_t nlatch = 0;
    const std::size_t tail = r.remaining();
    if (tail == 0) {
        // Legacy exact payload: latch defaults to 0.
        nlatch = 0;
    } else if (tail == 5) {
        const std::uint8_t m0 = r.u8();
        const std::uint8_t m1 = r.u8();
        const std::uint8_t m2 = r.u8();
        const std::uint8_t m3 = r.u8();
        const std::uint8_t v = r.u8();
        if (!r.ok()) { if (error) *error = "bus: truncated OBUS tail"; return false; }
        if (m0 != 'O' || m1 != 'B' || m2 != 'U' || m3 != 'S') {
            if (error) *error = "bus: bad OBUS marker";
            return false;
        }
        nlatch = v;
    } else {
        if (error) *error = "bus: malformed tail extent";
        return false;
    }
    if (r.remaining() != 0) {
        if (error) *error = "bus: trailing bytes after tail";
        return false;
    }
    for (std::size_t i = 0; i < sizeof(ram_); ++i) ram_[i] = nram[i];
    open_bus_ = nlatch;
    return true;
}

}  // namespace bluenes