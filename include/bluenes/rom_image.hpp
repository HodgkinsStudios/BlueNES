#ifndef BLUENES_ROM_IMAGE_HPP
#define BLUENES_ROM_IMAGE_HPP

#include <cstdint>
#include <string>
#include <vector>

namespace bluenes {

// Parsed contents of an iNES 1.0 image (mapper 0 / NROM only in PASS 2A).
// This type is pure data: no memory map, no PPU, no CPU state.
struct RomImage {
    // Header fields (iNES 1.0).
    std::uint8_t prg_banks_16k = 0;
    std::uint8_t chr_banks_8k = 0;
    std::uint8_t mapper = 0;
    bool mirroring_vertical = false;
    bool has_battery = false;
    bool has_trainer = false;
    bool four_screen = false;

    // Raw ROM data after the header (and after the 512-byte trainer if present).
    std::vector<std::uint8_t> prg_rom;
    std::vector<std::uint8_t> chr_rom;

    // True when chr_banks_8k == 0: the cartridge provides 8 KiB of CHR RAM.
    bool chr_is_ram = false;

    bool valid() const { return !prg_rom.empty() && (chr_is_ram || !chr_rom.empty()); }
};

// Parse an iNES 1.0 image from raw bytes. On failure returns false and sets
// *error to a short human-readable reason. Only mapper 0 (NROM) is accepted
// in PASS 2A; other mappers are rejected explicitly rather than ignored.
bool parse_ines(const std::vector<std::uint8_t>& bytes,
                RomImage& out,
                std::string* error);

// Read a file from disk into bytes. Returns false on I/O failure.
bool read_file(const std::string& path,
               std::vector<std::uint8_t>& out,
               std::string* error);

}  // namespace bluenes

#endif  // BLUENES_ROM_IMAGE_HPP