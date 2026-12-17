#include "bluenes/core.hpp"
#include "bluenes/cartridge.hpp"

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace {

int failures = 0;
void check(bool cond, const std::string& msg) {
    if (!cond) { std::cerr << "FAIL: " << msg << "\n"; ++failures; }
}

// Synthetic 32 KiB NROM: at $8000, JMP $8000 (3 CPU cycles, never halts,
// no flags, no writes). Reset vector points to $8000. That is the purest
// stable cycle source for phase accounting.
std::vector<std::uint8_t> make_jmp_loop_rom() {
    std::vector<std::uint8_t> img;
    img.reserve(16 + 32 * 1024 + 8 * 1024);
    img.push_back('N'); img.push_back('E'); img.push_back('S'); img.push_back(0x1A);
    img.push_back(2); img.push_back(1);
    img.push_back(0x00); img.push_back(0x00);
    for (int i = 0; i < 8; ++i) img.push_back(0);
    std::vector<std::uint8_t> prg(32 * 1024, 0xEA);
    prg[0] = 0x4C; prg[1] = 0x00; prg[2] = 0x80;   // JMP $8000
    prg[0x7FFC] = 0x00; prg[0x7FFD] = 0x80;         // reset -> $8000
    img.insert(img.end(), prg.begin(), prg.end());
    for (int i = 0; i < 8 * 1024; ++i) img.push_back(0);
    return img;
}

bool write_file(const std::string& path, const std::vector<std::uint8_t>& v) {
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    const std::size_t n = std::fwrite(v.data(), 1, v.size(), f);
    std::fclose(f);
    return n == v.size();
}

// RAII temp directory: mkdtemp at construction, recursive unlink+rmdir at
// destruction. No shell invocation.
class TempDir {
public:
    TempDir() {
        char tmpl[] = "/tmp/bluenes_phase_XXXXXX";
        char* d = ::mkdtemp(tmpl);
        if (d) path_ = d;
    }
    ~TempDir() {
        if (path_.empty()) return;
        DIR* dir = ::opendir(path_.c_str());
        if (dir) {
            while (struct dirent* e = ::readdir(dir)) {
                const std::string name = e->d_name;
                if (name == "." || name == "..") continue;
                const std::string full = path_ + "/" + name;
                ::unlink(full.c_str());
            }
            ::closedir(dir);
        }
        ::rmdir(path_.c_str());
    }
    const std::string& path() const { return path_; }
private:
    std::string path_;
};

void test_phase_tracks_every_frame() {
    TempDir dir;
    if (dir.path().empty()) { check(false, "temp dir"); return; }
    const std::string rom = dir.path() + "/jmp.nes";
    check(write_file(rom, make_jmp_loop_rom()), "write jmp rom");

    bluenes::Core c;
    c.reset();
    std::string err;
    check(c.load_rom_file(rom, &err), "load rom: " + err);
    c.reset();
    check(!c.cpu().halted(), "cpu not halted after reset");

    // Baseline: total PPU dots advanced from here. Since the JMP loop emits
    // only whole 3-cycle instructions, cpu_cycles increments in steps of 3
    // between instruction boundaries; a run_frame return can land mid
    // instruction? No: run_frame returns only when ppu_frames_ changes,
    // which happens inside step_ppu_dots during an instruction's PPU
    // advance, so the CPU has already consumed whole instructions at the
    // moment of return. The residual dot-in-frame is what is left after the
    // last instruction's dots, in [0, 8] because each instruction is 9 dots
    // and the loop is deterministic; the bound 0..8 is generous.
    const std::uint64_t c0 = c.cpu_cycles();
    const std::uint64_t f0 = c.ppu_frames();
    constexpr std::uint64_t kDotsPerFrame = 89342;
    for (int frame = 1; frame <= 30; ++frame) {
        c.run_frame();
        const std::uint64_t frames = c.ppu_frames() - f0;
        check(frames == static_cast<std::uint64_t>(frame),
              "exactly one frame advanced per run_frame");
        const std::int64_t residual =
            static_cast<std::int64_t>(c.cpu_cycles() - c0) * 3 -
            static_cast<std::int64_t>(frames) * static_cast<std::int64_t>(kDotsPerFrame);
        check(residual >= 0 && residual <= 8,
              "phase residual in 0..8 at frame " + std::to_string(frame) +
              " (got " + std::to_string(residual) + ")");
    }
}

void test_mixed_schedules() {
    TempDir dir;
    if (dir.path().empty()) { check(false, "temp dir"); return; }
    const std::string rom = dir.path() + "/jmp.nes";
    check(write_file(rom, make_jmp_loop_rom()), "write jmp rom");

    constexpr std::uint64_t kDotsPerFrame = 89342;

    // Path A: 2 frames, then 30000 CPU cycles (which crosses exactly one
    // full frame because 30000*3 = 90000 > 89342), then 2 frames -> 5 total.
    bluenes::Core a;
    a.reset();
    std::string err;
    check(a.load_rom_file(rom, &err), "load a: " + err);
    a.reset();
    const std::uint64_t a_c0 = a.cpu_cycles();
    const std::uint64_t a_f0 = a.ppu_frames();
    a.run_frame();
    a.run_frame();
    a.run_cpu_cycles(30000);
    a.run_frame();
    a.run_frame();
    check(a.ppu_frames() - a_f0 == 5, "path A advanced 5 frames");
    const std::int64_t a_residual =
        static_cast<std::int64_t>(a.cpu_cycles() - a_c0) * 3 -
        static_cast<std::int64_t>(a.ppu_frames() - a_f0) * static_cast<std::int64_t>(kDotsPerFrame);
    check(a_residual >= 0 && a_residual <= 8, "path A residual 0..8");

    // Path B: 1 frame, 15000 cycles (well under one frame of dots; does not
    // cross a frame boundary), 1 frame, 15000 cycles, then 2 frames -> 4
    // from frame() calls plus whatever run_cpu_cycles did not cross. Assert
    // each run_frame advances exactly one and the residual at each frame
    // boundary is in 0..8. The 15000-cycle slices do not force a frame.
    bluenes::Core b;
    b.reset();
    check(b.load_rom_file(rom, &err), "load b: " + err);
    b.reset();
    const std::uint64_t b_c0 = b.cpu_cycles();
    const std::uint64_t b_f0 = b.ppu_frames();
    b.run_frame();
    check(b.ppu_frames() - b_f0 == 1, "path B frame 1");
    b.run_cpu_cycles(15000);
    const std::int64_t r1 =
        static_cast<std::int64_t>(b.cpu_cycles() - b_c0) * 3 -
        static_cast<std::int64_t>(b.ppu_frames() - b_f0) * static_cast<std::int64_t>(kDotsPerFrame);
    check(r1 >= 45000 && r1 <= 45008,
          "path B residual after 15000 cycles is 45000..45008");
    b.run_frame();
    check(b.ppu_frames() - b_f0 == 2, "path B frame 2");
    b.run_cpu_cycles(15000);
    const std::int64_t r2 =
        static_cast<std::int64_t>(b.cpu_cycles() - b_c0) * 3 -
        static_cast<std::int64_t>(b.ppu_frames() - b_f0) * static_cast<std::int64_t>(kDotsPerFrame);
    check(r2 >= 45000 && r2 <= 45008,
          "path B residual after 2nd 15000 cycles is 45000..45008");
    b.run_frame();
    check(b.ppu_frames() - b_f0 == 3, "path B frame 3");
    b.run_frame();
    check(b.ppu_frames() - b_f0 == 4, "path B frame 4");
}

}  // namespace

int main() {
    test_phase_tracks_every_frame();
    test_mixed_schedules();
    if (failures != 0) {
        std::cerr << "timing_phase_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "timing_phase_test: PASS\n";
    return 0;
}
