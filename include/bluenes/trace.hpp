#ifndef BLUENES_TRACE_HPP
#define BLUENES_TRACE_HPP

#include <cstdint>
#include <cstdio>
#include <string>

namespace bluenes {

// Bounded, opt-in PPU/CPU diagnostic. Never logs ROM bytes, CHR bytes,
// nametable data, palette values, or sprite data. Only counts, register
// offsets, page indices, and dot totals.
class Trace {
public:
    Trace();

    // Enable trace output to the given path. Returns false on open failure.
    bool enable(const char* path, bool verbose = false);
    void disable();
    bool enabled() const;

    // Optional verbose flag: per-event lines (still values-free).
    bool verbose() const;

    // Register write events, keyed by the mirrored $2000-$2007 offset.
    void on_ppu_write(std::uint8_t reg, bool is_nametable, bool is_palette);
    // Palette writes, keyed by the 0..31 palette index. No value stored.
    void on_palette_write(std::uint8_t index);
    // Nametable write event, bucketed by the physical nametable index 0..1.
    void on_nametable_write(std::uint8_t physical_table);
    // CPU instruction retired at the given PC (only the page index and the
    // low byte masked to 0 are logged as a histogram bucket, never the
    // instruction bytes).
    void on_cpu_step(std::uint16_t pc);
    // One per frame: total CPU cycles and PPU dots since last frame.
    void on_frame(std::uint64_t cpu_cycles, std::uint64_t ppu_dots);

    // Flush the summary block. Safe to call multiple times.
    void flush_summary();

private:
    bool enabled_ = false;
    bool verbose_ = false;
    std::FILE* out_ = nullptr;
    std::string path_;

    // Write counts per mirrored PPU register ($2000..$2007).
    std::uint64_t ppu_writes_[8] = {};
    // Counts per palette index (0..31). Values are not recorded.
    std::uint64_t palette_writes_[32] = {};
    // Nametable write counts per physical table (0..1).
    std::uint64_t nametable_writes_[2] = {};
    // PC page coverage: 256 pages of 256 bytes, one bit each.
    std::uint64_t pc_pages_[4] = {};
    std::uint64_t cpu_steps_ = 0;
    std::uint64_t frames_ = 0;
    std::uint64_t first_cpu_cycles_ = 0;
    std::uint64_t last_cpu_cycles_ = 0;
    std::uint64_t first_ppu_dots_ = 0;
    std::uint64_t last_ppu_dots_ = 0;

    void emit(const char* fmt, ...);
};

}  // namespace bluenes

#endif  // BLUENES_TRACE_HPP