#include "bluenes/battery_store.hpp"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

namespace bluenes {

namespace {

constexpr std::uint64_t kFnvOffset = 1469598103934665603ULL;
constexpr std::uint64_t kFnvPrime = 1099511628211ULL;

std::string hex64(std::uint64_t v) {
    static const char* digits = "0123456789abcdef";
    std::string out(16, '0');
    for (int i = 15; i >= 0; --i) {
        out[static_cast<std::size_t>(i)] = digits[v & 0xF];
        v >>= 4;
    }
    return out;
}

bool mkdir_p(const std::string& path, std::string* error) {
    if (path.empty()) return false;
    std::string current;
    if (path[0] == '/') current = "/";
    std::size_t i = (path[0] == '/') ? 1 : 0;
    while (i <= path.size()) {
        const std::size_t next = path.find('/', i);
        const std::string part = (next == std::string::npos)
            ? path.substr(i)
            : path.substr(i, next - i);
        if (!part.empty()) {
            if (current.empty()) current = part;
            else if (current == "/") current += part;
            else current += "/" + part;
            struct stat st;
            if (stat(current.c_str(), &st) != 0) {
                if (mkdir(current.c_str(), 0755) != 0 && errno != EEXIST) {
                    if (error) {
                        *error = "mkdir failed for '" + current +
                                 "': " + std::strerror(errno);
                    }
                    return false;
                }
            }
        }
        if (next == std::string::npos) break;
        i = next + 1;
    }
    return true;
}

bool file_exists(const std::string& path, std::uint64_t& size_out) {
    struct stat st;
    if (stat(path.c_str(), &st) != 0) return false;
    if (!S_ISREG(st.st_mode)) {
        // Not a regular file (directory, device): treat as existing but
        // unusable; callers report it as an error rather than a missing file.
        size_out = 0;
        return true;
    }
    size_out = static_cast<std::uint64_t>(st.st_size);
    return true;
}

}  // namespace

BatteryStore::BatteryStore(std::string root) : root_(std::move(root)) {}

std::string BatteryStore::default_root() {
    const char* home = std::getenv("HOME");
    if (!home || home[0] == '\0') return std::string();
    return std::string(home) + "/.local/share/HodgkinsStudios/BLUENES";
}

std::string BatteryStore::key_for_prg(const std::vector<std::uint8_t>& prg_image) {
    std::uint64_t h = kFnvOffset;
    for (std::uint8_t b : prg_image) {
        h ^= static_cast<std::uint64_t>(b);
        h *= kFnvPrime;
    }
    return hex64(h);
}

std::string BatteryStore::path_for(const std::string& key) const {
    if (root_.empty()) return std::string();
    return root_ + "/" + key + ".sav";
}

const std::string& BatteryStore::root() const { return root_; }

BatteryStore::Status BatteryStore::load(const std::string& key,
                                        std::vector<std::uint8_t>& ram,
                                        std::string* error) const {
    if (root_.empty()) {
        if (error) *error = "save root is not configured";
        return Status::kNoRoot;
    }
    const std::string path = path_for(key);
    std::uint64_t existing_size = 0;
    if (!file_exists(path, existing_size)) {
        return Status::kNoFile;
    }
    // Validate the expected size against the file size.
    if (existing_size != ram.size()) {
        if (error) {
            *error = "save '" + path + "' has " +
                     std::to_string(existing_size) + " bytes, expected " +
                     std::to_string(ram.size());
        }
        return Status::kBadSize;
    }
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) {
        if (error) {
            *error = "open failed for '" + path + "': " + std::strerror(errno);
        }
        return Status::kIoError;
    }
    std::vector<std::uint8_t> buffer(ram.size());
    const std::size_t n = std::fread(buffer.data(), 1, buffer.size(), f);
    const bool read_err = std::ferror(f) != 0;
    std::fclose(f);
    if (read_err || n != buffer.size()) {
        if (error) {
            *error = "short read from '" + path + "'";
        }
        return Status::kIoError;
    }
    ram.swap(buffer);
    return Status::kOk;
}

BatteryStore::Status BatteryStore::save(const std::string& key,
                                        const std::vector<std::uint8_t>& ram,
                                        std::string* error) const {
    if (root_.empty()) {
        if (error) *error = "save root is not configured";
        return Status::kNoRoot;
    }
    if (!mkdir_p(root_, error)) {
        return Status::kIoError;
    }
    const std::string path = path_for(key);
    // Refuse to clobber an existing file of the wrong size. This is the
    // "never destroy a malformed or unrelated exact file" rule.
    std::uint64_t existing_size = 0;
    if (file_exists(path, existing_size)) {
        if (existing_size != ram.size()) {
            if (error) {
                *error = "refusing to overwrite '" + path + "' with " +
                         std::to_string(existing_size) + " existing bytes vs " +
                         std::to_string(ram.size()) + " new bytes";
            }
            return Status::kRefuseOverwrite;
        }
    }
    const std::string tmp = path + ".tmp." + std::to_string(::getpid());
    std::FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f) {
        if (error) {
            *error = "open failed for '" + tmp + "': " + std::strerror(errno);
        }
        return Status::kIoError;
    }
    const std::size_t n = std::fwrite(ram.data(), 1, ram.size(), f);
    const bool write_err = std::ferror(f) != 0;
    if (std::fclose(f) != 0) {
        if (error) {
            *error = "close failed for '" + tmp + "': " + std::strerror(errno);
        }
        std::remove(tmp.c_str());
        return Status::kIoError;
    }
    if (write_err || n != ram.size()) {
        if (error) *error = "short write to '" + tmp + "'";
        std::remove(tmp.c_str());
        return Status::kIoError;
    }
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        if (error) {
            *error = "rename failed '" + tmp + "' -> '" + path + "': " +
                     std::strerror(errno);
        }
        // Leave the temp file in place so nothing is lost; the caller can
        // recover or retry.
        return Status::kIoError;
    }
    return Status::kOk;
}

}  // namespace bluenes