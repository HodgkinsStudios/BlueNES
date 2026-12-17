#ifndef BLUENES_ROM_IMAGE_HPP
#define BLUENES_ROM_IMAGE_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace bluenes {

// Parsed cartridge image for iNES 1.0 and NES 2.0.
// This type is pure data: no memory map, no PPU, no CPU state.
struct RomImage {
    // Decoded bank geometry and flags.
    std::uint8_t prg_banks_16k = 0;
    std::uint8_t chr_banks_8k = 0;
    std::uint8_t mapper = 0;
    bool mirroring_vertical = false;
    bool has_battery = false;
    bool has_trainer = false;
    bool four_screen = false;
    std::size_t prg_ram_bytes = 0;

    // Raw ROM data after the header (and after the 512-byte trainer if present).
    std::vector<std::uint8_t> prg_rom;
    std::vector<std::uint8_t> chr_rom;

    // True when chr_banks_8k == 0: the cartridge provides 8 KiB of CHR RAM.
    bool chr_is_ram = false;

    bool valid() const { return !prg_rom.empty() && (chr_is_ram || !chr_rom.empty()); }
};

// Parse an iNES 1.0 or NES 2.0 image for the supported NROM and MMC1 boards.
// On failure, return false and set an optional diagnostic.
bool parse_ines(const std::vector<std::uint8_t>& bytes,
                RomImage& out,
                std::string* error);

// Read a file from disk into bytes. Returns false on I/O failure.
bool read_file(const std::string& path,
               std::vector<std::uint8_t>& out,
               std::string* error);

}  // namespace bluenes

#endif  // BLUENES_ROM_IMAGE_HPP
