#include "bluenes/core.hpp"

#include <cstdint>
#include <iostream>
#include <string>

namespace {

int failures = 0;
void check(bool cond, const std::string& msg) {
    if (!cond) { std::cerr << "FAIL: " << msg << "\n"; ++failures; }
}

// Exact tick counts from reset (phase_ = 0, cycles_ = 0). After reset the
// first tick() makes phase_ = 1, so N ticks from reset lands at phase_ = N
// for N in [0, end-of-sequence). Reaching 29828 requires 29828 ticks from
// reset with no intervening writes or reset delay.
//
// The inhibited-window status is visible at phases 29828 and 29829. At
// phase 29830 the sequencer reaches the 4-step end and rolls phase_ back
// to 0 on that same tick, so the phase-29830 observation is made on the
// tick that rolls over: we tick to 29829, then observe after one more
// tick() (which lands at phase 0 with the end-of-sequence effects already
// applied).

void test_four_subtests_i_j_k_l() {
    struct Subtest { std::uint64_t ticks_from_reset; bool expect_bit6; const char* name; };
    const Subtest tests[] = {
        {29827, false, "I (phase 29827)"},
        {29828, true,  "J (phase 29828)"},
        {29829, true,  "K (phase 29829)"},
        {29830, false, "L (phase 29830, rollover)"},
    };
    for (const auto& t : tests) {
        bluenes::Apu a;
        a.reset();
        a.write_4017(0x40);  // inhibit, 4-step; reset delay applies
        // The write's reset delay (3 or 4 ticks) must be consumed before the
        // sequencer restarts; then the phase advances from 0. To reach the
        // target phase from the restart point, tick the delay then the
        // target phase.
        // After reset(), cycles_ = 0 (even) so the delay is 4 ticks; after
        // those the phase is 0 and the new 4-step sequence has begun.
        for (int i = 0; i < 4; ++i) a.tick();
        for (std::uint64_t i = 0; i < t.ticks_from_reset; ++i) a.tick();
        const std::uint8_t status = a.read_4015();
        check(((status & 0x40) != 0) == t.expect_bit6,
              std::string("subtest ") + t.name + ": bit6 expected " +
              (t.expect_bit6 ? "set" : "clear"));
        check(!a.frame_irq(),
              std::string("subtest ") + t.name +
              ": IRQ pin not asserted under inhibit");
    }
}

void test_inhibit_write_clears_latched_flag() {
    bluenes::Apu a;
    a.reset();
    // Advance to phase 29828 with no inhibit: real window sets the latch on
    // the tick that lands on 29828.
    for (std::uint64_t i = 0; i < 29828; ++i) a.tick();
    check(a.frame_irq(), "precondition: real latch set at 29828 without inhibit");
    // Write inhibit at this point (cycles_ even -> 4-tick reset delay).
    a.write_4017(0x40);
    check(!a.frame_irq(), "inhibit write clears the real latch");
    // Consume the 4-tick reset delay, then advance the new sequence to
    // phase 29828 (4 ticks + 29828 ticks = 29832 ticks from the write).
    for (int i = 0; i < 4; ++i) a.tick();
    for (std::uint64_t i = 0; i < 29828; ++i) a.tick();
    const std::uint8_t status = a.read_4015();
    check((status & 0x40) != 0,
          "phase 29828 under inhibit shows bit6 (combinational indication)");
    check(!a.frame_irq(), "IRQ pin not asserted at inhibited phase 29828");
}

void test_normal_reassertion_and_ack_even_and_odd_write() {
    for (int parity = 0; parity < 2; ++parity) {
        bluenes::Apu a;
        a.reset();
        a.set_deferred_ack_enabled(true);
        if (parity == 1) a.tick();  // make cycles_ odd so delay is 3
        a.write_4017(0x00);  // no inhibit, 4-step
        const int delay = (parity == 0) ? 4 : 3;
        for (int i = 0; i < delay; ++i) a.tick();
        // Advance to phase 29828.
        for (std::uint64_t i = 0; i < 29828; ++i) a.tick();
        check(a.frame_irq(), "latch set at 29828 (no inhibit)");
        const std::uint8_t r1 = a.read_4015();
        check((r1 & 0x40) != 0, "read at 29828 sees bit6 set");
        // Tick to 29829 (put): ACK pending, latch still set.
        a.tick();
        check(a.frame_irq(), "latch still set at 29829 (put, ACK pending)");
        // Tick to 29830 (get): ACK clears, and the window's last assert
        // re-sets the latch on the same tick (29830 is within the window).
        a.tick();
        check(a.frame_irq(), "latch re-set at 29830 after ACK cleared it");
        // Second read at 29830 schedules a fresh pending ACK.
        const std::uint8_t r2 = a.read_4015();
        check((r2 & 0x40) != 0, "read at 29830 sees bit6 set (re-set latch)");
        // Tick to 29831 (put): ACK pending, latch still set.
        a.tick();
        check(a.frame_irq(), "latch still set at 29831 (put, new ACK pending)");
        // Tick to 29832 (get): the new ACK clears the latch.
        a.tick();
        check(!a.frame_irq(), "latch cleared at 29832 (get beat)");
        const std::uint8_t r3 = a.read_4015();
        check((r3 & 0x40) == 0, "read at 29832 sees bit6 clear");
    }
}

void test_no_irq_pin_under_inhibit() {
    for (std::uint64_t target : {29828ull, 29829ull, 29830ull}) {
        bluenes::Apu a;
        a.reset();
        a.write_4017(0x40);
        for (int i = 0; i < 4; ++i) a.tick();
        for (std::uint64_t i = 0; i < target; ++i) a.tick();
        check(!a.frame_irq(),
              "IRQ pin not asserted at phase " + std::to_string(target) +
              " under inhibit");
    }
}

}  // namespace

int main() {
    test_four_subtests_i_j_k_l();
    test_inhibit_write_clears_latched_flag();
    test_normal_reassertion_and_ack_even_and_odd_write();
    test_no_irq_pin_under_inhibit();
    if (failures != 0) {
        std::cerr << "apu_inhibit_window_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "apu_inhibit_window_test: PASS\n";
    return 0;
}
