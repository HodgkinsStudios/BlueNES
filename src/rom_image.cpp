#include "bluenes/rom_image.hpp"

#include <fstream>
#include <iterator>

namespace bluenes {

namespace {

constexpr std::size_t kHeaderSize = 16;
constexpr std::size_t kTrainerSize = 512;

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

    const std::uint8_t prg_banks = h[4];
    const std::uint8_t chr_banks = h[5];
    const std::uint8_t flags6 = h[6];
    const std::uint8_t flags7 = h[7];

    if ((flags7 & 0x0C) == 0x08) {
        if (error) *error = "iNES 2.0 images are not supported in this pass";
        return false;
    }
    if ((flags7 & 0xF0) != 0) {
        if (error) *error = "iNES 1.0 only: reserved byte 7 bits must be zero";
        return false;
    }

    const std::uint8_t mapper =
        static_cast<std::uint8_t>((flags7 & 0xF0) | ((flags6 >> 4) & 0x0F));

    if (mapper != 0 && mapper != 1) {
        if (error) {
            *error = "mapper " + std::to_string(static_cast<int>(mapper)) +
                     " is not supported in this pass (mapper 0 and 1 only)";
        }
        return false;
    }

    const bool has_trainer = (flags6 & 0x04) != 0;
    const bool has_battery = (flags6 & 0x02) != 0;
    const bool mirroring_vertical = (flags6 & 0x01) != 0;
    const bool four_screen = (flags6 & 0x08) != 0;

    std::size_t offset = kHeaderSize;
    if (has_trainer) {
        if (bytes.size() < kHeaderSize + kTrainerSize) {
            if (error) *error = "trainer flag set but image too short";
            return false;
        }
        offset += kTrainerSize;
    }

    const std::size_t prg_bytes =
        static_cast<std::size_t>(prg_banks) * 16u * 1024u;
    const std::size_t chr_bytes =
        static_cast<std::size_t>(chr_banks) * 8u * 1024u;

    if (prg_bytes == 0) {
        if (error) *error = "PRG bank count is zero (no program ROM)";
        return false;
    }
    if (offset + prg_bytes > bytes.size()) {
        if (error) *error = "image truncated: not enough PRG bytes";
        return false;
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

    if (offset + prg_bytes + chr_bytes > bytes.size()) {
        if (error) *error = "image truncated: not enough CHR bytes";
        return false;
    }

    out.prg_banks_16k = prg_banks;
    out.chr_banks_8k = chr_banks;
    out.mapper = mapper;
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