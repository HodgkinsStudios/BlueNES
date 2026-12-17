#ifndef BLUENES_DMA_HPP
#define BLUENES_DMA_HPP

#include <cstdint>
#include <string>

namespace bluenes {

class ByteWriter;
class ByteReader;


class Bus;
class Oam;

// OAM DMA controller for $4014. PASS 2C-2: performs the 256-byte transfer
// over a CPU stall window. The CPU is halted for the transfer while the PPU
// keeps advancing; this class only models the transfer and the stall count,
// not bus arbitration at the cycle level.
//
// Timing model (documented, not claimed cycle-exact to the die):
//   - Base stall is 513 CPU cycles plus one extra cycle when the transfer
//     starts on an odd CPU cycle (the "get/put" alignment on the 2A03).
//   - During the stall the PPU advances 3 dots per CPU cycle.
class Dma {
public:
    Dma();

    // Request an OAM DMA from CPU page `page` (value written to $4014).
    // Returns the number of CPU stall cycles the transfer will take.
    // Must be called before the stall is consumed.
    std::uint64_t request_oam_dma(std::uint8_t page, std::uint64_t cpu_cycle);

    // True while a DMA stall is pending.
    bool active() const;

    // Number of stall CPU cycles still outstanding.
    std::uint64_t remaining_cycles() const;

    // Consume up to `cpu_cycles` of the stall. Returns the cycles actually
    // consumed. When the stall completes, the transfer has been written
    // into the OAM and this returns the final consumed count.
    std::uint64_t consume(std::uint64_t cpu_cycles, Bus& bus, Oam& oam);

public:
    bool serialize(class ByteWriter& w) const;
    bool deserialize(class ByteReader& r, std::string* error);

private:
    bool active_ = false;
    std::uint8_t page_ = 0;
    std::uint64_t remaining_ = 0;
    bool transferred_ = false;
};

}  // namespace bluenes

#endif  // BLUENES_DMA_HPP