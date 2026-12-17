#include "bluenes/read_trace.hpp"

#include <algorithm>
#include <cstdio>

namespace bluenes {

ReadTrace::ReadTrace() = default;

bool ReadTrace::open(const std::string& path) {
    close();
    out_ = std::fopen(path.c_str(), "wb");
    if (!out_) return false;
    enabled_ = true;
    recent_.clear();
    counts_2002_.clear();
    counts_4015_.clear();
    return true;
}

void ReadTrace::close() {
    if (out_) { flush(); std::fclose(out_); out_ = nullptr; }
    enabled_ = false;
}

bool ReadTrace::enabled() const { return enabled_; }

void ReadTrace::bump(std::vector<PcCount>& v, std::uint16_t pc) {
    for (auto& e : v) {
        if (e.pc == pc) { ++e.count; return; }
    }
    v.push_back({pc, 1});
}

void ReadTrace::on_read(std::uint16_t address, std::uint8_t value,
                        std::uint16_t opcode_pc,
                        std::uint64_t cpu_cycle,
                        std::uint64_t ppu_frame,
                        std::uint64_t ppu_dot_in_frame) {
    if (!enabled_) return;
    if (address == 0x4015) {
        bump(counts_4015_, opcode_pc);
    } else if (address >= 0x2000 && address < 0x4000 && (address & 7) == 2) {
        bump(counts_2002_, opcode_pc);
        address = 0x2002;  // canonicalize mirror
    } else {
        return;
    }
    recent_.push_back({address, value, opcode_pc, cpu_cycle, ppu_frame, ppu_dot_in_frame});
    if (recent_.size() > kRecentLimit) {
        // Drop oldest to keep the newest kRecentLimit entries.
        recent_.erase(recent_.begin(), recent_.begin() + (recent_.size() - kRecentLimit));
    }
}

void ReadTrace::flush() {
    if (!out_ || !enabled_) return;
    std::fprintf(out_, "--- read_trace ---\n");
    std::fprintf(out_, "counts $2002:\n");
    std::sort(counts_2002_.begin(), counts_2002_.end(),
              [](const PcCount& a, const PcCount& b) { return a.pc < b.pc; });
    for (const auto& e : counts_2002_) {
        std::fprintf(out_, "  pc=$%04X count=%llu\n",
                     static_cast<unsigned>(e.pc),
                     static_cast<unsigned long long>(e.count));
    }
    std::fprintf(out_, "counts $4015:\n");
    std::sort(counts_4015_.begin(), counts_4015_.end(),
              [](const PcCount& a, const PcCount& b) { return a.pc < b.pc; });
    for (const auto& e : counts_4015_) {
        std::fprintf(out_, "  pc=$%04X count=%llu\n",
                     static_cast<unsigned>(e.pc),
                     static_cast<unsigned long long>(e.count));
    }
    std::fprintf(out_, "recent reads (newest %zu of last %zu kept):\n",
                 recent_.size(), kRecentLimit);
    for (const auto& r : recent_) {
        std::fprintf(out_,
            "  addr=$%04X val=$%02X pc=$%04X cycle=%llu frame=%llu dot=%llu\n",
            static_cast<unsigned>(r.address),
            static_cast<unsigned>(r.value),
            static_cast<unsigned>(r.opcode_pc),
            static_cast<unsigned long long>(r.cpu_cycle),
            static_cast<unsigned long long>(r.ppu_frame),
            static_cast<unsigned long long>(r.ppu_dot));
    }
    std::fflush(out_);
}

}  // namespace bluenes
