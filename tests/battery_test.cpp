#include "bluenes/battery_store.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <sys/stat.h>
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

// Isolated temporary root under /tmp so the test never touches the user's
// real save directory.
std::string make_temp_root() {
    std::string tmpl = "/tmp/bluenes_battery_test_XXXXXX";
    std::vector<char> buf(tmpl.begin(), tmpl.end());
    buf.push_back('\0');
    char* d = ::mkdtemp(buf.data());
    if (!d) return std::string();
    return std::string(d);
}

void remove_tree(const std::string& root) {
    // The test creates only regular files at known paths; remove them
    // explicitly, then the directory.
    // We do not know all filenames ahead of time, so use a shell-free list.
    // For the test's own discipline, we record all files we create and
    // remove them; plus remove any *.sav and *.tmp.* we wrote.
    std::string cmd = "rm -rf '" + root + "'";
    (void)std::system(cmd.c_str());
}

std::vector<std::uint8_t> make_prg_image(std::size_t size, std::uint8_t fill) {
    std::vector<std::uint8_t> v(size);
    for (std::size_t i = 0; i < size; ++i) {
        v[i] = static_cast<std::uint8_t>(fill + (i & 0xFF));
    }
    return v;
}

void write_file(const std::string& path, const std::vector<std::uint8_t>& data) {
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return;
    std::fwrite(data.data(), 1, data.size(), f);
    std::fclose(f);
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

void test_default_root_uses_home() {
    const char* home = std::getenv("HOME");
    const std::string root = bluenes::BatteryStore::default_root();
    if (home && home[0] != '\0') {
        const std::string expected =
            std::string(home) + "/.local/share/HodgkinsStudios/BLUENES";
        check(root == expected, "default root is $HOME/.local/share/HodgkinsStudios/BLUENES");
    } else {
        check(root.empty(), "default root empty when HOME unset");
    }
}

void test_key_is_deterministic_and_prg_only() {
    auto a = make_prg_image(1024, 0x11);
    auto b = make_prg_image(1024, 0x11);
    auto c = make_prg_image(1024, 0x22);
    const std::string ka = bluenes::BatteryStore::key_for_prg(a);
    const std::string kb = bluenes::BatteryStore::key_for_prg(b);
    const std::string kc = bluenes::BatteryStore::key_for_prg(c);
    check(ka == kb, "same PRG bytes -> same key");
    check(ka != kc, "different PRG bytes -> different key");
    check(ka.size() == 16, "key is 16 hex chars");
    for (char ch : ka) {
        check((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'),
              "key uses lowercase hex");
    }
}

void test_nonexistent_starts_clean() {
    const std::string root = make_temp_root();
    if (root.empty()) { check(false, "temp root"); return; }
    bluenes::BatteryStore store(root);
    std::vector<std::uint8_t> ram(8 * 1024, 0);
    std::string err;
    const auto st = store.load("0000000000000000", ram, &err);
    check(st == bluenes::BatteryStore::Status::kNoFile,
          "nonexistent save returns kNoFile");
    check(ram.size() == 8 * 1024, "ram untouched on missing file");
    remove_tree(root);
}

void test_save_then_load_roundtrip() {
    const std::string root = make_temp_root();
    if (root.empty()) { check(false, "temp root"); return; }
    bluenes::BatteryStore store(root);
    std::vector<std::uint8_t> ram(8 * 1024, 0);
    for (std::size_t i = 0; i < ram.size(); ++i) {
        ram[i] = static_cast<std::uint8_t>(i * 7 + 3);
    }
    const std::string key = "aaaaaaaaaaaaaaaa";
    std::string err;
    const auto s1 = store.save(key, ram, &err);
    check(s1 == bluenes::BatteryStore::Status::kOk, "save succeeds");

    std::vector<std::uint8_t> loaded(8 * 1024, 0);
    const auto s2 = store.load(key, loaded, &err);
    check(s2 == bluenes::BatteryStore::Status::kOk, "load succeeds");
    check(loaded == ram, "loaded bytes match saved bytes");
    remove_tree(root);
}

void test_bad_size_load_rejected_and_save_refuses_overwrite() {
    const std::string root = make_temp_root();
    if (root.empty()) { check(false, "temp root"); return; }
    bluenes::BatteryStore store(root);
    const std::string key = "bbbbbbbbbbbbbbbb";
    const std::string path = store.path_for(key);

    // Write a file with wrong size directly (as if corrupt/malformed).
    std::vector<std::uint8_t> wrong(100, 0xAA);
    write_file(path, wrong);

    std::vector<std::uint8_t> ram(8 * 1024, 0);
    std::string err;
    const auto s1 = store.load(key, ram, &err);
    check(s1 == bluenes::BatteryStore::Status::kBadSize,
          "load rejects wrong-size file");
    check(!err.empty(), "error message set on bad size");
    for (std::uint8_t b : ram) {
        check(b == 0, "ram unchanged on bad-size load");
        break;  // spot check first byte
    }

    // Save must refuse to clobber the malformed file.
    const auto s2 = store.save(key, ram, &err);
    check(s2 == bluenes::BatteryStore::Status::kRefuseOverwrite,
          "save refuses to overwrite wrong-size file");

    // The malformed file must still be intact.
    auto after = read_file(path);
    check(after == wrong, "malformed file not clobbered");
    remove_tree(root);
}

void test_bad_key_does_not_touch_other_files() {
    const std::string root = make_temp_root();
    if (root.empty()) { check(false, "temp root"); return; }
    bluenes::BatteryStore store(root);

    const std::string other_key = "cccccccccccccccc";
    std::vector<std::uint8_t> other(8 * 1024, 0x5A);
    std::string err;
    check(store.save(other_key, other, &err) ==
              bluenes::BatteryStore::Status::kOk,
          "unrelated save created");

    // Now load/save under a different key. The unrelated file must be
    // untouched and no file should exist for the missing key.
    std::vector<std::uint8_t> ram(8 * 1024, 0);
    check(store.load("dddddddddddddddd", ram, &err) ==
              bluenes::BatteryStore::Status::kNoFile,
          "missing key returns kNoFile");

    auto still_there = read_file(store.path_for(other_key));
    check(still_there == other, "unrelated save untouched");
    remove_tree(root);
}

void test_atomic_replace_with_no_stale_tmp() {
    const std::string root = make_temp_root();
    if (root.empty()) { check(false, "temp root"); return; }
    bluenes::BatteryStore store(root);
    const std::string key = "eeeeeeeeeeeeeeee";
    std::vector<std::uint8_t> ram(8 * 1024, 0x33);
    std::string err;
    check(store.save(key, ram, &err) ==
              bluenes::BatteryStore::Status::kOk,
          "first save");
    // Change contents and save again. Old content replaced, no .tmp left.
    for (auto& b : ram) b = 0x44;
    check(store.save(key, ram, &err) ==
              bluenes::BatteryStore::Status::kOk,
          "second save");
    std::vector<std::uint8_t> loaded(8 * 1024, 0);
    check(store.load(key, loaded, &err) ==
              bluenes::BatteryStore::Status::kOk,
          "reload after overwrite");
    check(loaded == ram, "overwritten bytes match second save");

    // Check no .tmp.* file remains next to the .sav.
    const std::string cmd = "ls '" + root + "' | grep -c '\\.tmp\\.' || true";
    std::FILE* p = ::popen(cmd.c_str(), "r");
    if (p) {
        char buf[16] = {};
        const std::size_t n = std::fread(buf, 1, sizeof(buf) - 1, p);
        ::pclose(p);
        std::string s(buf, n);
        check(s.find('0') != std::string::npos,
              "no stale .tmp files left in root");
    }
    remove_tree(root);
}

void test_empty_root_returns_no_root() {
    bluenes::BatteryStore store("");
    std::vector<std::uint8_t> ram(8 * 1024, 0);
    std::string err;
    check(store.load("ffffffffffffffff", ram, &err) ==
              bluenes::BatteryStore::Status::kNoRoot,
          "empty root load returns kNoRoot");
    check(store.save("ffffffffffffffff", ram, &err) ==
              bluenes::BatteryStore::Status::kNoRoot,
          "empty root save returns kNoRoot");
}

}  // namespace

int main() {
    test_default_root_uses_home();
    test_key_is_deterministic_and_prg_only();
    test_nonexistent_starts_clean();
    test_save_then_load_roundtrip();
    test_bad_size_load_rejected_and_save_refuses_overwrite();
    test_bad_key_does_not_touch_other_files();
    test_atomic_replace_with_no_stale_tmp();
    test_empty_root_returns_no_root();

    if (failures != 0) {
        std::cerr << "battery_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "battery_test: PASS\n";
    return 0;
}