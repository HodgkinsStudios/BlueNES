#ifndef BLUENES_OAM_HPP
#define BLUENES_OAM_HPP

#include <cstdint>
#include <string>

namespace bluenes {

class ByteWriter;
class ByteReader;


// 256-byte primary OAM. PASS 2C-2: storage and register visibility only.
// No sprite evaluation, no rendering, no sprite-0 hit.
class Oam {
public:
    Oam();

    void reset();

    // $2003 OAMADDR: the byte index used by $2004 and by DMA.
    std::uint8_t address() const;
    void set_address(std::uint8_t value);

    // $2004 OAMDATA read: returns the byte at the current address without
    // advancing it. A real read of OAMDATA does not increment OAMADDR on the
    // 2C02; only writes advance it.
    std::uint8_t peek() const;

    // $2004 OAMDATA write: stores the byte at the current address and
    // advances the address, wrapping at 256.
    void write(std::uint8_t value);

    // Bulk write used by DMA: writes `count` bytes starting at the current
    // OAMADDR, wrapping at 256. OAMADDR is left at its starting value.
    void dma_write(const std::uint8_t* bytes, int count);

    // Direct byte access for tests and diagnostics.
    std::uint8_t byte_at(int index) const;

public:
    bool serialize(class ByteWriter& w) const;
    bool deserialize(class ByteReader& r, std::string* error);

private:
    std::uint8_t ram_[256] = {};
    std::uint8_t addr_ = 0;
};

}  // namespace bluenes

#endif  // BLUENES_OAM_HPP