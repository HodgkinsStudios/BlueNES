#include "bluenes/save_state_file.hpp"

#include "bluenes/save_state_io.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

namespace bluenes {

namespace {

constexpr std::uint32_t kChecksumBytes = 4;
constexpr std::uint32_t kMaxStateBytes = 16u * 1024u * 1024u;  // 16 MiB
constexpr std::uint16_t kMaxChunks = 256;

bool is_lower_hex_16(const std::string& s) {
    if (s.size() != 16) return false;
    for (char c : s) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

bool mkdir_p(const std::string& path, std::string* error) {
    if (path.empty()) return false;
    std::string current;
    if (path[0] == '/') current = "/";
    std::size_t i = (path[0] == '/') ? 1 : 0;
    while (i <= path.size()) {
        const std::size_t next = path.find('/', i);
        const std::string part = (next == std::string::npos)
            ? path.substr(i) : path.substr(i, next - i);
        if (!part.empty()) {
            if (current.empty()) current = part;
            else if (current == "/") current += part;
            else current += "/" + part;
            struct stat st;
            if (stat(current.c_str(), &st) != 0) {
                if (mkdir(current.c_str(), 0755) != 0 && errno != EEXIST) {
                    if (error) *error = "mkdir '" + current + "': " + std::strerror(errno);
                    return false;
                }
            }
        }
        if (next == std::string::npos) break;
        i = next + 1;
    }
    return true;
}

}  // namespace

bool serialize_save_state(const std::string& rom_key,
                          std::uint8_t format_version,
                          const std::vector<SaveStateChunk>& chunks,
                          std::vector<std::uint8_t>& out,
                          std::string* error) {
    if (!is_lower_hex_16(rom_key)) {
        if (error) *error = "rom_key must be 16 lowercase hex chars";
        return false;
    }
    if (chunks.size() > kMaxChunks) {
        if (error) *error = "too many chunks (max 256)";
        return false;
    }
    std::size_t total = 4 + 1 + 16 + 2 + kChecksumBytes;
    for (const auto& c : chunks) {
        for (const auto& prev : chunks) {
            if (&prev == &c) break;
            if (std::memcmp(prev.tag, c.tag, 4) == 0) {
                if (error) *error = "duplicate chunk tag";
                return false;
            }
        }
        if (c.payload.size() > kMaxStateBytes) {
            if (error) *error = "chunk payload exceeds 16 MiB cap";
            return false;
        }
        total += 4 + 4 + c.payload.size();
        if (total > kMaxStateBytes) {
            if (error) *error = "serialized state exceeds 16 MiB cap";
            return false;
        }
    }
    ByteWriter w;
    w.u32(kSaveStateMagic);
    w.u8(format_version);
    w.bytes(rom_key.data(), 16);
    w.u16(static_cast<std::uint16_t>(chunks.size()));
    for (const auto& c : chunks) {
        for (int i = 0; i < 4; ++i) w.u8(static_cast<std::uint8_t>(c.tag[i]));
        w.u32(static_cast<std::uint32_t>(c.payload.size()));
        w.bytes(c.payload);
    }
    const std::uint64_t full = fnv1a64(w.data().data(), w.data().size());
    w.u32(static_cast<std::uint32_t>(full & 0xFFFFFFFFu));
    out = w.data();
    return true;
}

bool deserialize_save_state(const std::uint8_t* data, std::size_t n,
                            const std::string& expected_rom_key,
                            std::uint8_t expected_format_version,
                            std::vector<SaveStateChunk>& out,
                            std::string* error) {
    if (n > kMaxStateBytes) {
        if (error) *error = "state file exceeds 16 MiB cap";
        return false;
    }
    if (n < 4 + 1 + 16 + 2 + kChecksumBytes) {
        if (error) *error = "save state truncated (short header)";
        return false;
    }
    if (!is_lower_hex_16(expected_rom_key)) {
        if (error) *error = "expected_rom_key must be 16 lowercase hex chars";
        return false;
    }
    const std::size_t body_len = n - kChecksumBytes;
    ByteReader tail(data + body_len, kChecksumBytes);
    const std::uint32_t stored = tail.u32();
    if (!tail.ok()) {
        if (error) *error = "save state truncated (checksum)";
        return false;
    }
    const std::uint64_t computed = fnv1a64(data, body_len);
    if (static_cast<std::uint32_t>(computed & 0xFFFFFFFFu) != stored) {
        if (error) *error = "save state checksum mismatch";
        return false;
    }
    ByteReader r(data, body_len);
    const std::uint32_t magic = r.u32();
    if (!r.ok() || magic != kSaveStateMagic) {
        if (error) *error = "save state bad magic";
        return false;
    }
    const std::uint8_t ver = r.u8();
    if (!r.ok() || ver != expected_format_version) {
        if (error) *error = "save state version mismatch";
        return false;
    }
    std::uint8_t key[16];
    if (!r.bytes(key, 16)) {
        if (error) *error = "save state truncated (rom key)";
        return false;
    }
    if (std::memcmp(key, expected_rom_key.data(), 16) != 0) {
        if (error) *error = "save state belongs to a different ROM";
        return false;
    }
    const std::uint16_t count = r.u16();
    if (!r.ok()) {
        if (error) *error = "save state truncated (chunk count)";
        return false;
    }
    if (count > kMaxChunks) {
        if (error) *error = "save state too many chunks";
        return false;
    }
    std::vector<SaveStateChunk> tmp;
    tmp.reserve(count);
    for (std::uint16_t i = 0; i < count; ++i) {
        SaveStateChunk c;
        if (!r.bytes(c.tag, 4)) {
            if (error) *error = "save state truncated (chunk tag)";
            return false;
        }
        const std::uint32_t len = r.u32();
        if (!r.ok()) {
            if (error) *error = "save state truncated (chunk length)";
            return false;
        }
        if (len > kMaxStateBytes) {
            if (error) *error = "save state chunk exceeds 16 MiB cap";
            return false;
        }
        if (static_cast<std::size_t>(len) > r.remaining()) {
            if (error) *error = "save state chunk length exceeds file";
            return false;
        }
        if (!r.bytes(c.payload, len)) {
            if (error) *error = "save state truncated (chunk payload)";
            return false;
        }
        // Duplicate tags are rejected; each subsystem writes its chunk once.
        if (find_chunk(tmp, c.tag) != nullptr) {
            if (error) *error = "save state has duplicate chunk tag";
            return false;
        }
        tmp.push_back(std::move(c));
    }
    if (r.remaining() != 0) {
        if (error) *error = "save state has trailing bytes";
        return false;
    }
    out = std::move(tmp);
    return true;
}

const SaveStateChunk* find_chunk(const std::vector<SaveStateChunk>& chunks,
                                 const char tag[4]) {
    for (const auto& c : chunks) {
        if (std::memcmp(c.tag, tag, 4) == 0) return &c;
    }
    return nullptr;
}

std::string save_state_path(const std::string& root,
                            const std::string& rom_key,
                            int slot) {
    if (root.empty()) return std::string();
    if (!is_lower_hex_16(rom_key)) return std::string();
    if (slot < 1 || slot > 4) return std::string();
    return root + "/" + rom_key + ".ss" + std::to_string(slot);
}

bool save_state_write_file(const std::string& path,
                           const std::vector<std::uint8_t>& bytes,
                           std::string* error) {
    if (bytes.size() > kMaxStateBytes) {
        if (error) *error = "refusing to write a state larger than 16 MiB";
        return false;
    }
    const std::size_t slash = path.rfind('/');
    if (slash == std::string::npos || slash == 0) {
        if (error) *error = "invalid path";
        return false;
    }
    const std::string dir = path.substr(0, slash);
    if (!mkdir_p(dir, error)) return false;
    const std::string tmp = path + ".tmp." + std::to_string(::getpid());

    // Same-directory exclusive create so a stray pre-existing file at the
    // temp path cannot be hijacked; on collision with EEXIST we fail rather
    // than truncate someone else's file.
    const int fd = ::open(tmp.c_str(), O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC, 0600);
    if (fd < 0) {
        if (error) *error = "open '" + tmp + "': " + std::strerror(errno);
        return false;
    }
    std::FILE* f = ::fdopen(fd, "wb");
    if (!f) {
        if (error) *error = "fdopen '" + tmp + "': " + std::strerror(errno);
        ::close(fd);
        ::unlink(tmp.c_str());
        return false;
    }
    const std::size_t wrote = std::fwrite(bytes.data(), 1, bytes.size(), f);
    const bool werr = std::ferror(f) != 0;
    const int close_rc = std::fclose(f);
    if (close_rc != 0 || werr || wrote != bytes.size()) {
        if (error) *error = "write '" + tmp + "' failed";
        ::unlink(tmp.c_str());
        return false;
    }
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        if (error) *error = "rename '" + tmp + "' -> '" + path + "': " + std::strerror(errno);
        ::unlink(tmp.c_str());
        return false;
    }
    return true;
}

bool save_state_read_file(const std::string& path,
                          std::vector<std::uint8_t>& out,
                          std::string* error) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) {
        if (error) *error = "open '" + path + "': " + std::strerror(errno);
        return false;
    }
    if (std::fseek(f, 0, SEEK_END) != 0) {
        if (error) *error = "fseek(END) failed on '" + path + "'";
        std::fclose(f);
        return false;
    }
    const long sz = std::ftell(f);
    if (sz < 0) {
        if (error) *error = "ftell failed on '" + path + "'";
        std::fclose(f);
        return false;
    }
    if (static_cast<std::uint64_t>(sz) > kMaxStateBytes) {
        if (error) *error = "state file exceeds 16 MiB cap";
        std::fclose(f);
        return false;
    }
    if (std::fseek(f, 0, SEEK_SET) != 0) {
        if (error) *error = "fseek(SET) failed on '" + path + "'";
        std::fclose(f);
        return false;
    }
    std::vector<std::uint8_t> local(static_cast<std::size_t>(sz));
    const std::size_t n = std::fread(local.data(), 1, local.size(), f);
    const bool rerr = std::ferror(f) != 0;
    std::fclose(f);
    if (rerr || n != local.size()) {
        if (error) *error = "short read '" + path + "'";
        return false;  // out is untouched
    }
    out.swap(local);
    return true;
}

std::string derive_state_key_from_rom_file(const std::uint8_t* bytes, std::size_t n) {
    // Non-cryptographic FNV-1a-64 over the exact ROM file bytes (header,
    // PRG, CHR, trainer: whatever the file contains). Suitable for telling
    // unrelated ROMs apart; not resistant to deliberate collision.
    const std::uint64_t h = fnv1a64(bytes, n);
    static const char* digits = "0123456789abcdef";
    std::string out(16, '0');
    for (int i = 0; i < 16; ++i) {
        const int shift = 4 * (15 - i);
        out[static_cast<std::size_t>(i)] =
            digits[static_cast<std::size_t>((h >> shift) & 0xF)];
    }
    return out;
}

}  // namespace bluenes
