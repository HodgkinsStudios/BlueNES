#ifndef BLUENES_READ_TRACE_HPP
#define BLUENES_READ_TRACE_HPP

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace bluenes {

// Opt-in read-side diagnostic. Independent of Trace. Records exact-PC
// counts and a bounded recent-read log for reads of PPU register $2002
// (mirrored across $2000-$3FFF, offset 2) and APU $4015. Values come from
// the read that actually happened; no extra bus access is performed.
class ReadTrace {
public:
    ReadTrace();

    bool open(const std::string& path);
    void close();
    bool enabled() const;

    // Sample one read. `opcode_pc` is the PC of the instruction that issued
    // the read (captured by the Core before cpu_.step()). `value` is what
    // the CPU received. Called only when enabled.
    void on_read(std::uint16_t address, std::uint8_t value,
                 std::uint16_t opcode_pc,
                 std::uint64_t cpu_cycle,
                 std::uint64_t ppu_frame,
                 std::uint64_t ppu_dot_in_frame);

    // Emit summary: per-opcode-PC counts for each of $2002 and $4015, and
    // the newest reads (up to `recent_limit`) with all fields.
    void flush();

private:
    struct Read {
        std::uint16_t address;
        std::uint8_t value;
        std::uint16_t opcode_pc;
        std::uint64_t cpu_cycle;
        std::uint64_t ppu_frame;
        std::uint64_t ppu_dot;
    };
    bool enabled_ = false;
    std::FILE* out_ = nullptr;
    static constexpr std::size_t kRecentLimit = 2048;
    std::vector<Read> recent_;
    // Exact PC -> count for $2002 and $4015. Sorted by PC for output.
    struct PcCount { std::uint16_t pc; std::uint64_t count; };
    std::vector<PcCount> counts_2002_;
    std::vector<PcCount> counts_4015_;
    void bump(std::vector<PcCount>& v, std::uint16_t pc);
};

}  // namespace bluenes

#endif  // BLUENES_READ_TRACE_HPP
