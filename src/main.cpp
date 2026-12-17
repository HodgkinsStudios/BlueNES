#include "bluenes/core.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace {

struct PadEvent {
    std::uint64_t frame = 0;
    std::uint8_t mask = 0;
};

void print_usage(std::ostream& out) {
    out << "bluenes - clean-room NES emulator (PASS 2C-3A + input)\n"
        << "Usage: bluenes [options]\n"
        << "Options:\n"
        << "  --help             Show this message and exit\n"
        << "  --version          Show version and exit\n"
        << "  --frames N         Run N headless PPU frames (CPU steps in loop)\n"
        << "  --cycles N         Run N CPU cycles (or until CPU halts)\n"
        << "  --rom PATH         Load an iNES 1.0 mapper 0 (NROM) image\n"
        << "  --info             Print loaded cartridge info and exit\n"
        << "  --dump-ppm PATH    After stepping, write the framebuffer as PPM\n"
        << "  --trace PATH       Write a bounded PPU/CPU diagnostic trace\n"
        << "  --trace-verbose    Add per-event trace lines (still values-free)\n"
        << "  --pad-frame F:H    Set pad mask H at zero-based frame F\n"
        << "                     Bits: A=1 B=2 Select=4 Start=8\n"
        << "                           Up=10 Down=20 Left=40 Right=80\n"
        << "                     Repeatable; state persists until next event.\n"
        << "  --dump-ram PATH    After stepping, dump 2 KiB CPU RAM ($0000-$07FF)\n";
}

bool parse_pad_event(const std::string& s, PadEvent& out) {
    const std::size_t colon = s.find(':');
    if (colon == std::string::npos) return false;
    const std::string fpart = s.substr(0, colon);
    const std::string hpart = s.substr(colon + 1);
    if (fpart.empty() || hpart.empty()) return false;
    char* end = nullptr;
    const unsigned long long f = std::strtoull(fpart.c_str(), &end, 10);
    if (end == fpart.c_str() || *end != '\0') return false;
    end = nullptr;
    const unsigned long long h = std::strtoull(hpart.c_str(), &end, 16);
    if (end == hpart.c_str() || *end != '\0') return false;
    out.frame = static_cast<std::uint64_t>(f);
    out.mask = static_cast<std::uint8_t>(h & 0xFF);
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    bluenes::Core core;

    std::uint64_t frames = 0;
    std::uint64_t cycles = 0;
    bool have_cycles = false;
    std::string rom_path;
    bool have_rom = false;
    bool info_only = false;
    std::string dump_ppm_path;
    std::string dump_ram_path;
    std::string trace_path;
    std::string read_trace_path;
    int read_trace_window = 2;
    bool trace_verbose = false;
    std::vector<PadEvent> pad_events;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            print_usage(std::cout);
            return 0;
        }
        if (arg == "--version") {
            std::cout << "bluenes " << bluenes::Core::version() << "\n";
            return 0;
        }
        if (arg == "--info") {
            info_only = true;
            continue;
        }
        if (arg == "--frames") {
            if (i + 1 >= argc) {
                std::cerr << "error: --frames requires a value\n";
                return 2;
            }
            frames = static_cast<std::uint64_t>(std::strtoull(argv[++i], nullptr, 10));
            continue;
        }
        if (arg == "--cycles") {
            if (i + 1 >= argc) {
                std::cerr << "error: --cycles requires a value\n";
                return 2;
            }
            cycles = static_cast<std::uint64_t>(std::strtoull(argv[++i], nullptr, 10));
            have_cycles = true;
            continue;
        }
        if (arg == "--rom") {
            if (i + 1 >= argc) {
                std::cerr << "error: --rom requires a path\n";
                return 2;
            }
            rom_path = argv[++i];
            have_rom = true;
            continue;
        }
        if (arg == "--dump-ppm") {
            if (i + 1 >= argc) {
                std::cerr << "error: --dump-ppm requires a path\n";
                return 2;
            }
            dump_ppm_path = argv[++i];
            continue;
        }
        if (arg == "--dump-ram") {
            if (i + 1 >= argc) {
                std::cerr << "error: --dump-ram requires a path\n";
                return 2;
            }
            dump_ram_path = argv[++i];
            continue;
        }
        if (arg == "--trace") {
            if (i + 1 >= argc) {
                std::cerr << "error: --trace requires a path\n";
                return 2;
            }
            trace_path = argv[++i];
            continue;
        }
        if (arg == "--trace-verbose") {
            trace_verbose = true;
            continue;
        }
        if (arg == "--read-trace") {
            if (i + 1 >= argc) {
                std::cerr << "error: --read-trace requires a path\n";
                return 2;
            }
            read_trace_path = argv[++i];
            continue;
        }
        if (arg == "--read-trace-window") {
            if (i + 1 >= argc) {
                std::cerr << "error: --read-trace-window requires a value\n";
                return 2;
            }
            read_trace_window = static_cast<int>(std::strtoll(argv[++i], nullptr, 10));
            continue;
        }
        if (arg == "--pad-frame") {
            if (i + 1 >= argc) {
                std::cerr << "error: --pad-frame requires FRAME:HEX\n";
                return 2;
            }
            PadEvent ev;
            if (!parse_pad_event(argv[++i], ev)) {
                std::cerr << "error: --pad-frame expects FRAME:HEX (hex mask)\n";
                return 2;
            }
            pad_events.push_back(ev);
            continue;
        }
        std::cerr << "error: unknown argument '" << arg << "'\n";
        print_usage(std::cerr);
        return 2;
    }

    if (have_rom) {
        std::string error;
        if (!core.load_rom_file(rom_path, &error)) {
            std::cerr << "error: failed to load ROM '" << rom_path << "': "
                      << error << "\n";
            return 3;
        }
    }

    core.reset();
    if (core.battery_blocked()) {
        std::cerr << "warning: battery save blocked: " << core.battery_last_error()
                  << "\n";
    }

    if (!trace_path.empty()) {
        if (!core.enable_trace(trace_path.c_str(), trace_verbose)) {
            std::cerr << "error: failed to open trace '" << trace_path << "'\n";
            return 5;
        }
    }

    if (info_only) {
        const auto& c = core.cartridge();
        std::cout << "rom_path=" << core.rom_path() << "\n"
                  << "loaded=" << (c.loaded() ? "yes" : "no") << "\n"
                  << "mapper=" << static_cast<int>(c.mapper()) << "\n"
                  << "prg_banks_16k=" << static_cast<int>(c.prg_banks_16k()) << "\n"
                  << "chr_banks_8k=" << static_cast<int>(c.chr_banks_8k()) << "\n"
                  << "mirroring=" << (c.mirroring_vertical() ? "vertical" : "horizontal") << "\n"
                  << "chr_is_ram=" << (c.chr_is_ram() ? "yes" : "no") << "\n"
                  << "battery=" << (c.has_battery() ? "yes" : "no") << "\n";
        core.disable_trace();
        return 0;
    }

    // Sort pad events by frame, keeping insertion order for equal frames.
    std::stable_sort(pad_events.begin(), pad_events.end(),
                     [](const PadEvent& a, const PadEvent& b) {
                         return a.frame < b.frame;
                     });

    std::size_t next_event = 0;
    const bool read_trace_wanted = !read_trace_path.empty();
    const std::uint64_t read_trace_start =
        (frames > static_cast<std::uint64_t>(read_trace_window))
            ? (frames - static_cast<std::uint64_t>(read_trace_window))
            : 0;
    for (std::uint64_t f = 0; f < frames; ++f) {
        if (read_trace_wanted && f == read_trace_start) {
            if (!core.open_read_trace(read_trace_path)) {
                std::cerr << "error: failed to open read trace '"
                          << read_trace_path << "'\n";
                return 5;
            }
        }
        while (next_event < pad_events.size() && pad_events[next_event].frame == f) {
            core.set_pad_mask(pad_events[next_event].mask);
            ++next_event;
        }
        core.run_frame();
    }
    if (read_trace_wanted) {
        core.close_read_trace();
    }


    std::uint64_t used = 0;
    if (have_cycles) {
        used = core.run_cpu_cycles(cycles);
    }

    std::cout << "bluenes: frames=" << frames
              << " cpu_cycles=" << core.cpu_cycles()
              << " cpu_cycles_requested=" << (have_cycles ? cycles : 0)
              << " cpu_cycles_used=" << used
              << " cpu_halted=" << (core.cpu().halted() ? "yes" : "no")
              << " ppu_frames=" << core.ppu_frames()
              << " loaded=" << (core.cartridge().loaded() ? "yes" : "no")
              << "\n";
    if (core.cpu().halted()) {
        std::cout << "cpu_halt_reason=" << core.cpu().halt_detail() << "\n";
    }

    if (!dump_ppm_path.empty()) {
        if (!core.ppu().framebuffer().write_ppm(dump_ppm_path.c_str())) {
            std::cerr << "error: failed to write PPM '" << dump_ppm_path << "'\n";
            core.disable_trace();
            return 4;
        }
        std::cout << "dump_ppm=" << dump_ppm_path << "\n";
    }
    if (!dump_ram_path.empty()) {
        std::FILE* rf = std::fopen(dump_ram_path.c_str(), "wb");
        if (!rf) {
            std::cerr << "error: failed to open RAM dump '" << dump_ram_path << "'\n";
            core.disable_trace();
            return 7;
        }
        bool write_ok = true;
        for (std::uint16_t a = 0; a < 0x0800; ++a) {
            const std::uint8_t v = core.bus().read(a);
            if (std::fputc(static_cast<int>(v), rf) == EOF) { write_ok = false; break; }
        }
        std::fclose(rf);
        if (!write_ok) {
            std::cerr << "error: failed to write RAM dump '" << dump_ram_path << "'\n";
            core.disable_trace();
            return 7;
        }
        std::cout << "dump_ram=" << dump_ram_path << "\n";
    }

    core.disable_trace();
    const auto flush_status = core.flush_battery();
    if (core.cartridge().has_battery() && core.cartridge().has_prg_ram()) {
        if (flush_status == bluenes::BatteryStore::Status::kRefuseOverwrite) {
            std::cerr << "error: battery save refused (mismatched existing file): "
                      << core.battery_last_error() << "\n";
            core.disable_trace();
            return 6;
        }
        if (flush_status != bluenes::BatteryStore::Status::kOk) {
            std::cerr << "error: battery save failed: "
                      << core.battery_last_error() << "\n";
            core.disable_trace();
            return 6;
        }
    }
    return 0;
}