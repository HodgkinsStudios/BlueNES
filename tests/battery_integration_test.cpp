#include "bluenes/battery_store.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace {

int failures = 0;

void check(bool cond, const std::string& msg) {
    if (!cond) {
        std::cerr << "FAIL: " << msg << "\n";
        ++failures;
    }
}

// Locate the bluenes binary next to the test binary. CMake builds them in
// the same directory for the default generator, so argv[0]'s directory is
// a reliable locator here.
std::string binary_path() {
    std::string self;
    std::FILE* f = std::fopen("/proc/self/cmdline", "rb");
    if (f) {
        char buf[4096] = {};
        const std::size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
        std::fclose(f);
        for (std::size_t i = 0; i < n; ++i) {
            if (buf[i] == '\0') {
                self.assign(buf, i);
                break;
            }
        }
    }
    const std::size_t slash = self.rfind('/');
    if (slash == std::string::npos) return "bluenes";
    return self.substr(0, slash + 1) + "bluenes";
}

std::string make_temp_root() {
    std::string tmpl = "/tmp/bluenes_batt_int_XXXXXX";
    std::vector<char> buf(tmpl.begin(), tmpl.end());
    buf.push_back('\0');
    char* d = ::mkdtemp(buf.data());
    if (!d) return std::string();
    return std::string(d);
}

void write_file(const std::string& path, const std::vector<std::uint8_t>& data) {
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return;
    std::fwrite(data.data(), 1, data.size(), f);
    std::fclose(f);
}

bool file_exists(const std::string& path) {
    struct stat st;
    return stat(path.c_str(), &st) == 0;
}

// Synthetic MMC1 battery image: 8 PRG banks of 16 KiB, CHR RAM, battery bit
// set, mapper 1. PRG bank 7 is the fixed last bank after reset; we place a
// tiny program there that writes a known byte to $6000 then loops, so the
// battery RAM ends up with that byte and a later run can be checked.
std::vector<std::uint8_t> make_battery_mmc1() {
    std::vector<std::uint8_t> img;
    const int prg_banks = 8;
    img.reserve(16 + prg_banks * 16 * 1024);
    img.push_back('N'); img.push_back('E');
    img.push_back('S'); img.push_back(0x1A);
    img.push_back(static_cast<std::uint8_t>(prg_banks));
    img.push_back(0);      // CHR RAM
    img.push_back(0x12);   // mapper 1 low nibble, battery set
    img.push_back(0x00);
    for (int i = 0; i < 8; ++i) img.push_back(0);

    for (int bank = 0; bank < prg_banks; ++bank) {
        for (int i = 0; i < 16 * 1024; ++i) {
            img.push_back(static_cast<std::uint8_t>(bank));
        }
    }
    // Program in bank 7 at CPU $C000. MMC1B: PRG register 0x00 (bit 4
    // clear) enables WRAM, which is the reset value, so no register write
    // is needed.
    //   INC $6000       -> EE 00 60
    //   JMP $C003       -> 4C 03 C0
    // The JMP-to-self prevents re-entry into INC within a run; a fresh run
    // starts at $C000 again and increments once more.
    const std::size_t bank7 = 16 + 7u * 16u * 1024u;
    img[bank7 + 0x0000] = 0xEE;  // INC $6000
    img[bank7 + 0x0001] = 0x00;
    img[bank7 + 0x0002] = 0x60;
    img[bank7 + 0x0003] = 0x4C;  // JMP $C003
    img[bank7 + 0x0004] = 0x03;
    img[bank7 + 0x0005] = 0xC0;
    // Reset vector -> $C000.
    img[bank7 + 0x3FFC] = 0x00;
    img[bank7 + 0x3FFD] = 0xC0;
    return img;
}

// Synthetic nonbattery NROM: 32 KiB PRG, 8 KiB CHR, mapper 0, battery bit
// clear. The program is a single JMP-to-self at $8000; no PRG RAM exists.
std::vector<std::uint8_t> make_nonbattery_nrom() {
    std::vector<std::uint8_t> img;
    img.reserve(16 + 32 * 1024 + 8 * 1024);
    img.push_back('N'); img.push_back('E');
    img.push_back('S'); img.push_back(0x1A);
    img.push_back(2); img.push_back(1);
    img.push_back(0x00); img.push_back(0x00);
    for (int i = 0; i < 8; ++i) img.push_back(0);
    std::vector<std::uint8_t> prg(32 * 1024, 0xEA);
    prg[0x0000] = 0x4C; prg[0x0001] = 0x00; prg[0x0002] = 0x80;
    prg[0x7FFC] = 0x00; prg[0x7FFD] = 0x80;
    img.insert(img.end(), prg.begin(), prg.end());
    for (int i = 0; i < 8 * 1024; ++i) img.push_back(0);
    return img;
}

// Run the CLI in a child process with the given HOME and arguments, wait
// for exit, return exit code.
int run_cli(const std::string& home, const std::vector<std::string>& args) {
    std::string exe = binary_path();
    std::vector<char*> argv;
    argv.push_back(const_cast<char*>(exe.c_str()));
    for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    pid_t pid = ::fork();
    if (pid == 0) {
        // Child: set HOME and exec.
        ::setenv("HOME", home.c_str(), 1);
        ::execv(exe.c_str(), argv.data());
        ::_exit(127);
    }
    int status = 0;
    ::waitpid(pid, &status, 0);
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return -1;
}

std::vector<std::uint8_t> read_file(const std::string& path) {
    std::vector<std::uint8_t> out;
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return out;
    std::fseek(f, 0, SEEK_END);
    const long sz = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (sz > 0) {
        out.resize(static_cast<std::size_t>(sz));
        const std::size_t n = std::fread(out.data(), 1, out.size(), f);
        out.resize(n);
    }
    std::fclose(f);
    return out;
}

void remove_tree_local(const std::string& root) {
    const std::string cmd = "rm -rf '" + root + "'";
    (void)std::system(cmd.c_str());
}

void test_fresh_emulator_reload_creates_and_reloads_save() {
    const std::string home = make_temp_root();
    if (home.empty()) { check(false, "temp home"); return; }

    const std::string rom_dir = home + "/roms";
    ::mkdir(rom_dir.c_str(), 0755);
    const std::string rom_path = rom_dir + "/battery_test.nes";
    write_file(rom_path, make_battery_mmc1());

    const std::string root = home + "/.local/share/HodgkinsStudios/BLUENES";
    // Derive the key the same way Core does, from the cartridge PRG image.
    // We cannot call into Core from this test binary without duplicating
    // the header parse, so we shell out twice and inspect the resulting
    // directory: the key is a 16-hex-char name, and there must be exactly
    // one .sav file after the first run.
    const int rc1 = run_cli(home, {"--rom", rom_path, "--frames", "5"});
    check(rc1 == 0, "first CLI run exits 0");

    // Locate the .sav created by the first run.
    std::string found_sav;
    {
        const std::string cmd = "ls '" + root + "' 2>/dev/null";
        std::FILE* p = ::popen(cmd.c_str(), "r");
        if (p) {
            char line[256];
            while (std::fgets(line, sizeof(line), p)) {
                std::string s(line);
                while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
                if (s.size() > 4 && s.substr(s.size() - 4) == ".sav") {
                    found_sav = s;
                    break;
                }
            }
            ::pclose(p);
        }
    }
    check(!found_sav.empty(), "first CLI run created a .sav for the battery cartridge");
    if (found_sav.empty()) { remove_tree_local(home); return; }
    const std::string sav_path = root + "/" + found_sav;

    // Fresh cartridge: INC $6000 once -> 1.
    {
        const auto bytes = read_file(sav_path);
        check(bytes.size() == 8u * 1024u, ".sav is 8 KiB after first run");
        if (bytes.size() == 8u * 1024u) {
            check(bytes[0] == 1, "first run: .sav[0] == 1 (INC 0->1)");
        }
    }

    // Second launch, same unchanged image: save loads 1, INC makes 2.
    const int rc2 = run_cli(home, {"--rom", rom_path, "--frames", "5"});
    check(rc2 == 0, "second CLI run exits 0");
    {
        const auto bytes = read_file(sav_path);
        check(bytes.size() == 8u * 1024u, ".sav is 8 KiB after second run");
        if (bytes.size() == 8u * 1024u) {
            check(bytes[0] == 2, "second run: .sav[0] == 2 (INC 1->2, proving reload)");
        }
    }

    // Malformed save file: replace the .sav with wrong-size bytes. The next
    // launch must emit a warning on stderr and leave the file unchanged.
    {
        std::vector<std::uint8_t> garbage(100, 0xCD);
        write_file(sav_path, garbage);
        const std::string errfile = home + "/stderr.txt";
        const std::string cmd =
            "HOME='" + home + "' '" + binary_path() + "' --rom '" +
            rom_path + "' --frames 5 2>'" + errfile + "'";
        const int rc3 = std::system(cmd.c_str());
        // std::system returns the wait status; on Linux the exit code is in
        // bits 8..15. WIFEXITED + WEXITSTATUS would be cleaner, but for a
        // shell-launched command the conventional test is the low byte.
        const int exit_code = (rc3 >> 8) & 0xFF;
        check(exit_code == 6,
              "malformed save: CLI exits 6 (flush refused/failed)");
        const auto err_bytes = read_file(errfile);
        const std::string err_text(err_bytes.begin(), err_bytes.end());
        check(err_text.find("battery") != std::string::npos ||
              err_text.find("save") != std::string::npos,
              "malformed save produces a warning on stderr");
        const auto after = read_file(sav_path);
        check(after == garbage,
              "malformed save file contents unchanged after launch");
    }

    // Third launch with a nonbattery NROM: no new .sav.
    const std::string nrom_path = rom_dir + "/nonbattery.nes";
    write_file(nrom_path, make_nonbattery_nrom());
    const int rc4 = run_cli(home, {"--rom", nrom_path, "--frames", "5"});
    check(rc4 == 0, "nonbattery CLI run exits 0");
    int sav_count = 0;
    {
        const std::string cmd =
            "ls '" + root + "' 2>/dev/null | grep -c '\\.sav$' || true";
        std::FILE* p = ::popen(cmd.c_str(), "r");
        if (p) {
            char buf[32] = {};
            const std::size_t n = std::fread(buf, 1, sizeof(buf) - 1, p);
            ::pclose(p);
            sav_count = std::atoi(std::string(buf, n).c_str());
        }
    }
    check(sav_count == 1, "only the battery cartridge has a .sav");

    remove_tree_local(home);
}

}  // namespace

int main() {
    test_fresh_emulator_reload_creates_and_reloads_save();

    if (failures != 0) {
        std::cerr << "battery_integration_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "battery_integration_test: PASS\n";
    return 0;
}
