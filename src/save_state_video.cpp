#include "bluenes/save_state_io.hpp"
#include "bluenes/oam.hpp"
#include "bluenes/framebuffer.hpp"
#include "bluenes/ppu.hpp"

#include <cstring>
#include <string>
#include <vector>

namespace bluenes {

namespace {

constexpr std::uint64_t kDotsPerFrame = 89342;
constexpr std::size_t kFbBytes = static_cast<std::size_t>(Framebuffer::kWidth) *
                                 Framebuffer::kHeight * 3u;

bool read_u16_flag_bits_ok(ByteReader& r, std::uint8_t& flags, std::string* error,
                           const char* what, std::uint8_t reserved_mask) {
    flags = r.u8();
    if (!r.ok()) { if (error) *error = std::string(what) + ": truncated flags"; return false; }
    if (flags & reserved_mask) {
        if (error) *error = std::string(what) + ": reserved flag bits set";
        return false;
    }
    return true;
}

}  // namespace

// --- Oam --------------------------------------------------------------------

bool Oam::serialize(ByteWriter& w) const {
    w.bytes(ram_, sizeof(ram_));
    w.u8(addr_);
    return true;
}

bool Oam::deserialize(ByteReader& r, std::string* error) {
    std::uint8_t nram[sizeof(ram_)];
    if (!r.bytes(nram, sizeof(nram))) {
        if (error) *error = "oam: truncated ram";
        return false;
    }
    const std::uint8_t naddr = r.u8();
    if (!r.ok()) { if (error) *error = "oam: truncated addr"; return false; }
    std::memcpy(ram_, nram, sizeof(ram_));
    addr_ = naddr;
    return true;
}

// --- Framebuffer ------------------------------------------------------------

bool Framebuffer::serialize(ByteWriter& w) const {
    w.bytes(rgb_.data(), rgb_.size());
    return true;
}

bool Framebuffer::deserialize(ByteReader& r, std::string* error) {
    std::array<std::uint8_t, kWidth * kHeight * 3> nrgb{};
    if (!r.bytes(nrgb.data(), nrgb.size())) {
        if (error) *error = "framebuffer: truncated rgb";
        return false;
    }
    rgb_ = nrgb;
    return true;
}

// --- Ppu --------------------------------------------------------------------

bool Ppu::serialize(ByteWriter& w) const {
    w.u64(dot_);
    w.u64(frame_);
    std::uint8_t flags = 0;
    if (nmi_event_)     flags |= 0x01;
    if (latch_toggle_)  flags |= 0x02;
    w.u8(flags);
    w.u8(ctrl_);
    w.u8(mask_);
    w.u8(status_);
    w.u8(latch_);
    w.u16(v_);
    w.u16(t_);
    w.u8(read_buffer_);
    w.bytes(nametable_ram_, sizeof(nametable_ram_));
    w.bytes(palette_ram_, sizeof(palette_ram_));
    w.bytes(bg_color_low_row_, sizeof(bg_color_low_row_));
    // Nested OAM and framebuffer payloads.
    if (!oam_.serialize(w)) return false;
    if (!fb_.serialize(w))  return false;
    // IOD2 tail: 4-byte marker 'I','O','D','2' + 1 latch byte + 8 LE u32
    // remaining-dots per bit. Effective remaining is computed from the
    // current dot position and io_now_ without mutating state (serialize is
    // const). The latch byte is derived from the effective remaining so the
    // on-disk pair is always internally consistent, even if a drive occurred
    // since the last read/write advanced io_now_.
    {
        const std::uint64_t now = frame_ * 89342u + dot_;
        const std::uint64_t delta = now - io_now_;
        std::uint32_t eff[8];
        std::uint8_t derived = 0;
        for (int i = 0; i < 8; ++i) {
            std::uint32_t r = io_bit_remaining_[i];
            if (r > 0) {
                if (r > delta) r -= static_cast<std::uint32_t>(delta);
                else r = 0;
            }
            eff[i] = r;
            if (r > 0) derived |= static_cast<std::uint8_t>(1u << i);
        }
        w.u8('I'); w.u8('O'); w.u8('D'); w.u8('2');
        w.u8(derived);
        for (int i = 0; i < 8; ++i) w.u32(eff[i]);
    }
    // OAM2 tag: observational OAM bus tracker state. 4-byte marker 'O','A',
    // 'M','2' + 32 secondary bytes + 5 u8 scalars (valid,n,m,sec,latch) +
    // 1 bus byte + 1 packed flags byte (bit0 odd, bit1 cur_selected,
    // bit2 slot_open, bit3 full, bit4 exhausted, bit5 active). No native
    // bool bytes.
    {
        w.u8('O'); w.u8('A'); w.u8('M'); w.u8('2');
        w.bytes(oam2_secondary_, sizeof(oam2_secondary_));
        w.u8(oam2_valid_mask_);
        w.u8(oam2_n_);
        w.u8(oam2_m_);
        w.u8(oam2_sec_);
        w.u8(oam2_eval_latch_);
        w.u8(oam_read_bus_);
        std::uint8_t flags = 0;
        if (oam2_odd_)           flags |= 0x01;
        if (oam2_cur_selected_)  flags |= 0x02;
        if (oam2_slot_open_)     flags |= 0x04;
        if (oam2_full_)          flags |= 0x08;
        if (oam2_exhausted_)     flags |= 0x10;
        if (oam2_active_)        flags |= 0x20;
        w.u8(flags);
    }
    return true;
}


bool Ppu::deserialize(ByteReader& r, std::string* error) {
    // Decode everything into candidates first; commit only after all
    // validations pass. The cart_ reference is never touched.
    const std::uint64_t ndot = r.u64();
    const std::uint64_t nframe = r.u64();
    if (!r.ok()) { if (error) *error = "ppu: truncated dot/frame"; return false; }
    if (ndot >= kDotsPerFrame) {
        if (error) *error = "ppu: dot out of range 0..89341";
        return false;
    }
    std::uint8_t flags = 0;
    if (!read_u16_flag_bits_ok(r, flags, error, "ppu", 0xFC)) return false;
    const std::uint8_t nctrl = r.u8();
    const std::uint8_t nmask = r.u8();
    const std::uint8_t nstatus = r.u8();
    const std::uint8_t nlatch = r.u8();
    const std::uint16_t nv = r.u16();
    const std::uint16_t nt = r.u16();
    const std::uint8_t nread_buffer = r.u8();
    if (!r.ok()) { if (error) *error = "ppu: truncated registers"; return false; }
    // v_ and t_ are uint16_t on the class and the runtime writes 14..15 bits
    // into them; accept any 16-bit value the runtime could hold.
    std::uint8_t nnt[sizeof(nametable_ram_)];
    if (!r.bytes(nnt, sizeof(nnt))) { if (error) *error = "ppu: truncated nametable"; return false; }
    std::uint8_t npal[sizeof(palette_ram_)];
    if (!r.bytes(npal, sizeof(npal))) { if (error) *error = "ppu: truncated palette"; return false; }
    std::uint8_t nbg[sizeof(bg_color_low_row_)];
    if (!r.bytes(nbg, sizeof(nbg))) { if (error) *error = "ppu: truncated bg row"; return false; }
    // Nested OAM: decode into a scratch Oam before committing.
    Oam noam;
    if (!noam.deserialize(r, error)) return false;
    // Nested framebuffer.
    Framebuffer nfb;
    if (!nfb.deserialize(r, error)) return false;

    // Optional tagged tail, EXACT shapes only:
    //   0  bytes           legacy: latch 0, remaining 0, tracker neutral
    //   5  bytes  IOLT+1   legacy: latch + full fresh hold for set bits
    //   37 bytes  IOD2+1+32 per-bit remaining, exact
    //   80 bytes  IOD2+OAM2 (37 + 43): per-bit ages AND tracker state
    // No other extent, no unordered/duplicated tags, no OAM2 standalone.
    // Validation is exact; commit happens only after every check passes.
    std::uint8_t nio_latch = 0;
    std::uint32_t nio_remaining[8] = {0,0,0,0,0,0,0,0};
    std::uint8_t noam2_secondary[32] = {0};
    std::uint8_t noam2_valid = 0;
    std::uint8_t noam2_n = 0;
    std::uint8_t noam2_m = 0;
    std::uint8_t noam2_sec = 0;
    std::uint8_t noam2_latch = 0;
    std::uint8_t noam2_bus = 0;
    std::uint8_t noam2_flags = 0;
    bool have_tracker = false;
    const std::size_t tail_len = r.remaining();
    if (tail_len == 0) {
        // legacy neutral: latch 0, remaining 0, tracker neutral
    } else if (tail_len == 5) {
        const std::uint8_t m0 = r.u8();
        const std::uint8_t m1 = r.u8();
        const std::uint8_t m2 = r.u8();
        const std::uint8_t m3 = r.u8();
        const std::uint8_t latch = r.u8();
        if (!r.ok()) { if (error) *error = "ppu: truncated IOLT tail"; return false; }
        if (m0 != 'I' || m1 != 'O' || m2 != 'L' || m3 != 'T') {
            if (error) *error = "ppu: bad IOLT marker";
            return false;
        }
        nio_latch = latch;
        for (int i = 0; i < 8; ++i) {
            nio_remaining[i] = (latch & (1u << i)) ? kIoLatchHoldDots : 0u;
        }
    } else if (tail_len == 37) {
        const std::uint8_t m0 = r.u8();
        const std::uint8_t m1 = r.u8();
        const std::uint8_t m2 = r.u8();
        const std::uint8_t m3 = r.u8();
        const std::uint8_t latch = r.u8();
        if (!r.ok()) { if (error) *error = "ppu: truncated IOD2 tail"; return false; }
        if (m0 != 'I' || m1 != 'O' || m2 != 'D' || m3 != '2') {
            if (error) *error = "ppu: bad IOD2 marker";
            return false;
        }
        for (int i = 0; i < 8; ++i) nio_remaining[i] = r.u32();
        if (!r.ok()) { if (error) *error = "ppu: truncated IOD2 remaining"; return false; }
        nio_latch = latch;
        for (int i = 0; i < 8; ++i) {
            if (nio_remaining[i] > kIoLatchHoldDots) {
                if (error) *error = "ppu: IOD2 remaining exceeds hold";
                return false;
            }
            const bool bit_set = (nio_latch & (1u << i)) != 0;
            const bool rem_nonzero = nio_remaining[i] > 0;
            if (bit_set != rem_nonzero) {
                if (error) *error = "ppu: IOD2 latch/remaining disagree";
                return false;
            }
        }
    } else if (tail_len == 80) {
        // IOD2 (37) followed by OAM2 (43).
        const std::uint8_t m0 = r.u8();
        const std::uint8_t m1 = r.u8();
        const std::uint8_t m2 = r.u8();
        const std::uint8_t m3 = r.u8();
        const std::uint8_t latch = r.u8();
        if (!r.ok()) { if (error) *error = "ppu: truncated IOD2 tail"; return false; }
        if (m0 != 'I' || m1 != 'O' || m2 != 'D' || m3 != '2') {
            if (error) *error = "ppu: bad IOD2 marker";
            return false;
        }
        for (int i = 0; i < 8; ++i) nio_remaining[i] = r.u32();
        if (!r.ok()) { if (error) *error = "ppu: truncated IOD2 remaining"; return false; }
        nio_latch = latch;
        for (int i = 0; i < 8; ++i) {
            if (nio_remaining[i] > kIoLatchHoldDots) {
                if (error) *error = "ppu: IOD2 remaining exceeds hold";
                return false;
            }
            const bool bit_set = (nio_latch & (1u << i)) != 0;
            const bool rem_nonzero = nio_remaining[i] > 0;
            if (bit_set != rem_nonzero) {
                if (error) *error = "ppu: IOD2 latch/remaining disagree";
                return false;
            }
        }
        // OAM2 marker + 32 secondary + 5 u8 scalars + 1 bus + 1 flags = 43.
        const std::uint8_t o0 = r.u8();
        const std::uint8_t o1 = r.u8();
        const std::uint8_t o2 = r.u8();
        const std::uint8_t o3 = r.u8();
        if (!r.ok()) { if (error) *error = "ppu: truncated OAM2 marker"; return false; }
        if (o0 != 'O' || o1 != 'A' || o2 != 'M' || o3 != '2') {
            if (error) *error = "ppu: bad OAM2 marker";
            return false;
        }
        if (!r.bytes(noam2_secondary, sizeof(noam2_secondary))) {
            if (error) *error = "ppu: truncated OAM2 secondary";
            return false;
        }
        noam2_valid = r.u8();
        noam2_n = r.u8();
        noam2_m = r.u8();
        noam2_sec = r.u8();
        noam2_latch = r.u8();
        noam2_bus = r.u8();
        noam2_flags = r.u8();
        if (!r.ok()) { if (error) *error = "ppu: truncated OAM2 scalars"; return false; }
        if (noam2_flags & 0xC0u) {
            if (error) *error = "ppu: OAM2 reserved flag bits set";
            return false;
        }
        if (noam2_n > 64u || noam2_m > 3u || noam2_sec > 8u) {
            if (error) *error = "ppu: OAM2 n/m/sec out of range";
            return false;
        }
        const bool f_odd          = (noam2_flags & 0x01) != 0;
        const bool f_cur_selected = (noam2_flags & 0x02) != 0;
        const bool f_slot_open    = (noam2_flags & 0x04) != 0;
        const bool f_full         = (noam2_flags & 0x08) != 0;
        const bool f_exhausted    = (noam2_flags & 0x10) != 0;
        const bool f_active       = (noam2_flags & 0x20) != 0;
        // slot_open iff m > 0.
        if (f_slot_open != (noam2_m > 0u)) {
            if (error) *error = "ppu: OAM2 slot_open/m mismatch";
            return false;
        }
        // slot_open implies cur_selected (a slot can only be open for an
        // in-range sprite).
        if (f_slot_open && !f_cur_selected) {
            if (error) *error = "ppu: OAM2 slot_open without cur_selected";
            return false;
        }
        // full iff sec == 8.
        if (f_full != (noam2_sec == 8u)) {
            if (error) *error = "ppu: OAM2 full/sec mismatch";
            return false;
        }
        // exhausted iff n == 64.
        if (f_exhausted != (noam2_n == 64u)) {
            if (error) *error = "ppu: OAM2 exhausted/n mismatch";
            return false;
        }
        // full and exhausted are mutually exclusive.
        if (f_full && f_exhausted) {
            if (error) *error = "ppu: OAM2 full and exhausted both set";
            return false;
        }
        // Valid mask must equal contiguous low `sec` bits.
        const std::uint8_t want_mask =
            (noam2_sec >= 8u) ? static_cast<std::uint8_t>(0xFF)
                              : static_cast<std::uint8_t>((1u << noam2_sec) - 1u);
        if (noam2_valid != want_mask) {
            if (error) *error = "ppu: OAM2 valid mask not contiguous low sec bits";
            return false;
        }
        (void)f_odd; (void)f_cur_selected; (void)f_slot_open;
        (void)f_full; (void)f_exhausted; (void)f_active;
        have_tracker = true;
    } else {
        if (error) *error = "ppu: malformed tail extent";
        return false;
    }
    if (r.remaining() != 0) {
        if (error) *error = "ppu: trailing bytes after tail";
        return false;
    }

    // All stages validated. Commit.
    dot_ = ndot;
    frame_ = nframe;
    nmi_event_    = (flags & 0x01) != 0;
    latch_toggle_ = (flags & 0x02) != 0;
    ctrl_ = nctrl;
    mask_ = nmask;
    status_ = nstatus;
    latch_ = nlatch;
    v_ = nv;
    t_ = nt;
    read_buffer_ = nread_buffer;
    std::memcpy(nametable_ram_, nnt, sizeof(nametable_ram_));
    // 6-bit normalization for both legacy and new files: palette bytes are
    // stored masked so a legacy file with un-masked bytes (written by a
    // pre-patch build) loads to the same logical state the patch produces.
    for (std::size_t i = 0; i < sizeof(palette_ram_); ++i) {
        palette_ram_[i] = static_cast<std::uint8_t>(npal[i] & 0x3F);
    }
    io_data_bus_ = nio_latch;
    for (int i = 0; i < 8; ++i) io_bit_remaining_[i] = nio_remaining[i];
    io_now_ = frame_ * 89342u + dot_;
    if (have_tracker) {
        for (std::size_t i = 0; i < sizeof(oam2_secondary_); ++i) {
            oam2_secondary_[i] = noam2_secondary[i];
        }
        oam2_valid_mask_ = noam2_valid;
        oam2_n_ = noam2_n;
        oam2_m_ = noam2_m;
        oam2_sec_ = noam2_sec;
        oam2_eval_latch_ = noam2_latch;
        oam_read_bus_ = noam2_bus;
        oam2_odd_          = (noam2_flags & 0x01) != 0;
        oam2_cur_selected_ = (noam2_flags & 0x02) != 0;
        oam2_slot_open_    = (noam2_flags & 0x04) != 0;
        oam2_full_         = (noam2_flags & 0x08) != 0;
        oam2_exhausted_    = (noam2_flags & 0x10) != 0;
        oam2_active_       = (noam2_flags & 0x20) != 0;
    } else {
        // Neutral tracker for legacy tails (0 / IOLT / IOD2 without OAM2):
        // secondary cleared, odd=true, inactive until the next visible line
        // dot 0 re-establishes the line context.
        for (std::size_t i = 0; i < sizeof(oam2_secondary_); ++i) {
            oam2_secondary_[i] = 0;
        }
        oam2_valid_mask_ = 0;
        oam2_n_ = 0;
        oam2_m_ = 0;
        oam2_sec_ = 0;
        oam2_eval_latch_ = 0;
        oam_read_bus_ = 0;
        oam2_odd_ = true;
        oam2_cur_selected_ = false;
        oam2_slot_open_ = false;
        oam2_full_ = false;
        oam2_exhausted_ = false;
        oam2_active_ = false;
    }
    std::memcpy(bg_color_low_row_, nbg, sizeof(bg_color_low_row_));
    oam_ = noam;
    fb_ = nfb;
    return true;
}

}  // namespace bluenes