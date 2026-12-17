#ifndef BLUENES_FRAMEBUFFER_HPP
#define BLUENES_FRAMEBUFFER_HPP

#include <array>
#include <cstdint>
#include <string>

namespace bluenes {

class ByteWriter;
class ByteReader;


// Native NES framebuffer: 256x240 RGB888.
class Framebuffer {
public:
    static constexpr int kWidth = 256;
    static constexpr int kHeight = 240;

    Framebuffer();

    void clear(std::uint8_t r, std::uint8_t g, std::uint8_t b);

    void set_pixel(int x, int y, std::uint8_t r, std::uint8_t g, std::uint8_t b);

    std::uint8_t r(int x, int y) const;
    std::uint8_t g(int x, int y) const;
    std::uint8_t b(int x, int y) const;

    // 256*240*3 bytes, row-major, top-left origin.
    const std::uint8_t* data() const;

    // Write a binary PPM (P6) file. Returns false on I/O failure.
    bool write_ppm(const char* path) const;

public:
    bool serialize(class ByteWriter& w) const;
    bool deserialize(class ByteReader& r, std::string* error);

private:
    std::array<std::uint8_t, kWidth * kHeight * 3> rgb_ = {};
};

}  // namespace bluenes

#endif  // BLUENES_FRAMEBUFFER_HPP