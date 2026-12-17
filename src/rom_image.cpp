#include "bluenes/rom_image.hpp"

#include <fstream>
#include <iterator>
#include <limits>

namespace bluenes {

namespace {

constexpr std::size_t kHeaderSize = 16;
constexpr std::size_t kTrainerSize = 512;
constexpr std::size_t kPrgUnit = 16u * 1024u;
constexpr std::size_t kChrUnit = 8u * 1024u;

bool decode_nes2_rom_size(std::uint8_t low, unsigned high, std::size_t unit,
                          std::size_t& size) {
    if (high != 0x0F) {
        size = ((static_cast<std::size_t>(high) << 8) | low) * unit;
        return true;
    }
    const unsigned exponent = low >> 2;
    const std::size_t multiplier = 2u * (low & 0x03u) + 1u;
    if (exponent >= std::numeric_limits<std::size_t>::digits ||
        multiplier > (std::numeric_limits<std::size_t>::max() >> exponent)) {
        return false;
    }
    size = multiplier << exponent;
    return true;
}

std::size_t decode_nes2_ram_size(unsigned shift) {
    return shift == 0 ? 0 : (std::size_t{64} << shift);
}


}  // namespace

bool read_file(const std::string& path,
               std::vector<std::uint8_t>& out,
               std::string* error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        if (error) *error = "cannot open file: " + path;
        return false;
    }
    out.assign(std::istreambuf_iterator<char>(in),
               std::istreambuf_iterator<char>());
    if (in.bad()) {
        if (error) *error = "read error: " + path;
        return false;
    }
    return true;
}

bool parse_ines(const std::vector<std::uint8_t>& bytes,
                RomImage& out,
                std::string* error) {
    out = RomImage{};

    if (bytes.size() < kHeaderSize) {
        if (error) *error = "image shorter than 16-byte iNES header";
        return false;
    }

    const std::uint8_t* h = bytes.data();
    if (h[0] != 'N' || h[1] != 'E' || h[2] != 'S' || h[3] != 0x1A) {
        if (error) *error = "missing NES\\x1A magic";
        return false;
    }

    const std::uint8_t flags6 = h[6];
    const std::uint8_t flags7 = h[7];
    const bool nes2 = (flags7 & 0x0C) == 0x08;
    auto fail = [error](const std::string& reason) {
        if (error) *error = reason;
        return false;
    };
    if (!nes2 && (flags7 & 0xF0) != 0) {
        return fail("iNES 1.0 only: reserved byte 7 bits must be zero");
    }

    const unsigned mapper = (flags7 & 0xF0u) | (flags6 >> 4) |
                            (nes2 ? ((h[8] & 0x0Fu) << 8) : 0u);
    if (mapper != 0 && mapper != 1) {
        return fail("mapper " + std::to_string(mapper) +
                    " is not supported (mapper 0 and 1 only)");
    }

    const bool has_trainer = (flags6 & 0x04) != 0;
    const bool has_battery = (flags6 & 0x02) != 0;
    const bool mirroring_vertical = (flags6 & 0x01) != 0;
    const bool four_screen = (flags6 & 0x08) != 0;

    std::size_t prg_bytes = static_cast<std::size_t>(h[4]) * kPrgUnit;
    std::size_t chr_bytes = static_cast<std::size_t>(h[5]) * kChrUnit;
    std::size_t prg_ram_bytes = mapper == 1 ? 8u * 1024u : 0;
    if (nes2) {
        if ((flags7 & 0x03) != 0) return fail("NES 2.0 console type is not supported");
        if ((h[8] >> 4) != 0) return fail("NES 2.0 submapper is not supported");
        const unsigned timing = h[12] & 3u;
        if (timing != 0 && timing != 2) {
            return fail("NES 2.0 timing mode is not supported (NTSC only)");
        }
        if ((h[14] & 3u) != 0) return fail("NES 2.0 miscellaneous ROMs are not supported");
        if (has_trainer) return fail("NES 2.0 trainers are not supported");
        if (mapper == 1 && four_screen) {
            return fail("NES 2.0 four-screen MMC1 is not supported");
        }
        if (!decode_nes2_rom_size(h[4], h[9] & 15u, kPrgUnit, prg_bytes) ||
            !decode_nes2_rom_size(h[5], h[9] >> 4, kChrUnit, chr_bytes)) {
            return fail("NES 2.0 ROM size overflows");
        }
        const auto prg_ram = decode_nes2_ram_size(h[10] & 15u);
        const auto prg_nvram = decode_nes2_ram_size(h[10] >> 4);
        const auto chr_ram = decode_nes2_ram_size(h[11] & 15u);
        const auto chr_nvram = decode_nes2_ram_size(h[11] >> 4);
        if ((prg_ram != 0 && prg_nvram != 0) ||
            (prg_nvram != 0) != has_battery || prg_ram + prg_nvram > 8u * 1024u) {
            return fail("NES 2.0 PRG RAM/NVRAM layout is not supported");
        }
        if (chr_nvram != 0 || chr_ram != (chr_bytes == 0 ? 8u * 1024u : 0u)) {
            return fail("NES 2.0 CHR layout requires CHR ROM or 8 KiB of volatile CHR RAM");
        }
        prg_ram_bytes = prg_ram + prg_nvram;
        const std::size_t max_prg_banks = mapper == 0 ? 2 : 16;
        const std::size_t max_chr_banks = mapper == 0 ? 1 : 16;
        if (prg_bytes % kPrgUnit != 0 || chr_bytes % kChrUnit != 0 ||
            prg_bytes / kPrgUnit > max_prg_banks || chr_bytes / kChrUnit > max_chr_banks) {
            return fail("NES 2.0 ROM geometry is not supported by this mapper");
        }
    }

    const std::size_t offset = kHeaderSize + (has_trainer ? kTrainerSize : 0);
    if (offset > bytes.size()) return fail("trainer flag set but image too short");
    const auto prg_banks = static_cast<std::uint8_t>(prg_bytes / kPrgUnit);
    const auto chr_banks = static_cast<std::uint8_t>(chr_bytes / kChrUnit);
    if (prg_bytes == 0) return fail("PRG bank count is zero (no program ROM)");
    if (prg_bytes > bytes.size() - offset) {
        return fail("image truncated: not enough PRG bytes");
    }

    if (mapper == 0) {
        if (prg_banks != 1 && prg_banks != 2) {
            if (error) {
                *error = "mapper 0 expects 1 or 2 PRG banks, got " +
                         std::to_string(static_cast<int>(prg_banks));
            }
            return false;
        }
        if (chr_banks != 0 && chr_banks != 1) {
            if (error) {
                *error = "mapper 0 expects 0 or 1 CHR banks, got " +
                         std::to_string(static_cast<int>(chr_banks));
            }
            return false;
        }
    } else {
        // Mapper 1: PRG bank count must be a power of two and at least 1;
        // CHR bank count may be 0 (CHR RAM) or any power of two up to 16.
        if (prg_banks == 0) {
            if (error) *error = "mapper 1 requires at least one PRG bank";
            return false;
        }
        if ((prg_banks & (prg_banks - 1)) != 0) {
            if (error) *error = "mapper 1 PRG bank count must be a power of two";
            return false;
        }
        if (chr_banks != 0 && (chr_banks & (chr_banks - 1)) != 0) {
            if (error) *error = "mapper 1 CHR bank count must be 0 or a power of two";
            return false;
        }
    }

    if (chr_bytes > bytes.size() - offset - prg_bytes) {
        if (error) *error = "image truncated: not enough CHR bytes";
        return false;
    }

    out.prg_banks_16k = prg_banks;
    out.chr_banks_8k = chr_banks;
    out.mapper = static_cast<std::uint8_t>(mapper);
    out.prg_ram_bytes = prg_ram_bytes;
    out.mirroring_vertical = mirroring_vertical;
    out.has_battery = has_battery;
    out.has_trainer = has_trainer;
    out.four_screen = four_screen;
    out.chr_is_ram = (chr_banks == 0);

    out.prg_rom.assign(bytes.begin() + static_cast<std::ptrdiff_t>(offset),
                       bytes.begin() + static_cast<std::ptrdiff_t>(offset + prg_bytes));
    if (chr_bytes > 0) {
        out.chr_rom.assign(
            bytes.begin() + static_cast<std::ptrdiff_t>(offset + prg_bytes),
            bytes.begin() + static_cast<std::ptrdiff_t>(offset + prg_bytes + chr_bytes));
    }

    return true;
}

}  // namespace bluenes
