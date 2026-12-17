#include "bluenes/core.hpp"
#include "bluenes/save_state_file.hpp"
#include "bluenes/save_state_io.hpp"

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
    if (!cond) { std::cerr << "FAIL: " << msg << "\n"; ++failures; }
}

std::string make_temp_home() {
    std::string tmpl = "/tmp/bluenes_state_core_XXXXXX";
    std::vector<char> b(tmpl.begin(), tmpl.end()); b.push_back('\0');
    char* d = ::mkdtemp(b.data());
    return d ? std::string(d) : std::string();
}
void rm_tree(const std::string& r) {
    const std::string cmd = "rm -rf '" + r + "'";
    (void)std::system(cmd.c_str());
}

// Synthetic mapper-0 image: 32 KiB PRG, 8 KiB CHR, battery bit clear, no
// PRG RAM. PRG is filled with a per-16 KiB bank identifier so any switch
// would be observable, but MMC0 has none. Program in bank 0 at $8000 loops
// on a simple INC $0000; JMP $8000 so the CPU advances cycles and modifies
// RAM without halting.
std::vector<std::uint8_t> make_nrom_prog() {
    std::vector<std::uint8_t> img;
    img.reserve(16 + 32 * 1024 + 8 * 1024);
    img.push_back('N'); img.push_back('E'); img.push_back('S'); img.push_back(0x1A);
    img.push_back(2); img.push_back(1);
    img.push_back(0x00); img.push_back(0x00);
    for (int i = 0; i < 8; ++i) img.push_back(0);
    std::vector<std::uint8_t> prg(32 * 1024, 0xEA);
    // LDA #$FF ; loop: INC $10 ; JMP loop  (no early halt)
    prg[0x0000] = 0xA9; prg[0x0001] = 0xFF;
    prg[0x0002] = 0xE6; prg[0x0003] = 0x10;  // INC $10
    prg[0x0004] = 0x4C; prg[0x0005] = 0x02; prg[0x0006] = 0x80;  // JMP $8002
    prg[0x7FFC] = 0x00; prg[0x7FFD] = 0x80;
    img.insert(img.end(), prg.begin(), prg.end());
    for (int i = 0; i < 8 * 1024; ++i) img.push_back(0);
    return img;
}

// Synthetic mapper-1 image: 8 PRG banks (16 KiB), CHR RAM (0 CHR banks),
// battery set so PRG RAM exists. Bank 7 fixed at $C000, PRG bank 0 at $8000
// after reset (mode 3). Program in bank 7 at $C000: INC $6000 (PRG RAM)
// then JMP back to itself so it loops without halting.
std::vector<std::uint8_t> make_mmc1_prog(std::uint8_t chr_fill) {
    std::vector<std::uint8_t> img;
    const int prg_banks = 8;
    img.reserve(16 + prg_banks * 16 * 1024 + 1);
    img.push_back('N'); img.push_back('E'); img.push_back('S'); img.push_back(0x1A);
    img.push_back(static_cast<std::uint8_t>(prg_banks));
    img.push_back(0);       // CHR RAM
    img.push_back(0x12);    // mapper 1, battery set
    img.push_back(0);
    for (int i = 0; i < 8; ++i) img.push_back(0);
    for (int b = 0; b < prg_banks; ++b) {
        for (int i = 0; i < 16 * 1024; ++i) {
            img.push_back(static_cast<std::uint8_t>(b + chr_fill * 8));
        }
    }
    const std::size_t bank7 = 16 + 7u * 16u * 1024u;
    img[bank7 + 0] = 0xEE; img[bank7 + 1] = 0x00; img[bank7 + 2] = 0x60;  // INC $6000 (abs)
    img[bank7 + 3] = 0x4C; img[bank7 + 4] = 0x00; img[bank7 + 5] = 0xC0;  // JMP $C000 (loop INC)
    img[bank7 + 0x3FFC] = 0x00; img[bank7 + 0x3FFD] = 0xC0;
    return img;
}

bool write_file(const std::string& path, const std::vector<std::uint8_t>& data) {
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    std::fwrite(data.data(), 1, data.size(), f);
    std::fclose(f);
    return true;
}

// Run N CPU cycles; the fixture programs loop forever and never halt, so
// this is a fixed step count regardless of the loop body.
void run_cycles(bluenes::Core& c, std::uint64_t n) { c.run_cpu_cycles(n); }

// Save the live Core to slot 3 and return the deserialized chunks. Slot 3 is
// not used by any fixture here (slot 1 is primed, slot 4 is the isolation
// probe), so saving it is safe. The helper uses only public save_state/
// load_state-adjacent public file helpers, not Core private methods.
bool snapshot_chunks(bluenes::Core& core, std::vector<bluenes::SaveStateChunk>& out,
                     std::string* error) {
    if (!core.save_state(3, error)) return false;
    const std::string root = bluenes::BatteryStore::default_root();
    const std::string path = bluenes::save_state_path(root, core.state_rom_key(), 3);
    if (path.empty()) { if (error) *error = "snapshot: slot-3 path empty"; return false; }
    std::vector<std::uint8_t> bytes;
    if (!bluenes::save_state_read_file(path, bytes, error)) return false;
    return bluenes::deserialize_save_state(bytes.data(), bytes.size(),
                                           core.state_rom_key(),
                                           bluenes::kSaveStateFormatVersion,
                                           out, error);
}

void test_deterministic_replay_and_slots() {
    const std::string home = make_temp_home();
    if (home.empty()) { check(false, "home"); return; }
    // Isolate the save/state root to this temp HOME via BatteryStore::default_root.
    ::setenv("HOME", home.c_str(), 1);

    const std::string rom_dir = home + "/roms";
    ::mkdir(rom_dir.c_str(), 0755);
    const std::string rom_path = rom_dir + "/nrom.nes";
    check(write_file(rom_path, make_nrom_prog()), "write nrom image");

    bluenes::Core core;
    core.reset();
    std::string err;
    check(core.load_rom_file(rom_path, &err), "load nrom: " + err);
    core.reset();

    // Prime: run some cycles at a nonzero frame/input.
    core.set_pad_mask(0x01);  // hold A during priming
    run_cycles(core, 30000);
    core.set_pad_mask(0x00);
    check(core.cpu_cycles() > 0, "primed cycles");

    // Save state at slot 1.
    check(core.save_state(1, &err), "save slot 1: " + err);

    // Baseline: run a fixed number of cycles after the save, capture serialized bytes.
    run_cycles(core, 20000);
    std::vector<bluenes::SaveStateChunk> baseline_chunks;
    check(snapshot_chunks(core, baseline_chunks, &err), "encode baseline");
    bluenes::ByteWriter bw;
    for (const auto& ch : baseline_chunks) {
        for (int i = 0; i < 4; ++i) bw.u8(static_cast<std::uint8_t>(ch.tag[i]));
        bw.u32(static_cast<std::uint32_t>(ch.payload.size()));
        bw.bytes(ch.payload);
    }
    const auto baseline_bytes = bw.data();

    // Load slot 1 into a fresh Core pointed at the same ROM, then replay the
    // same 20000 cycles. Bytes must match the baseline chunk payloads.
    bluenes::Core core2;
    core2.reset();
    check(core2.load_rom_file(rom_path, &err), "reload nrom: " + err);
    check(core2.load_state(1, &err), "load slot 1: " + err);
    run_cycles(core2, 20000);
    std::vector<bluenes::SaveStateChunk> replayed;
    check(snapshot_chunks(core2, replayed, &err), "encode replayed");
    bluenes::ByteWriter bw2;
    for (const auto& ch : replayed) {
        for (int i = 0; i < 4; ++i) bw2.u8(static_cast<std::uint8_t>(ch.tag[i]));
        bw2.u32(static_cast<std::uint32_t>(ch.payload.size()));
        bw2.bytes(ch.payload);
    }
    check(bw2.data() == baseline_bytes, "deterministic replay matches baseline bytes");

    // Slot isolation: save a different frame to slot 4, ensure slot 1 still
    // loads to the original state.
    run_cycles(core, 10000);
    check(core.save_state(4, &err), "save slot 4");
    bluenes::Core core3;
    core3.reset();
    check(core3.load_rom_file(rom_path, &err), "reload 3");
    check(core3.load_state(1, &err), "load slot 1 again");
    // Loading slot 1 into core3 should produce the same bytes after same
    // replay as core2 did, not the slot 4 state.
    run_cycles(core3, 20000);
    std::vector<bluenes::SaveStateChunk> r3;
    check(snapshot_chunks(core3, r3, &err), "encode r3");
    bluenes::ByteWriter bw3;
    for (const auto& ch : r3) {
        for (int i = 0; i < 4; ++i) bw3.u8(static_cast<std::uint8_t>(ch.tag[i]));
        bw3.u32(static_cast<std::uint32_t>(ch.payload.size()));
        bw3.bytes(ch.payload);
    }
    check(bw3.data() == baseline_bytes, "slot 1 isolated from slot 4");

    // Invalid slots reject without side effects.
    check(!core.save_state(0, &err), "slot 0 rejected");
    check(!core.save_state(5, &err), "slot 5 rejected");
    check(!core.load_state(0, &err), "load slot 0 rejected");
    check(!core.load_state(5, &err), "load slot 5 rejected");

    rm_tree(home);
}

void test_late_malformed_crt_rolls_back() {
    const std::string home = make_temp_home();
    if (home.empty()) { check(false, "home"); return; }
    ::setenv("HOME", home.c_str(), 1);

    const std::string rom_dir = home + "/roms";
    ::mkdir(rom_dir.c_str(), 0755);
    const std::string rom_path = rom_dir + "/mmc1.nes";
    check(write_file(rom_path, make_mmc1_prog(0)), "write mmc1 image");

    bluenes::Core core;
    core.reset();
    std::string err;
    check(core.load_rom_file(rom_path, &err), "load mmc1: " + err);
    core.reset();
    run_cycles(core, 25000);
    check(!core.cpu().halted(), "mmc1 loop did not halt");
    // After 30000 cycles running INC $6000 in a tight loop, PRG RAM at $6000
    // must have advanced past 1. Enable WRAM first (MMC1B bit4 clear = enable).
    {
        bluenes::Cartridge& cart = const_cast<bluenes::Cartridge&>(core.cartridge());
        for (int i = 0; i < 5; ++i) cart.write_prg(0xE000, 0x00);
        const std::uint8_t v = core.bus().read(0x6000);
        check(v != 0, "PRG RAM $6000 advanced (INC loop ran)");
    }
    check(core.save_state(1, &err), "save slot 1");

    // Run more cycles so the live state differs from the saved one. The
    // "before" snapshot is taken after this, so the before-vs-saved frame
    // differs; a rollback that leaves "after" equal to "before" proves the
    // malformed load was fully denied rather than partially applied.
    run_cycles(core, 10000);

    std::vector<bluenes::SaveStateChunk> before_chunks;
    check(snapshot_chunks(core, before_chunks, &err), "snapshot before");

    // Load the saved file for slot 1 (which is the earlier frame), parse it,
    // mutate only the CRT chunk's last byte (MMC1 rmw_pending_), rebuild
    // the outer checksum. CRT size fields stay valid so the original
    // deficient preflight would have accepted this payload; the strengthened
    // scratch-CRT decode rejects it on the 5-bit/flag validation.
    const std::string root = std::string(home) + "/.local/share/HodgkinsStudios/BLUENES";
    const std::string sav = bluenes::save_state_path(root, core.state_rom_key(), 1);
    check(!sav.empty(), "path for slot 1");
    std::vector<std::uint8_t> file_bytes;
    check(bluenes::save_state_read_file(sav, file_bytes, &err), "read saved file");
    std::vector<bluenes::SaveStateChunk> chunks;
    check(bluenes::deserialize_save_state(file_bytes.data(), file_bytes.size(),
                                          core.state_rom_key(), bluenes::kSaveStateFormatVersion,
                                          chunks, &err), "parse saved file");

    // Sanity: confirm the before-state chunk payloads differ from the saved
    // file's chunk payloads. The CPU chunk carries cycles_, which differs.
    bool any_diff = false;
    for (std::size_t i = 0; i < chunks.size() && i < before_chunks.size(); ++i) {
        if (chunks[i].payload != before_chunks[i].payload) { any_diff = true; break; }
    }
    check(any_diff, "before and saved states differ (otherwise rollback is vacuous)");

    // Locate the CRT chunk and corrupt only its last byte (MMC1 rmw_pending_
    // flag). Size fields at the front stay valid; outer checksum will be
    // rebuilt below.
    bool crt_mutated = false;
    for (auto& ch : chunks) {
        if (std::memcmp(ch.tag, "CRT ", 4) == 0 && !ch.payload.empty()) {
            ch.payload.back() = 2;  // invalid: rmw_pending_ must be 0 or 1
            crt_mutated = true;
            break;
        }
    }
    check(crt_mutated, "CRT chunk found and last byte mutated to 2");

    std::vector<std::uint8_t> bad_bytes;
    check(bluenes::serialize_save_state(core.state_rom_key(),
                                        bluenes::kSaveStateFormatVersion,
                                        chunks, bad_bytes, &err),
          "rebuild bad file with valid outer checksum");
    const std::string bad_path = bluenes::save_state_path(root, core.state_rom_key(), 2);
    check(bluenes::save_state_write_file(bad_path, bad_bytes, &err),
          "write bad state to slot 2");

    // Attempt the malformed load. Must reject without mutating live state.
    check(!core.load_state(2, &err), "malformed late CRT rejected");
    std::vector<bluenes::SaveStateChunk> after_chunks;
    check(snapshot_chunks(core, after_chunks, &err), "snapshot after");
    check(after_chunks.size() == before_chunks.size(), "chunk count unchanged");
    for (std::size_t i = 0; i < before_chunks.size() && i < after_chunks.size(); ++i) {
        check(std::memcmp(before_chunks[i].tag, after_chunks[i].tag, 4) == 0,
              "chunk tag unchanged");
        check(before_chunks[i].payload == after_chunks[i].payload,
              "chunk payload unchanged after failed load");
    }

    rm_tree(home);
}

void test_same_prg_different_chr_rejected() {
    const std::string home = make_temp_home();
    if (home.empty()) { check(false, "home"); return; }
    ::setenv("HOME", home.c_str(), 1);

    const std::string rom_dir = home + "/roms";
    ::mkdir(rom_dir.c_str(), 0755);
    const std::string rom_a = rom_dir + "/a.nes";
    const std::string rom_b = rom_dir + "/b.nes";
    // make_mmc1_prog's chr_fill affects PRG bank fill bytes, so both PRG and
    // CHR-bearing structures differ. But the identity is over the whole file,
    // which includes header + PRG + CHR. Two different files always give
    // different keys.
    check(write_file(rom_a, make_mmc1_prog(0)), "write a");
    check(write_file(rom_b, make_mmc1_prog(1)), "write b");

    bluenes::Core a, b;
    a.reset(); b.reset();
    std::string err;
    check(a.load_rom_file(rom_a, &err), "load a");
    check(b.load_rom_file(rom_b, &err), "load b");
    check(a.state_rom_key() != b.state_rom_key(), "different ROMs give different keys");

    // Save state for A at slot 1.
    a.reset();
    run_cycles(a, 15000);
    check(a.save_state(1, &err), "save a state");

    // Copy A's slot-1 file onto B's expected slot-1 path, then attempt to
    // load it through B: the identity check must reject the wrong-ROM file.
    const std::string root = std::string(home) + "/.local/share/HodgkinsStudios/BLUENES";
    const std::string a_sav = bluenes::save_state_path(root, a.state_rom_key(), 1);
    const std::string b_sav = bluenes::save_state_path(root, b.state_rom_key(), 1);
    std::vector<std::uint8_t> a_bytes;
    check(bluenes::save_state_read_file(a_sav, a_bytes, &err), "read a file");
    check(bluenes::save_state_write_file(b_sav, a_bytes, &err), "write a bytes to b path");

    // Snapshot b before attempt.
    std::vector<bluenes::SaveStateChunk> before;
    check(snapshot_chunks(b, before, &err), "encode b before");
    check(!b.load_state(1, &err), "wrong-ROM state rejected for b");
    std::vector<bluenes::SaveStateChunk> after;
    check(snapshot_chunks(b, after, &err), "encode b after");
    for (std::size_t i = 0; i < before.size() && i < after.size(); ++i) {
        check(before[i].payload == after[i].payload, "b state unchanged after wrong-ROM reject");
    }

    rm_tree(home);
}

}  // namespace

int main() {
    test_deterministic_replay_and_slots();
    test_late_malformed_crt_rolls_back();
    test_same_prg_different_chr_rejected();
    if (failures != 0) {
        std::cerr << "save_state_core_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "save_state_core_test: PASS\n";
    return 0;
}