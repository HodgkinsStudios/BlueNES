#include "bluenes/dma.hpp"

#include "bluenes/bus.hpp"
#include "bluenes/oam.hpp"

namespace bluenes {

Dma::Dma() = default;

std::uint64_t Dma::request_oam_dma(std::uint8_t page, std::uint64_t cpu_cycle) {
    page_ = page;
    // Base stall: 513 cycles (512 read/write pairs + 1 alignment), plus one
    // extra cycle when the write lands on an odd CPU cycle.
    std::uint64_t stall = 513;
    if (cpu_cycle & 1) {
        stall += 1;
    }
    remaining_ = stall;
    active_ = true;
    transferred_ = false;
    return stall;
}

bool Dma::active() const { return active_; }

std::uint64_t Dma::remaining_cycles() const { return remaining_; }

std::uint64_t Dma::consume(std::uint64_t cpu_cycles, Bus& bus, Oam& oam) {
    if (!active_) return 0;
    const std::uint64_t consumed = (cpu_cycles < remaining_) ? cpu_cycles : remaining_;
    remaining_ -= consumed;
    if (remaining_ == 0 && !transferred_) {
        // Perform the 256-byte transfer from CPU page `page` into OAM,
        // starting at the current OAMADDR and wrapping at 256. The source
        // goes through the real Bus so CPU RAM mirroring applies.
        std::uint8_t buffer[256];
        const std::uint16_t base = static_cast<std::uint16_t>(page_) << 8;
        for (int i = 0; i < 256; ++i) {
            buffer[i] = bus.read(static_cast<std::uint16_t>(base + i));
        }
        oam.dma_write(buffer, 256);
        transferred_ = true;
        active_ = false;
    }
    return consumed;
}

}  // namespace bluenes