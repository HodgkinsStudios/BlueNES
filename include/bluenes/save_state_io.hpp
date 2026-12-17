#ifndef BLUENES_SAVE_STATE_IO_HPP
#define BLUENES_SAVE_STATE_IO_HPP

#include <cstdint>
#include <string>
#include <vector>

namespace bluenes {

// Bounded byte writer. Every multi-byte integer is written little-endian.
// The writer appends to an internal buffer; callers finalize() to obtain
// the bytes and a trailing checksum is computed by the file-format helper,
// not by the writer itself.
class ByteWriter {
public:
    void u8(std::uint8_t v);
    void u16(std::uint16_t v);
    void u32(std::uint32_t v);
    void u64(std::uint64_t v);
    void i32(std::int32_t v);   // two's complement, little-endian
    void bytes(const void* data, std::size_t n);
    void bytes(const std::vector<std::uint8_t>& v);

    const std::vector<std::uint8_t>& data() const;
    std::size_t size() const;
    void clear();

private:
    std::vector<std::uint8_t> buf_;
};

// Bounded byte reader. Reads past the end set an internal error flag and
// return 0; callers must check ok() after each sequence or once at the end.
class ByteReader {
public:
    ByteReader(const std::uint8_t* data, std::size_t size);

    std::uint8_t  u8();
    std::uint16_t u16();
    std::uint32_t u32();
    std::uint64_t u64();
    std::int32_t  i32();
    bool bytes(void* out, std::size_t n);
    bool bytes(std::vector<std::uint8_t>& out, std::size_t n);

    bool ok() const;
    std::size_t position() const;
    std::size_t remaining() const;
    void seek(std::size_t pos);

private:
    const std::uint8_t* data_;
    std::size_t size_;
    std::size_t pos_ = 0;
    bool ok_ = true;
};

// FNV-1a 64-bit over a byte range. Deterministic, portable.
std::uint64_t fnv1a64(const std::uint8_t* data, std::size_t n);

}  // namespace bluenes

#endif  // BLUENES_SAVE_STATE_IO_HPP