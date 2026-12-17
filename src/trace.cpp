#include "bluenes/trace.hpp"

#include <cstdarg>

namespace bluenes {

Trace::Trace() = default;

bool Trace::enable(const char* path, bool verbose) {
    if (enabled_) disable();
    out_ = std::fopen(path, "wb");
    if (!out_) return false;
    enabled_ = true;
    verbose_ = verbose;
    path_ = path;
    emit("bluenes trace begin\n");
    return true;
}

void Trace::disable() {
    if (out_) {
        flush_summary();
        std::fclose(out_);
        out_ = nullptr;
    }
    enabled_ = false;
}

bool Trace::enabled() const { return enabled_; }
bool Trace::verbose() const { return verbose_; }

void Trace::emit(const char* fmt, ...) {
    if (!out_) return;
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(out_, fmt, ap);
    va_end(ap);
}

void Trace::on_ppu_write(std::uint8_t reg, bool is_nametable, bool is_palette) {
    if (!enabled_) return;
    const std::uint8_t r = static_cast<std::uint8_t>(reg & 0x07);
    ++ppu_writes_[r];
    if (is_nametable) {
        // Physical table index is bucketed by the caller.
    }
    if (is_palette) {
        // Palette index is bucketed by on_palette_write.
    }
    if (verbose_) {
        emit("ppu_write reg=%u nametable=%d palette=%d\n",
             static_cast<unsigned>(r), is_nametable ? 1 : 0, is_palette ? 1 : 0);
    }
}

void Trace::on_palette_write(std::uint8_t index) {
    if (!enabled_) return;
    ++palette_writes_[index & 0x1F];
}

void Trace::on_nametable_write(std::uint8_t physical_table) {
    if (!enabled_) return;
    ++nametable_writes_[physical_table & 0x01];
}

void Trace::on_cpu_step(std::uint16_t pc) {
    if (!enabled_) return;
    ++cpu_steps_;
    const std::uint8_t page = static_cast<std::uint8_t>(pc >> 8);
    pc_pages_[page >> 6] |= (std::uint64_t(1) << (page & 63));
}

void Trace::on_frame(std::uint64_t cpu_cycles, std::uint64_t ppu_dots) {
    if (!enabled_) return;
    if (frames_ == 0) {
        first_cpu_cycles_ = cpu_cycles;
        first_ppu_dots_ = ppu_dots;
    }
    last_cpu_cycles_ = cpu_cycles;
    last_ppu_dots_ = ppu_dots;
    ++frames_;
    if (verbose_) {
        emit("frame n=%llu cpu_cycles=%llu ppu_dots=%llu\n",
             static_cast<unsigned long long>(frames_),
             static_cast<unsigned long long>(cpu_cycles),
             static_cast<unsigned long long>(ppu_dots));
    }
}

void Trace::flush_summary() {
    if (!enabled_) return;
    emit("--- summary ---\n");
    emit("frames=%llu cpu_steps=%llu\n",
         static_cast<unsigned long long>(frames_),
         static_cast<unsigned long long>(cpu_steps_));
    emit("cpu_cycles_first=%llu cpu_cycles_last=%llu\n",
         static_cast<unsigned long long>(first_cpu_cycles_),
         static_cast<unsigned long long>(last_cpu_cycles_));
    emit("ppu_dots_first=%llu ppu_dots_last=%llu\n",
         static_cast<unsigned long long>(first_ppu_dots_),
         static_cast<unsigned long long>(last_ppu_dots_));

    emit("ppu_writes:");
    for (int i = 0; i < 8; ++i) {
        emit(" $200%d=%llu", i, static_cast<unsigned long long>(ppu_writes_[i]));
    }
    emit("\n");

    emit("palette_writes:");
    for (int i = 0; i < 32; ++i) {
        if (palette_writes_[i] != 0) {
            emit(" $3F%02X=%llu", i, static_cast<unsigned long long>(palette_writes_[i]));
        }
    }
    emit("\n");

    emit("nametable_writes: table0=%llu table1=%llu\n",
         static_cast<unsigned long long>(nametable_writes_[0]),
         static_cast<unsigned long long>(nametable_writes_[1]));

    int pages_hit = 0;
    std::uint32_t first_page = 0xFFFFFFFFu;
    std::uint32_t last_page = 0;
    for (int page = 0; page < 256; ++page) {
        if (pc_pages_[page >> 6] & (std::uint64_t(1) << (page & 63))) {
            ++pages_hit;
            if (first_page == 0xFFFFFFFFu) first_page = static_cast<std::uint32_t>(page);
            last_page = static_cast<std::uint32_t>(page);
        }
    }
    emit("pc_pages_hit=%d first_page=$%02X00 last_page=$%02X00\n",
         pages_hit,
         static_cast<unsigned>(first_page == 0xFFFFFFFFu ? 0 : first_page),
         static_cast<unsigned>(last_page));
    emit("bluenes trace end\n");
    std::fflush(out_);
}

}  // namespace bluenes