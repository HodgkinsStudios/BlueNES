#include "bluenes/framebuffer.hpp"

#include <cstdio>

namespace bluenes {

Framebuffer::Framebuffer() { clear(0, 0, 0); }

void Framebuffer::clear(std::uint8_t r, std::uint8_t g, std::uint8_t b) {
    for (std::size_t i = 0; i < rgb_.size(); i += 3) {
        rgb_[i + 0] = r;
        rgb_[i + 1] = g;
        rgb_[i + 2] = b;
    }
}

void Framebuffer::set_pixel(int x, int y, std::uint8_t r, std::uint8_t g, std::uint8_t b) {
    if (x < 0 || x >= kWidth || y < 0 || y >= kHeight) return;
    const std::size_t i = (static_cast<std::size_t>(y) * kWidth + x) * 3;
    rgb_[i + 0] = r;
    rgb_[i + 1] = g;
    rgb_[i + 2] = b;
}

std::uint8_t Framebuffer::r(int x, int y) const {
    if (x < 0 || x >= kWidth || y < 0 || y >= kHeight) return 0;
    return rgb_[(static_cast<std::size_t>(y) * kWidth + x) * 3 + 0];
}
std::uint8_t Framebuffer::g(int x, int y) const {
    if (x < 0 || x >= kWidth || y < 0 || y >= kHeight) return 0;
    return rgb_[(static_cast<std::size_t>(y) * kWidth + x) * 3 + 1];
}
std::uint8_t Framebuffer::b(int x, int y) const {
    if (x < 0 || x >= kWidth || y < 0 || y >= kHeight) return 0;
    return rgb_[(static_cast<std::size_t>(y) * kWidth + x) * 3 + 2];
}

const std::uint8_t* Framebuffer::data() const { return rgb_.data(); }

bool Framebuffer::write_ppm(const char* path) const {
    FILE* f = std::fopen(path, "wb");
    if (!f) return false;
    std::fprintf(f, "P6\n%d %d\n255\n", kWidth, kHeight);
    const std::size_t n = std::fwrite(rgb_.data(), 1, rgb_.size(), f);
    std::fclose(f);
    return n == rgb_.size();
}

}  // namespace bluenes