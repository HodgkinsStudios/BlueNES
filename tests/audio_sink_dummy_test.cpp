#include "bluenes/audio_sink.hpp"
#include "bluenes/core.hpp"

#include <SDL.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>

namespace {

int failures = 0;
void check(bool cond, const std::string& msg) {
    if (!cond) { std::cerr << "FAIL: " << msg << "\n"; ++failures; }
}

constexpr std::uint32_t kMaxQueuedBytes = 2400u * 2u;  // 50 ms at 48 kHz

void test_open_queue_cap_pause_clear() {
    bluenes::AudioSink sink;
    check(!sink.is_open(), "sink not open initially");
    if (!sink.open()) {
        std::cerr << "sink.open() failed: " << sink.last_error() << "\n";
        ++failures;
        return;
    }
    check(sink.is_open(), "sink open after open()");

    // Pause the device so the SDL dummy backend does not drain the queue
    // asynchronously while we assert exact queued sizes.
    sink.set_paused(true);

    check(sink.queued_bytes() == 0, "queue empty on open");

    std::int16_t block[960] = {};
    for (int i = 0; i < 960; ++i) block[i] = static_cast<std::int16_t>(i);
    const int queued = sink.queue(block, 960);
    check(queued == 960, "queue accepts 960-sample block");
    check(sink.queued_bytes() == 1920, "queued_bytes = 1920 after 960 samples");

    sink.clear_queue();
    check(sink.queued_bytes() == 0, "clear_queue empties the queue");

    // Fill to the 50 ms cap (2400 samples = 4800 bytes) while paused.
    std::int16_t one[1] = {0};
    int accepted = 0;
    for (int i = 0; i < 3000; ++i) {
        if (sink.queue(one, 1) == 0) break;
        ++accepted;
    }
    check(accepted == 2400, "queue cap accepts exactly 2400 samples (got " +
                            std::to_string(accepted) + ")");
    check(sink.queued_bytes() == 4800, "queued_bytes = 4800 at cap");

    // Oversized input at cap is rejected (truncation would require room).
    std::int16_t big[10000] = {};
    check(sink.queue(big, 10000) == 0,
          "oversized input rejected when queue at cap");

    // Clear, then oversized input to an empty queue truncates to cap.
    sink.clear_queue();
    const int q3 = sink.queue(big, 10000);
    check(q3 == 2400, "oversized input truncated to cap 2400 (got " +
                      std::to_string(q3) + ")");
    check(sink.queued_bytes() == 4800, "queue at 4800 after truncation");

    // Resume: the dummy device consumes queued audio asynchronously.
    sink.set_paused(false);
    // Bounded wait for consumption (up to ~2 s), polling queued_bytes.
    std::uint32_t remaining = sink.queued_bytes();
    for (int i = 0; i < 2000 && remaining > 0; ++i) {
        SDL_Delay(1);
        remaining = sink.queued_bytes();
    }
    check(remaining < 4800, "resume drains the queue (remaining " +
                            std::to_string(remaining) + " < 4800)");

    // Re-pause and clear before close.
    sink.set_paused(true);
    sink.clear_queue();
    check(sink.queued_bytes() == 0, "re-pause + clear empties the queue");

    sink.close();
    check(!sink.is_open(), "sink closed");
}

void test_failed_device() {
    const char* prev = std::getenv("SDL_AUDIODRIVER");
    const std::string saved = prev ? std::string(prev) : std::string();
    ::setenv("SDL_AUDIODRIVER", "nonexistent_driver_xyz", 1);
    bluenes::AudioSink sink;
    const bool ok = sink.open();
    check(!ok, "bad audio driver: open() returns false");
    check(!sink.is_open(), "bad audio driver: is_open() false");
    if (saved.empty()) ::unsetenv("SDL_AUDIODRIVER");
    else ::setenv("SDL_AUDIODRIVER", saved.c_str(), 1);
}

void test_optional_rom_pcm(const std::string& rom_path) {
    if (rom_path.empty()) return;
    bluenes::Core core;
    core.reset();
    std::string err;
    if (!core.load_rom_file(rom_path, &err)) {
        std::cerr << "ROM mode: cannot load '" << rom_path << "': " << err << "\n";
        ++failures;
        return;
    }
    core.reset();
    bluenes::AudioSink sink;
    if (!sink.open()) {
        std::cerr << "ROM mode: sink.open failed: " << sink.last_error() << "\n";
        ++failures;
        return;
    }
    // Do NOT pause during the ROM run: the sink must be able to consume, or
    // the 50 ms cap fills with the initial silence and the music that starts
    // later is dropped. We pace the run to roughly real time and drain
    // between frames so the queue never exceeds the cap with silence.
    core.enable_audio(true);

    std::uint64_t total = 0;
    std::uint64_t nonzero = 0;
    std::uint64_t queued_accepted = 0;
    std::uint64_t queue_refused = 0;
    std::int32_t peak = 0;
    std::int16_t buf[4096];

    // We also want at least one demonstrably NONZERO guest frame whose
    // samples are accepted by the sink and then consumed by SDL. Track the
    // first frame that produced nonzero samples and, after that frame, do a
    // bounded pause/clear/resume/consume cycle to prove acceptance and
    // consumption on real nonzero PCM.
    bool verified_nonzero_accept = false;
    bool verified_nonzero_consume = false;
    std::uint64_t nonzero_frame = 0;

    for (int f = 0; f < 600; ++f) {
        if (f == 120) core.set_pad_mask(0x08);  // press Start
        if (f == 124) core.set_pad_mask(0x00);  // release

        // Drain any samples produced by the previous frame's PCM before
        // advancing (so the ring is empty and we never see a stale buildup).
        int n;
        while ((n = core.drain_audio(buf, 4096)) > 0) {
            for (int i = 0; i < n; ++i) {
                const std::int16_t s = buf[i];
                ++total;
                if (s != 0) ++nonzero;
                const std::int32_t a = (s < 0) ? -static_cast<std::int32_t>(s)
                                               : static_cast<std::int32_t>(s);
                if (a > peak) peak = a;
            }
            const int q = sink.queue(buf, n);
            if (q == n) {
                queued_accepted += static_cast<std::uint64_t>(n);
            } else {
                queue_refused += static_cast<std::uint64_t>(n - q);
            }
        }

        core.run_frame();

        // After a frame that produced nonzero audio, run the accept/consume
        // proof once. Pause the sink, drain the frame's PCM, verify that
        // queue() accepts all of it while paused (deterministic, no async
        // drain racing the assertion), then resume and wait for the device
        // to consume it (bounded), proving a real nonzero frame reaches SDL
        // and is consumed.
        if (!verified_nonzero_accept && nonzero > 0) {
            nonzero_frame = static_cast<std::uint64_t>(f);
            sink.set_paused(true);
            sink.clear_queue();
            // Drain this frame's nonzero samples into the paused sink.
            std::uint64_t accepted_now = 0;
            std::uint64_t produced_now = 0;
            int m;
            while ((m = core.drain_audio(buf, 4096)) > 0) {
                produced_now += static_cast<std::uint64_t>(m);
                const int q = sink.queue(buf, m);
                if (q == m) {
                    accepted_now += static_cast<std::uint64_t>(q);
                } else {
                    queue_refused += static_cast<std::uint64_t>(m - q);
                }
            }
            if (produced_now > 0 && accepted_now == produced_now) {
                verified_nonzero_accept = true;
                // Resume and wait for consumption (bounded).
                sink.set_paused(false);
                const std::uint32_t before = sink.queued_bytes();
                for (int i = 0; i < 2000 && sink.queued_bytes() > 0; ++i) {
                    SDL_Delay(1);
                }
                if (sink.queued_bytes() < before) {
                    verified_nonzero_consume = true;
                }
                sink.set_paused(true);
                sink.clear_queue();
                // Re-pause was only to make the acceptance check above
                // deterministic; resume so the remaining frames run paced.
                sink.set_paused(false);
            } else {
                // The frame produced nonzero samples but the sink refused
                // some (e.g. cap already full of silence from earlier
                // frames). Clear and retry: this should not happen once the
                // queue is bounded and drained between frames, but if it
                // does the failure will be reported below.
                sink.set_paused(false);
            }
        }

        // Pace the loop: SDL consumes at real time; sleep ~16.7 ms per
        // guest frame so the queue does not fill up with silence. This is
        // only for the manual ROM mode test and does not affect the
        // emulator's own timing (headless is unpaced).
        SDL_Delay(16);
    }

    // Drain whatever remains in the ring after frame 600.
    int n;
    while ((n = core.drain_audio(buf, 4096)) > 0) {
        const int q = sink.queue(buf, n);
        if (q == n) queued_accepted += static_cast<std::uint64_t>(n);
        else queue_refused += static_cast<std::uint64_t>(n - q);
    }

    std::printf("ROM mode: total=%llu nonzero=%llu peak=%d "
                "queued=%llu refused=%llu nonzero_frame=%llu\n",
                static_cast<unsigned long long>(total),
                static_cast<unsigned long long>(nonzero),
                static_cast<int>(peak),
                static_cast<unsigned long long>(queued_accepted),
                static_cast<unsigned long long>(queue_refused),
                static_cast<unsigned long long>(nonzero_frame));

    check(total > 0, "ROM mode: samples produced");
    check(nonzero > 0, "ROM mode: nonzero guest samples produced");
    check(verified_nonzero_accept,
          "ROM mode: a nonzero guest frame's samples were accepted by the "
          "sink (queue() returned the full count)");
    check(verified_nonzero_consume,
          "ROM mode: the sink consumed the nonzero samples (queued_bytes "
          "decreased after resume within the bounded wait)");
    check(queue_refused == 0,
          "ROM mode: no samples refused by the sink (got " +
          std::to_string(queue_refused) + " refused)");
    sink.close();
}

}  // namespace

int main() {
    if (SDL_Init(0) != 0) {
        std::cerr << "SDL_Init failed: " << SDL_GetError() << "\n";
        return 2;
    }
    test_open_queue_cap_pause_clear();
    test_failed_device();
    if (const char* rom = std::getenv("BLUENES_TEST_ROM")) {
        test_optional_rom_pcm(rom);
    }
    SDL_Quit();
    if (failures != 0) {
        std::cerr << "audio_sink_dummy_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "audio_sink_dummy_test: PASS\n";
    return 0;
}
