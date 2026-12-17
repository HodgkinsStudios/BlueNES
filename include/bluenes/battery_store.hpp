#ifndef BLUENES_BATTERY_STORE_HPP
#define BLUENES_BATTERY_STORE_HPP

#include <cstdint>
#include <string>
#include <vector>

namespace bluenes {

// Standalone battery-backed PRG RAM persistence.
//
// Default root: $HOME/.local/share/HodgkinsStudios/BLUENES
// Per-ROM file: <root>/<fnv1a64-of-PRG-hex>.sav
//
// No writes happen beside the ROM. Nothing is deleted or overwritten unless
// the existing file at the target path passes size validation.
class BatteryStore {
public:
    enum class Status {
        kOk = 0,
        kNoFile,           // target does not exist; caller keeps zeroed RAM
        kBadSize,          // file exists but payload size != expected
        kIoError,          // open/read/write/rename failure
        kRefuseOverwrite,  // existing file at target failed validation
        kNoRoot            // root is empty (HOME unset or not configured)
    };

    // Construct with an explicit root directory. Tests inject an isolated
    // directory; production uses default_root().
    explicit BatteryStore(std::string root);

    // Compute the default root from $HOME. Returns an empty string when
    // HOME is unset or empty.
    static std::string default_root();

    // FNV-1a 64-bit digest of the given PRG image, rendered as 16 lowercase
    // hex characters. Purpose: stable, collision-resistant-enough per-ROM
    // key for save file naming.
    static std::string key_for_prg(const std::vector<std::uint8_t>& prg_image);

    // Load the save for `key` into `ram` (resizing `ram` to the file size
    // on success). Returns kNoFile if the file does not exist. Returns
    // kBadSize if the file exists with a size different from `ram.size()`.
    // Never modifies `ram` on failure.
    Status load(const std::string& key,
                std::vector<std::uint8_t>& ram,
                std::string* error) const;

    // Save `ram` under `key`. Refuses to overwrite an existing file whose
    // size differs from `ram.size()` (kRefuseOverwrite). Uses an atomic
    // rename within the same directory.
    Status save(const std::string& key,
                const std::vector<std::uint8_t>& ram,
                std::string* error) const;

    // Path the module uses for the given key, for diagnostics and tests.
    std::string path_for(const std::string& key) const;

    const std::string& root() const;

private:
    std::string root_;
};

}  // namespace bluenes

#endif  // BLUENES_BATTERY_STORE_HPP