#ifndef BLUENES_SAVE_STATE_FILE_HPP
#define BLUENES_SAVE_STATE_FILE_HPP

#include <cstdint>
#include <string>
#include <vector>

namespace bluenes {

// File-format framing for save states: magic, version, ROM key, a chunk
// list, and a trailing checksum. This layer knows nothing about CPU/PPU
// fields; the Core serialization layer produces and consumes the payload
// bytes for each subsystem.

constexpr std::uint8_t kSaveStateFormatVersion = 1;
// Four-byte magic on disk is "BLNS": 0x42, 0x4C, 0x4E, 0x53. The 32-bit
// constant is the little-endian reading of those bytes.
constexpr std::uint32_t kSaveStateMagic = 0x534E4C42U;

struct SaveStateChunk {
    char tag[4] = {0, 0, 0, 0};
    std::vector<std::uint8_t> payload;
};

// Framing helpers. `serialize` produces the full file bytes (header +
// chunks + checksum). `deserialize` validates magic, version, ROM key
// match, per-chunk boundaries, and the trailing checksum, and returns the
// chunk list. It does not interpret payloads.
bool serialize_save_state(const std::string& rom_key,
                          std::uint8_t format_version,
                          const std::vector<SaveStateChunk>& chunks,
                          std::vector<std::uint8_t>& out,
                          std::string* error);

bool deserialize_save_state(const std::uint8_t* data, std::size_t n,
                            const std::string& expected_rom_key,
                            std::uint8_t expected_format_version,
                            std::vector<SaveStateChunk>& out,
                            std::string* error);

// Retrieve a chunk by tag from a parsed list, or nullptr if absent.
const SaveStateChunk* find_chunk(const std::vector<SaveStateChunk>& chunks,
                                 const char tag[4]);

// Derive the 16-hex state-key from the exact ROM file bytes (header, PRG,
// CHR, trainer: whatever the file contains). Non-cryptographic FNV-1a-64;
// suitable for distinguishing unrelated ROMs, not for resisting deliberate
// collisions.
std::string derive_state_key_from_rom_file(const std::uint8_t* bytes, std::size_t n);

// Path for a given ROM key and slot (1..4). Returns empty on invalid slot.
std::string save_state_path(const std::string& root,
                            const std::string& rom_key,
                            int slot);

// Atomic file write: temp in the same directory, then rename over target.
// Creates the root directory if needed.
bool save_state_write_file(const std::string& path,
                           const std::vector<std::uint8_t>& bytes,
                           std::string* error);

// Read the whole file into bytes. Returns false on I/O failure.
bool save_state_read_file(const std::string& path,
                          std::vector<std::uint8_t>& out,
                          std::string* error);

}  // namespace bluenes

#endif  // BLUENES_SAVE_STATE_FILE_HPP