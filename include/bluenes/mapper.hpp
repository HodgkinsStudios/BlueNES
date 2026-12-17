#ifndef BLUENES_MAPPER_HPP
#define BLUENES_MAPPER_HPP

#include <cstdint>
#include <string>

namespace bluenes {

class ByteWriter;
class ByteReader;


// Nametable mirroring, as selected by MMC1 control register bits 0-1.
// One-screen values are distinct because MMC1 maps both nametables to a
// single 1 KiB page selected by bit 0.
enum class Mirroring : std::uint8_t {
    kHorizontal = 0,
    kVertical   = 1,
    kOneScreenLo = 2,
    kOneScreenHi = 3,
    kFourScreen = 4
};

// Standalone MMC1 serial register and decode state. Does not own PRG/CHR
// buffers and does not perform file I/O.
class Mmc1 {
public:
    Mmc1();

    void reset();

    // Serial register write from CPU $8000-$FFFF. The mapper ignores the
    // write if the previous bus cycle was an RMW dummy write; the caller
    // signals that with set_rmw_pending(true) before the write and
    // set_rmw_pending(false) after.
    void write(std::uint16_t address, std::uint8_t value);

    void set_rmw_pending(bool pending);
    bool rmw_pending() const;

    // PRG bank indices in 16 KiB units for the two windows.
    // $8000 window and $C000 window. The cartridge clips these against its
    // own PRG bank count.
    std::uint8_t prg_bank_at_8000() const;
    std::uint8_t prg_bank_at_c000() const;

    // CHR bank index in 4 KiB units for $0000-$0FFF and $1000-$1FFF.
    std::uint8_t chr_bank_at_0000() const;
    std::uint8_t chr_bank_at_1000() const;

    Mirroring mirroring() const;

    // PRG register bit 4: chip-enable for the $6000-$7FFF PRG RAM.
    bool wram_enabled() const;

    // Register shadows, exposed for tests.
    std::uint8_t control() const;
    std::uint8_t prg_reg() const;
    std::uint8_t chr_reg0() const;
    std::uint8_t chr_reg1() const;

public:
    bool serialize(class ByteWriter& w) const;
    bool deserialize(class ByteReader& r, std::string* error);

private:
    void write_serial(std::uint8_t value);

    // Serial register.
    std::uint8_t shift_ = 0;
    std::uint8_t bit_count_ = 0;

    bool rmw_pending_ = false;

    std::uint8_t control_ = 0;  // $8000: mirroring, PRG mode, CHR mode
    std::uint8_t chr0_ = 0;     // $A000: CHR bank 0
    std::uint8_t chr1_ = 0;     // $C000: CHR bank 1
    std::uint8_t prg_ = 0;      // $E000: PRG bank, bit 4 = WRAM enable
};

}  // namespace bluenes

#endif  // BLUENES_MAPPER_HPP