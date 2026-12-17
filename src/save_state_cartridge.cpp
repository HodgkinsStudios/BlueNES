#include "bluenes/save_state_io.hpp"
#include "bluenes/cartridge.hpp"
#include "bluenes/mapper.hpp"

#include <cstring>
#include <string>
#include <vector>

namespace bluenes {

namespace {

constexpr std::uint8_t kMax5Bit = 0x1F;
constexpr std::uint8_t kMaxBitCount = 4;

bool in_5bit(std::uint8_t v, const char* what, std::string* error) {
    if (v > kMax5Bit) {
        if (error) *error = std::string(what) + ": 5-bit register out of range";
        return false;
    }
    return true;
}

}  // namespace

// --- Mmc1 -------------------------------------------------------------------

bool Mmc1::serialize(ByteWriter& w) const {
    w.u8(shift_);
    w.u8(bit_count_);
    w.u8(control_);
    w.u8(chr0_);
    w.u8(chr1_);
    w.u8(prg_);
    w.u8(rmw_pending_ ? 1 : 0);
    return true;
}

bool Mmc1::deserialize(ByteReader& r, std::string* error) {
    const std::uint8_t nshift = r.u8();
    const std::uint8_t nbitcount = r.u8();
    const std::uint8_t nctrl = r.u8();
    const std::uint8_t nchr0 = r.u8();
    const std::uint8_t nchr1 = r.u8();
    const std::uint8_t nprg = r.u8();
    const std::uint8_t nrmw = r.u8();
    if (!r.ok()) { if (error) *error = "mmc1: truncated"; return false; }
    if (!in_5bit(nshift, "mmc1 shift", error)) return false;
    if (nbitcount > kMaxBitCount) {
        if (error) *error = "mmc1 bit_count out of range 0..4";
        return false;
    }
    if (!in_5bit(nctrl, "mmc1 control", error)) return false;
    if (!in_5bit(nchr0, "mmc1 chr0", error)) return false;
    if (!in_5bit(nchr1, "mmc1 chr1", error)) return false;
    if (!in_5bit(nprg, "mmc1 prg", error)) return false;
    if (nrmw > 1) { if (error) *error = "mmc1 rmw_pending not 0/1"; return false; }
    shift_ = nshift;
    bit_count_ = nbitcount;
    control_ = nctrl;
    chr0_ = nchr0;
    chr1_ = nchr1;
    prg_ = nprg;
    rmw_pending_ = (nrmw != 0);
    return true;
}

// --- Cartridge --------------------------------------------------------------

bool Cartridge::serialize(ByteWriter& w) const {
    // PRG RAM: exact size must be encoded so a mismatched state file is
    // rejected at load.
    w.u32(static_cast<std::uint32_t>(prg_ram_.size()));
    if (!prg_ram_.empty()) w.bytes(prg_ram_);
    // CHR RAM: only for cartridges with writable CHR; CHR ROM is immutable
    // and comes from the ROM image, not from the state file.
    const std::size_t chr_ram_size = chr_is_ram_ ? chr_.size() : 0;
    w.u32(static_cast<std::uint32_t>(chr_ram_size));
    if (chr_ram_size > 0) w.bytes(chr_);
    // MMC1 register/serial state.
    if (!mmc1_.serialize(w)) return false;
    return true;
}

bool Cartridge::deserialize(ByteReader& r, std::string* error) {
    // Decode everything into local buffers first. Only on full validation
    // do we assign anything; immutable ROM and metadata are never touched.
    const std::uint32_t nprgsz = r.u32();
    if (!r.ok()) { if (error) *error = "cartridge: truncated prg_ram size"; return false; }
    if (nprgsz != prg_ram_.size()) {
        if (error) *error = "cartridge: prg_ram size does not match loaded cartridge";
        return false;
    }
    std::vector<std::uint8_t> nprgram;
    if (nprgsz > 0) {
        if (!r.bytes(nprgram, nprgsz)) {
            if (error) *error = "cartridge: truncated prg_ram";
            return false;
        }
    }
    const std::uint32_t nchrsz = r.u32();
    if (!r.ok()) { if (error) *error = "cartridge: truncated chr_ram size"; return false; }
    const std::size_t expected_chr = chr_is_ram_ ? chr_.size() : 0;
    if (nchrsz != expected_chr) {
        if (error) *error = "cartridge: chr_ram size does not match loaded cartridge";
        return false;
    }
    std::vector<std::uint8_t> nchrram;
    if (nchrsz > 0) {
        if (!r.bytes(nchrram, nchrsz)) {
            if (error) *error = "cartridge: truncated chr_ram";
            return false;
        }
    }
    Mmc1 nm;
    if (!nm.deserialize(r, error)) return false;
    if (r.remaining() != 0) {
        if (error) *error = "cartridge: trailing bytes in payload";
        return false;
    }
    // Commit: only mutable state. Immutable fields and ROM buffers are
    // preserved from the currently loaded cartridge.
    if (!nprgram.empty()) prg_ram_ = std::move(nprgram);
    if (!nchrram.empty()) chr_ = std::move(nchrram);
    mmc1_ = nm;
    return true;
}

}  // namespace bluenes