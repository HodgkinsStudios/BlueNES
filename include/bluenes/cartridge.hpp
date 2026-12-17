#ifndef BLUENES_CARTRIDGE_HPP
#define BLUENES_CARTRIDGE_HPP

#include <cstdint>
#include <string>
#include <vector>

#include "bluenes/mapper.hpp"

namespace bluenes {

class ByteWriter;
class ByteReader;


// Cartridge: owns PRG/CHR data, PRG RAM, and mapper state. Mapper 0 (NROM)
// and mapper 1 (MMC1) are supported in this pass. No file I/O is performed
// here; battery persistence is a separate later concern.
class Cartridge {
public:
    Cartridge();

    void reset();
    void unload();

    // Load from an already-parsed iNES image. Fails if the image is not
    // mapper 0 or mapper 1, or is otherwise unsupported.
    bool load_rom(const std::vector<std::uint8_t>& ines_bytes,
                  std::string* error);
    bool load_file(const std::string& path, std::string* error);

    bool loaded() const;

    // PRG space visible to the CPU as $8000-$FFFF. Mapper decides which bank
    // is at $8000 and which is at $C000.
    std::uint8_t prg_read(std::uint16_t cpu_address) const;

    // CPU write to $8000-$FFFF. Mapper 1 routes this into the MMC1 serial
    // register; mapper 0 ignores it (NROM has no writable PRG space).
    void write_prg(std::uint16_t cpu_address, std::uint8_t value);

    // CPU $6000-$7FFF PRG RAM. Present for mapper 1 (8 KiB) and absent for
    // mapper 0 in this pass. Mapper 1 honors the WRAM chip-enable bit; when
    // disabled, reads return 0 and writes are dropped.
    std::uint8_t prg_ram_read(std::uint16_t cpu_address) const;
    void prg_ram_write(std::uint16_t cpu_address, std::uint8_t value);

    // True when the cartridge has a battery-backed PRG RAM (iNES header
    // battery bit). No persistence is implemented in this chunk; the flag
    // and the RAM buffer are exposed for the next pass.
    bool has_battery() const;
    bool has_prg_ram() const;
    std::vector<std::uint8_t>& battery_ram();
    const std::vector<std::uint8_t>& battery_ram() const;

    // CHR space visible to the PPU as $0000-$1FFF.
    std::uint8_t chr_read(std::uint16_t ppu_address) const;
    void chr_write(std::uint16_t ppu_address, std::uint8_t value);

    // Mirroring metadata.
    bool mirroring_vertical() const;
    bool mirroring_four_screen() const;
    Mirroring nametable_mirroring() const;
    bool chr_is_ram() const;

    std::uint8_t prg_banks_16k() const;
    // Read-only view of the loaded PRG image, for hashing by battery saves.
    const std::vector<std::uint8_t>& prg_image() const;
    std::uint8_t chr_banks_8k() const;
    std::uint8_t mapper() const;

    // MMC1 state access for tests and for the CPU's RMW filter hookup.
    Mmc1& mmc1();
    const Mmc1& mmc1() const;

public:
    bool serialize(class ByteWriter& w) const;
    bool deserialize(class ByteReader& r, std::string* error);

private:
    std::uint8_t prg_bank_read(std::uint8_t bank_16k, std::uint16_t offset) const;

    bool loaded_ = false;
    std::uint8_t mapper_ = 0;
    std::uint8_t prg_banks_ = 0;
    std::uint8_t chr_banks_ = 0;
    bool mirroring_vertical_ = false;
    bool four_screen_ = false;
    bool has_battery_ = false;
    bool chr_is_ram_ = false;

    std::vector<std::uint8_t> prg_;
    std::vector<std::uint8_t> chr_;
    // 8 KiB PRG RAM for mappers that provide it (MMC1 in this pass).
    std::vector<std::uint8_t> prg_ram_;

    Mmc1 mmc1_;
};

}  // namespace bluenes

#endif  // BLUENES_CARTRIDGE_HPP