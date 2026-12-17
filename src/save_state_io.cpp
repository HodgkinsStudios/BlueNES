#include "bluenes/save_state_io.hpp"

namespace bluenes {

void ByteWriter::u8(std::uint8_t v) { buf_.push_back(v); }

void ByteWriter::u16(std::uint16_t v) {
    buf_.push_back(static_cast<std::uint8_t>(v & 0xFF));
    buf_.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
}

void ByteWriter::u32(std::uint32_t v) {
    for (int i = 0; i < 4; ++i) {
        buf_.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFF));
    }
}

void ByteWriter::u64(std::uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        buf_.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFF));
    }
}

void ByteWriter::i32(std::int32_t v) {
    const std::uint32_t u = static_cast<std::uint32_t>(v);
    u32(u);
}

void ByteWriter::bytes(const void* data, std::size_t n) {
    const std::uint8_t* p = static_cast<const std::uint8_t*>(data);
    buf_.insert(buf_.end(), p, p + n);
}

void ByteWriter::bytes(const std::vector<std::uint8_t>& v) {
    buf_.insert(buf_.end(), v.begin(), v.end());
}

const std::vector<std::uint8_t>& ByteWriter::data() const { return buf_; }
std::size_t ByteWriter::size() const { return buf_.size(); }
void ByteWriter::clear() { buf_.clear(); }

ByteReader::ByteReader(const std::uint8_t* data, std::size_t size)
    : data_(data), size_(size) {}

std::uint8_t ByteReader::u8() {
    if (pos_ + 1 > size_) { ok_ = false; return 0; }
    return data_[pos_++];
}

std::uint16_t ByteReader::u16() {
    if (pos_ + 2 > size_) { ok_ = false; return 0; }
    const std::uint16_t lo = data_[pos_];
    const std::uint16_t hi = data_[pos_ + 1];
    pos_ += 2;
    return static_cast<std::uint16_t>(lo | (hi << 8));
}

std::uint32_t ByteReader::u32() {
    if (pos_ + 4 > size_) { ok_ = false; return 0; }
    std::uint32_t v = 0;
    for (int i = 0; i < 4; ++i) {
        v |= static_cast<std::uint32_t>(data_[pos_ + i]) << (8 * i);
    }
    pos_ += 4;
    return v;
}

std::uint64_t ByteReader::u64() {
    if (pos_ + 8 > size_) { ok_ = false; return 0; }
    std::uint64_t v = 0;
    for (int i = 0; i < 8; ++i) {
        v |= static_cast<std::uint64_t>(data_[pos_ + i]) << (8 * i);
    }
    pos_ += 8;
    return v;
}

std::int32_t ByteReader::i32() {
    return static_cast<std::int32_t>(u32());
}

bool ByteReader::bytes(void* out, std::size_t n) {
    if (pos_ + n > size_) { ok_ = false; return false; }
    std::uint8_t* p = static_cast<std::uint8_t*>(out);
    for (std::size_t i = 0; i < n; ++i) p[i] = data_[pos_ + i];
    pos_ += n;
    return true;
}

bool ByteReader::bytes(std::vector<std::uint8_t>& out, std::size_t n) {
    if (pos_ + n > size_) { ok_ = false; return false; }
    out.assign(data_ + pos_, data_ + pos_ + n);
    pos_ += n;
    return true;
}

bool ByteReader::ok() const { return ok_; }
std::size_t ByteReader::position() const { return pos_; }
std::size_t ByteReader::remaining() const { return pos_ <= size_ ? size_ - pos_ : 0; }
void ByteReader::seek(std::size_t pos) { pos_ = (pos <= size_) ? pos : size_; }

std::uint64_t fnv1a64(const std::uint8_t* data, std::size_t n) {
    std::uint64_t h = 14695981039346656037ULL;  // FNV-1a-64 standard offset basis
    for (std::size_t i = 0; i < n; ++i) {
        h ^= static_cast<std::uint64_t>(data[i]);
        h *= 1099511628211ULL;
    }
    return h;
}

}  // namespace bluenes