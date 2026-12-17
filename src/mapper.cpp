#include "bluenes/mapper.hpp"

namespace bluenes {

namespace {

// Register target from address bits 13-14.
enum class Target : std::uint8_t {
    kControl = 0,
    kChr0 = 1,
    kChr1 = 2,
    kPrg = 3
};

Target target_of(std::uint16_t address) {
    const std::uint16_t sel = static_cast<std::uint16_t>((address >> 13) & 0x03);
    switch (sel) {
        case 0: return Target::kControl;
        case 1: return Target::kChr0;
        case 2: return Target::kChr1;
        default: return Target::kPrg;
    }
}

}  // namespace

Mmc1::Mmc1() { reset(); }

void Mmc1::reset() {
    // Power-on state: control = $0C is the common MMC1 power-on value; the
    // remaining registers are zero. shift_ and bit_count_ are reset.
    control_ = 0x0C;
    chr0_ = 0;
    chr1_ = 0;
    prg_ = 0;
    shift_ = 0;
    bit_count_ = 0;
    rmw_pending_ = false;
}

void Mmc1::set_rmw_pending(bool pending) { rmw_pending_ = pending; }
bool Mmc1::rmw_pending() const { return rmw_pending_; }

void Mmc1::write(std::uint16_t address, std::uint8_t value) {
    if (rmw_pending_) {
        // Real MMC1 ignores a write that follows an RMW dummy write to the
        // register space. The integration sets rmw_pending_ before this call
        // and clears it after.
        return;
    }

    // Bit 7 set resets the serial register and does not clock a bit in.
    if (value & 0x80) {
        shift_ = 0;
        bit_count_ = 0;
        // Reset also forces control bits 2-3 (PRG mode) to their "fix last
        // bank at $C000" value, matching MMC1 behavior on reset.
        control_ = static_cast<std::uint8_t>(control_ | 0x0C);
        return;
    }

    // Serial bit assembly: 5 bits, LSB first.
    const std::uint8_t bit = static_cast<std::uint8_t>(value & 0x01);
    shift_ = static_cast<std::uint8_t>(shift_ | (bit << bit_count_));
    ++bit_count_;
    if (bit_count_ < 5) return;

    // Fifth bit completes the register write.
    const std::uint8_t completed = static_cast<std::uint8_t>(shift_ & 0x1F);
    const Target t = target_of(address);
    switch (t) {
        case Target::kControl:
            control_ = completed;
            break;
        case Target::kChr0:
            chr0_ = completed;
            break;
        case Target::kChr1:
            chr1_ = completed;
            break;
        case Target::kPrg:
            prg_ = static_cast<std::uint8_t>(completed & 0x1F);
            break;
    }
    shift_ = 0;
    bit_count_ = 0;
}

std::uint8_t Mmc1::prg_bank_at_8000() const {
    // PRG mode from control bits 2-3.
    const std::uint8_t mode = static_cast<std::uint8_t>((control_ >> 2) & 0x03);
    const std::uint8_t bank = static_cast<std::uint8_t>(prg_ & 0x0F);
    switch (mode) {
        case 0:
        case 1: {
            // 32 KiB mode: the selected bank pair is placed at $8000-$FFFF.
            // Mode 0: low half at $8000; Mode 1: high half at $8000.
            // The cartridge clips the resulting index against bank count;
            // the caller uses prg_bank_at_8000 for the $8000 window and
            // prg_bank_at_c000 for the $C000 window.
            const std::uint8_t pair_base = static_cast<std::uint8_t>(bank & 0x0E);
            return static_cast<std::uint8_t>(pair_base + (mode == 1 ? 1 : 0));
        }
        case 2: {
            // Fix first bank at $8000; switch $C000.
            return 0;
        }
        default: {
            // Mode 3: switch $8000; fix last bank at $C000.
            return bank;
        }
    }
}

std::uint8_t Mmc1::prg_bank_at_c000() const {
    const std::uint8_t mode = static_cast<std::uint8_t>((control_ >> 2) & 0x03);
    const std::uint8_t bank = static_cast<std::uint8_t>(prg_ & 0x0F);
    switch (mode) {
        case 0:
        case 1: {
            const std::uint8_t pair_base = static_cast<std::uint8_t>(bank & 0x0E);
            return static_cast<std::uint8_t>(pair_base + (mode == 1 ? 0 : 1));
        }
        case 2: {
            // Switch $C000.
            return bank;
        }
        default: {
            // Mode 3: fix last bank at $C000. The cartridge clips; returning
            // 0x0F signals "last bank" for up to 16 banks. The cartridge is
            // expected to clip against its own prg_banks_16k - 1.
            return 0x0F;
        }
    }
}

std::uint8_t Mmc1::chr_bank_at_0000() const {
    // CHR mode from control bit 4. 0 = 8 KiB switchable, 1 = two 4 KiB banks.
    const bool chr_8k = (control_ & 0x10) == 0;
    if (chr_8k) {
        return static_cast<std::uint8_t>((chr0_ & 0x1E) + 0);
    }
    return static_cast<std::uint8_t>(chr0_ & 0x1F);
}

std::uint8_t Mmc1::chr_bank_at_1000() const {
    const bool chr_8k = (control_ & 0x10) == 0;
    if (chr_8k) {
        return static_cast<std::uint8_t>((chr0_ & 0x1E) + 1);
    }
    return static_cast<std::uint8_t>(chr1_ & 0x1F);
}

Mirroring Mmc1::mirroring() const {
    switch (control_ & 0x03) {
        case 0: return Mirroring::kOneScreenLo;
        case 1: return Mirroring::kOneScreenHi;
        case 2: return Mirroring::kVertical;
        default: return Mirroring::kHorizontal;
    }
}

bool Mmc1::wram_enabled() const { return (prg_ & 0x10) == 0; }

std::uint8_t Mmc1::control() const { return control_; }
std::uint8_t Mmc1::prg_reg() const { return prg_; }
std::uint8_t Mmc1::chr_reg0() const { return chr0_; }
std::uint8_t Mmc1::chr_reg1() const { return chr1_; }

}  // namespace bluenes