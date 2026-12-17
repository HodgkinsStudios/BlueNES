#include "bluenes/oam.hpp"

namespace bluenes {

Oam::Oam() = default;

void Oam::reset() {
    for (auto& b : ram_) b = 0;
    addr_ = 0;
}

std::uint8_t Oam::address() const { return addr_; }

void Oam::set_address(std::uint8_t value) { addr_ = value; }

std::uint8_t Oam::peek() const { return ram_[addr_]; }

void Oam::write(std::uint8_t value) {
    ram_[addr_] = value;
    addr_ = static_cast<std::uint8_t>(addr_ + 1);
}

void Oam::dma_write(const std::uint8_t* bytes, int count) {
    if (count <= 0) return;
    if (count > 256) count = 256;
    std::uint8_t a = addr_;
    for (int i = 0; i < count; ++i) {
        ram_[a] = bytes[i];
        a = static_cast<std::uint8_t>(a + 1);
    }
    // DMA leaves OAMADDR at its starting value, matching the 2C02.
}

std::uint8_t Oam::byte_at(int index) const {
    return ram_[static_cast<std::uint8_t>(index & 0xFF)];
}

}  // namespace bluenes