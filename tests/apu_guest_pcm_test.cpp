// Guest-level pulse PCM verification for BLUENES audio stage A1.
// Exercises real Apu register writes, per-CPU-cycle tick, and the Core's
// enable_audio/drain_audio APIs to confirm:
//   - a configured pulse channel produces nonzero, deterministic PCM;
//   - with channels unconfigured / disabled via $4015, output is zero;
//   - reset and audio-disable behave as documented;
//   - optional: a ROM path argument runs 600 frames through Core and writes
//     raw signed-16 mono PCM for external inspection (no ROM bytes are
//     included); presses Start at frame 120, releases at frame 124 to get
//     past the title screen.
//
// Not registered with CTest for the ROM mode; invoke manually:
//     ./bluenes_apu_guest_pcm                       # synthetic checks
//     ./bluenes_apu_guest_pcm out.pcm /path/rom.nes # + 600-frame ROM run

#include "bluenes/core.hpp"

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

// $4000 (and $4004) control byte:
//   bits 7-6 duty | bit 5 length-halt | bit 4 const-volume | bits 3-0 volume
// 0xBF = duty 2 (50%), length-halt on, const-volume on, volume 15 -> loud.
constexpr std::uint8_t kPulseCtrlLoud = 0xBF;

int run_apu_and_drain(bluenes::Apu& apu, std::int64_t cycles,
                      std::vector<std::int16_t>& out) {
    out.clear();
    std::int16_t buf[4096];
    for (std::int64_t i = 0; i < cycles; ++i) {
        apu.tick();
        int n = apu.drain_audio(buf, 4096);
        while (n > 0) {
            out.insert(out.end(), buf, buf + n);
            n = apu.drain_audio(buf, 4096);
        }
    }
    return static_cast<int>(out.size());
}

// Peak absolute sample value.
std::int32_t peak_abs(const std::vector<std::int16_t>& v) {
    std::int32_t p = 0;
    for (std::int16_t s : v) {
        const std::int32_t a = (s < 0) ? -static_cast<std::int32_t>(s)
                                       : static_cast<std::int32_t>(s);
        if (a > p) p = a;
    }
    return p;
}

void test_unconfigured_is_zero() {
    bluenes::Apu apu;
    apu.reset();
    apu.enable_audio(true);
    std::vector<std::int16_t> out;
    const int n = run_apu_and_drain(apu, 200000, out);
    check(n > 0, "unconfigured: sample emission happens");
    check(peak_abs(out) == 0, "unconfigured: peak absolute sample is 0");
}

void test_configured_pulse1_nonzero_deterministic() {
    auto build = [](bluenes::Apu& apu) {
        apu.reset();
        apu.enable_audio(true);
        apu.write_audio_register(0x4015, 0x01);       // enable pulse 1
        apu.write_audio_register(0x4000, kPulseCtrlLoud);
        apu.write_audio_register(0x4002, 200 & 0xFF); // period low
        apu.write_audio_register(0x4003, 0x08);       // length index 1 + high 0
    };
    bluenes::Apu a;
    build(a);
    std::vector<std::int16_t> run1;
    const int n1 = run_apu_and_drain(a, 400000, run1);
    check(n1 > 0, "configured: samples emitted");

    bluenes::Apu b;
    build(b);
    std::vector<std::int16_t> run2;
    const int n2 = run_apu_and_drain(b, 400000, run2);
    check(n1 == n2, "deterministic: identical sample count");
    check(run1 == run2, "deterministic: byte-identical PCM");

    const std::int32_t pk = peak_abs(run1);
    check(pk > 1000, "configured: peak > 1000 (strong nonzero, got " +
                     std::to_string(pk) + ")");
    int nonzero = 0;
    for (std::int16_t s : run1) if (s != 0) ++nonzero;
    check(nonzero > n1 / 4, "configured: at least 25% nonzero samples (got " +
                            std::to_string(nonzero) + " of " +
                            std::to_string(n1) + ")");
}

void test_disable_returns_to_zero() {
    bluenes::Apu apu;
    apu.reset();
    apu.enable_audio(true);
    apu.write_audio_register(0x4015, 0x01);
    apu.write_audio_register(0x4000, kPulseCtrlLoud);
    apu.write_audio_register(0x4002, 200 & 0xFF);
    apu.write_audio_register(0x4003, 0x08);
    std::vector<std::int16_t> on;
    run_apu_and_drain(apu, 100000, on);
    check(peak_abs(on) > 1000, "pre-disable: peak > 1000");

    apu.write_audio_register(0x4015, 0x00);  // disable pulse 1
    // Drain residual ring.
    std::int16_t buf[4096];
    while (apu.drain_audio(buf, 4096) > 0) {}
    // Advance for DC to settle on zero input.
    std::vector<std::int16_t> off;
    run_apu_and_drain(apu, 500000, off);
    check(!off.empty(), "post-disable: samples emitted");
    // The DC blocker is a fixed-point single-pole high-pass; with zero input
    // its residual is bounded by the filter's decay (its shift is 8 bits,
    // so the residual is at most a few hundred counts for the first many
    // samples and decays to integer zero). Assert a measured bounded
    // transient, then genuine zeros at the tail.
    const std::size_t tail_start = off.size() * 3 / 4;
    std::int32_t tail_peak = 0;
    for (std::size_t i = tail_start; i < off.size(); ++i) {
        const std::int32_t a = (off[i] < 0) ? -static_cast<std::int32_t>(off[i])
                                            : static_cast<std::int32_t>(off[i]);
        if (a > tail_peak) tail_peak = a;
    }
    check(tail_peak <= 1, "post-disable: tail peak <= 1 after DC settle (got " +
                          std::to_string(tail_peak) + ")");
    // Also assert the early transient is nonzero (real residual from the
    // filter, not a fake silence) unless the DC filter already converged.
    std::int32_t early_peak = 0;
    for (std::size_t i = 0; i < off.size() / 8; ++i) {
        const std::int32_t a = (off[i] < 0) ? -static_cast<std::int32_t>(off[i])
                                            : static_cast<std::int32_t>(off[i]);
        if (a > early_peak) early_peak = a;
    }
    check(early_peak > 0, "post-disable: early transient is nonzero (real "
                          "residual; not fake silence)");
}

void test_audio_disabled_produces_no_samples() {
    bluenes::Apu apu;
    apu.reset();
    apu.write_audio_register(0x4015, 0x01);
    apu.write_audio_register(0x4000, kPulseCtrlLoud);
    apu.write_audio_register(0x4002, 200 & 0xFF);
    apu.write_audio_register(0x4003, 0x08);
    std::vector<std::int16_t> out;
    const int n = run_apu_and_drain(apu, 200000, out);
    check(n == 0, "audio disabled: drain returns 0");
}

void test_reset_clears_state_keeps_audio_setting() {
    bluenes::Apu apu;
    apu.reset();
    apu.enable_audio(true);
    apu.write_audio_register(0x4015, 0x01);
    apu.write_audio_register(0x4000, kPulseCtrlLoud);
    apu.write_audio_register(0x4002, 200 & 0xFF);
    apu.write_audio_register(0x4003, 0x08);
    std::vector<std::int16_t> pre;
    run_apu_and_drain(apu, 100000, pre);
    check(peak_abs(pre) > 1000, "pre-reset: peak > 1000");
    apu.reset();
    check(apu.audio_enabled(), "reset preserves audio-enabled setting");
    std::vector<std::int16_t> post;
    run_apu_and_drain(apu, 200000, post);
    check(peak_abs(post) <= 1, "post-reset: at most 1 count (settled)");
}

void test_core_600_frames_optional(const std::string& rom_path,
                                   const std::string& pcm_path) {
    if (rom_path.empty()) return;
    bluenes::Core core;
    core.reset();
    std::string err;
    if (!core.load_rom_file(rom_path, &err)) {
        std::cerr << "core: cannot load ROM '" << rom_path << "': " << err << "\n";
        ++failures;
        return;
    }
    core.reset();
    core.enable_audio(true);

    std::vector<std::int16_t> pcm;
    std::int16_t buf[4096];
    for (int f = 0; f < 600; ++f) {
        // Press Start at frame 120, release at 124.
        if (f == 120) core.set_pad_mask(0x08);
        if (f == 124) core.set_pad_mask(0x00);
        core.run_frame();
        int n;
        while ((n = core.drain_audio(buf, 4096)) > 0) {
            pcm.insert(pcm.end(), buf, buf + n);
        }
    }
    check(!pcm.empty(), "600-frame ROM run produced PCM samples");
    const std::int32_t pk = peak_abs(pcm);
    int nonzero = 0;
    for (std::int16_t s : pcm) if (s != 0) ++nonzero;
    std::printf("core 600 frames: samples=%zu nonzero=%d peak=%d\n",
                pcm.size(), nonzero, static_cast<int>(pk));
    check(pk > 0, "600-frame ROM run: nonzero PCM (got peak " +
                  std::to_string(pk) + ")");
    if (!pcm_path.empty()) {
        std::FILE* f = std::fopen(pcm_path.c_str(), "wb");
        if (!f) {
            std::cerr << "cannot open PCM output '" << pcm_path << "'\n";
            ++failures;
            return;
        }
        const std::size_t wrote = std::fwrite(pcm.data(), sizeof(std::int16_t),
                                              pcm.size(), f);
        std::fclose(f);
        std::printf("wrote %zu samples to %s\n", wrote, pcm_path.c_str());
        if (wrote != pcm.size()) ++failures;
    }
}

}  // namespace

int main(int argc, char** argv) {
    test_unconfigured_is_zero();
    test_configured_pulse1_nonzero_deterministic();
    test_disable_returns_to_zero();
    test_audio_disabled_produces_no_samples();
    test_reset_clears_state_keeps_audio_setting();

    std::string pcm_path;
    std::string rom_path;
    if (argc >= 2) pcm_path = argv[1];
    if (argc >= 3) {
        rom_path = argv[2];
    } else if (const char* env = std::getenv("BLUENES_TEST_ROM")) {
        rom_path = env;
    }
    if (!rom_path.empty()) test_core_600_frames_optional(rom_path, pcm_path);

    if (failures != 0) {
        std::cerr << "apu_guest_pcm_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "apu_guest_pcm_test: PASS\n";
    return 0;
}