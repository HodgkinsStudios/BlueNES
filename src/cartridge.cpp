#include "bluenes/cartridge.hpp"

#include "bluenes/rom_image.hpp"

namespace bluenes {

Cartridge::Cartridge() = default;

void Cartridge::reset() {
    // NROM has no mapper state; MMC1 reset restores its serial register and
    // power-on control value. PRG RAM contents are preserved across reset
    // because battery RAM is meant to survive; non-battery PRG RAM is zeroed
    // by the MMC1 reset path via the enable flag only, not cleared here.
    mmc1_.reset();
}

void Cartridge::unload() {
    loaded_ = false;
    mapper_ = 0;
    prg_banks_ = 0;
    chr_banks_ = 0;
    mirroring_vertical_ = false;
    four_screen_ = false;
    has_battery_ = false;
    chr_is_ram_ = false;
    prg_.clear();
    chr_.clear();
    prg_ram_.clear();
    mmc1_.reset();
}

bool Cartridge::load_rom(const std::vector<std::uint8_t>& ines_bytes,
                         std::string* error) {
    RomImage image;
    if (!parse_ines(ines_bytes, image, error)) {
        unload();
        return false;
    }

    unload();

    mapper_ = image.mapper;
    prg_banks_ = image.prg_banks_16k;
    chr_banks_ = image.chr_banks_8k;
    mirroring_vertical_ = image.mirroring_vertical;
    four_screen_ = image.four_screen;
    has_battery_ = image.has_battery;
    chr_is_ram_ = image.chr_is_ram;

    prg_ = std::move(image.prg_rom);
    if (chr_is_ram_) {
        chr_.assign(8u * 1024u, 0);
    } else {
        chr_ = std::move(image.chr_rom);
    }

    if (mapper_ == 1) {
        // MMC1 owns an 8 KiB PRG RAM window at $6000-$7FFF.
        prg_ram_.assign(8u * 1024u, 0);
        mmc1_.reset();
    }

    loaded_ = true;
    return true;
}

bool Cartridge::load_file(const std::string& path, std::string* error) {
    std::vector<std::uint8_t> bytes;
    if (!read_file(path, bytes, error)) {
        unload();
        return false;
    }
    return load_rom(bytes, error);
}

bool Cartridge::loaded() const { return loaded_; }

std::uint8_t Cartridge::prg_bank_read(std::uint8_t bank_16k,
                                      std::uint16_t offset) const {
    // Clip the bank index to the cartridge's bank count. The mapper can
    // return a bank number larger than the cartridge has (for example the
    // "last bank" sentinel from MMC1 mode 3); clipping here is the single
    // place bank indices are resolved against the ROM.
    if (prg_banks_ == 0) return 0;
    std::uint8_t bank = bank_16k;
    if (bank >= prg_banks_) {
        bank = static_cast<std::uint8_t>(prg_banks_ - 1);
    }
    const std::size_t base = static_cast<std::size_t>(bank) * 16u * 1024u;
    const std::size_t idx = base + (offset & 0x3FFFu);
    if (idx >= prg_.size()) return 0;
    return prg_[idx];
}

std::uint8_t Cartridge::prg_read(std::uint16_t cpu_address) const {
    if (!loaded_ || prg_.empty()) return 0;

    if (mapper_ == 1) {
        if (cpu_address >= 0x8000 && cpu_address < 0xC000) {
            return prg_bank_read(mmc1_.prg_bank_at_8000(),
                                 static_cast<std::uint16_t>(cpu_address - 0x8000));
        }
        if (cpu_address >= 0xC000) {
            return prg_bank_read(mmc1_.prg_bank_at_c000(),
                                 static_cast<std::uint16_t>(cpu_address - 0xC000));
        }
        return 0;
    }

    // Mapper 0 (NROM): unchanged behavior.
    const std::uint16_t offset = static_cast<std::uint16_t>(cpu_address - 0x8000);
    if (prg_.size() == 16u * 1024u) {
        return prg_[offset & 0x3FFF];
    }
    return prg_[offset & 0x7FFF];
}

void Cartridge::write_prg(std::uint16_t cpu_address, std::uint8_t value) {
    if (!loaded_) return;
    if (mapper_ != 1) return;  // Mapper 0 ignores writes to $8000-$FFFF.
    if (cpu_address < 0x8000) return;
    mmc1_.write(cpu_address, value);
}

std::uint8_t Cartridge::prg_ram_read(std::uint16_t cpu_address) const {
    if (!loaded_) return 0;
    if (mapper_ != 1) return 0;
    if (!mmc1_.wram_enabled()) return 0;
    if (cpu_address < 0x6000 || cpu_address > 0x7FFF) return 0;
    if (prg_ram_.empty()) return 0;
    return prg_ram_[static_cast<std::size_t>(cpu_address - 0x6000)];
}

void Cartridge::prg_ram_write(std::uint16_t cpu_address, std::uint8_t value) {
    if (!loaded_) return;
    if (mapper_ != 1) return;
    if (!mmc1_.wram_enabled()) return;
    if (cpu_address < 0x6000 || cpu_address > 0x7FFF) return;
    if (prg_ram_.empty()) return;
    prg_ram_[static_cast<std::size_t>(cpu_address - 0x6000)] = value;
}

bool Cartridge::has_battery() const { return has_battery_; }

bool Cartridge::has_prg_ram() const { return !prg_ram_.empty(); }

std::vector<std::uint8_t>& Cartridge::battery_ram() { return prg_ram_; }
const std::vector<std::uint8_t>& Cartridge::battery_ram() const { return prg_ram_; }

std::uint8_t Cartridge::chr_read(std::uint16_t ppu_address) const {
    if (!loaded_ || chr_.empty()) return 0;
    if (mapper_ == 1) {
        const bool upper = (ppu_address & 0x1000) != 0;
        const std::uint8_t bank = upper ? mmc1_.chr_bank_at_1000()
                                        : mmc1_.chr_bank_at_0000();
        const std::size_t base = static_cast<std::size_t>(bank) * 4u * 1024u;
        const std::size_t idx = base + (ppu_address & 0x0FFFu);
        if (idx >= chr_.size()) return 0;
        return chr_[idx];
    }
    return chr_[ppu_address & 0x1FFF];
}

void Cartridge::chr_write(std::uint16_t ppu_address, std::uint8_t value) {
    if (!loaded_ || chr_.empty()) return;
    if (!chr_is_ram_) return;
    if (mapper_ == 1) {
        const bool upper = (ppu_address & 0x1000) != 0;
        const std::uint8_t bank = upper ? mmc1_.chr_bank_at_1000()
                                        : mmc1_.chr_bank_at_0000();
        const std::size_t base = static_cast<std::size_t>(bank) * 4u * 1024u;
        const std::size_t idx = base + (ppu_address & 0x0FFFu);
        if (idx >= chr_.size()) return;
        chr_[idx] = value;
        return;
    }
    chr_[ppu_address & 0x1FFF] = value;
}

bool Cartridge::mirroring_vertical() const { return mirroring_vertical_; }
bool Cartridge::mirroring_four_screen() const { return four_screen_; }

Mirroring Cartridge::nametable_mirroring() const {
    if (mapper_ == 1) {
        return mmc1_.mirroring();
    }
    if (four_screen_) {
        return Mirroring::kFourScreen;
    }
    return mirroring_vertical_ ? Mirroring::kVertical : Mirroring::kHorizontal;
}

bool Cartridge::chr_is_ram() const { return chr_is_ram_; }

std::uint8_t Cartridge::prg_banks_16k() const { return prg_banks_; }
const std::vector<std::uint8_t>& Cartridge::prg_image() const { return prg_; }
std::uint8_t Cartridge::chr_banks_8k() const { return chr_banks_; }
std::uint8_t Cartridge::mapper() const { return mapper_; }

Mmc1& Cartridge::mmc1() { return mmc1_; }
const Mmc1& Cartridge::mmc1() const { return mmc1_; }

}  // namespace bluenes