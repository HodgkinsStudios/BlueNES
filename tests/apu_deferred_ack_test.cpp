#include "bluenes/core.hpp"

#include <cstdint>
#include <iostream>
#include <string>

namespace {

int failures = 0;
void check(bool cond, const std::string& msg) {
    if (!cond) { std::cerr << "FAIL: " << msg << "\n"; ++failures; }
}

// A minimal stand-in for "the CPU performs a $4015 read at this APU cycle".
// It just calls read_4015 — the APU's tick() must have been called to the
// desired cycle count beforehand. The deferred-ack clear happens inside
// tick() on the get beat, not in read_4015, so this helper does NOT do any
// get-phase handling itself.
std::uint8_t read4015_now(bluenes::Apu& a) { return a.read_4015(); }

void run_to(bluenes::Apu& a, std::uint64_t target_cycles) {
    while (a.cycles() < target_cycles) a.tick();
}

void test_off_mode_immediate_ack() {
    bluenes::Apu a;
    a.reset();
    a.set_deferred_ack_enabled(false);
    run_to(a, 29828);  // natural IRQ window
    check(a.frame_irq(), "IRQ set at 29828");
    const std::uint8_t r = read4015_now(a);
    check((r & 0x40) != 0, "off mode: read sees bit 6");
    check(!a.frame_irq(), "off mode: read clears immediately (CP033)");
    // No pending ACK; on the next get beat nothing further happens.
    a.tick();  // cycle 29829
    check(a.frame_irq(), "IRQ re-asserts at 29829");
}

void test_on_mode_first_read_schedules_no_clear() {
    // With deferred-ack ON, the read that sees bit 6 leaves the flag set
    // and schedules an ACK. The flag clears only on the next get beat of
    // the APU's own cycles_ (GetOnEven: even cycles are get).
    bluenes::Apu a;
    a.reset();
    a.set_deferred_ack_enabled(true);
    // Run to cycle 29829 (odd) — not a get beat under GetOnEven.
    // The natural IRQ window asserts the flag at 29828 (even) onward.
    run_to(a, 29828);
    check(a.frame_irq(), "IRQ set at 29828 (even, get beat)");
    // At this moment the flag is set but no read has happened yet; there
    // is no pending ACK yet, so tick() must not clear it.
    a.tick();  // to 29829 (odd, put beat)
    check(a.frame_irq(), "IRQ still set at 29829 without a read");
    // Now perform a read: schedules ack_pending_, leaves flag set.
    const std::uint8_t r1 = read4015_now(a);
    check((r1 & 0x40) != 0, "first read sees bit 6 set");
    check(a.frame_irq(), "flag still set after scheduling (deferred)");
    // Advance to 29830 (even, get beat). The tick into 29830 should clear
    // the pending ACK (and the flag). But 29830 is still in the IRQ window
    // so the natural window may re-set it in the same tick.
    a.tick();  // to 29830 (even, get beat)
    // The tick clears ack_pending_ and the flag, then the natural window
    // asserts the flag again (29830 is the last window cycle).
    check(a.frame_irq(), "IRQ re-asserted at 29830 (same tick as clear)");
}

void test_on_mode_get_beat_clears_flag() {
    // Run past the entire IRQ window before scheduling the ACK, so the
    // re-assertion at 29829/29830 does not confound the clear test. Under
    // the chosen convention, even APU cycles are get; odd are put.
    bluenes::Apu a;
    a.reset();
    a.set_deferred_ack_enabled(true);
    run_to(a, 29828);           // natural IRQ window begins; flag set
    check(a.frame_irq(), "IRQ set at 29828");
    const std::uint8_t r1 = read4015_now(a);
    check((r1 & 0x40) != 0, "read at 29828 sees bit 6");
    // Advance past the window without any read, so the flag's natural
    // re-assertions at 29829/29830 do not fight the ACK test.
    run_to(a, 29831);           // past the window
    // Now schedule the ACK from a fresh read at cycle 29832 (even = get).
    // This read sees bit 6 set (the flag was re-asserted at 29830 and stays
    // set until the ACK clears it).
    check(a.frame_irq(), "flag still set at 29831 (no read cleared yet)");
    run_to(a, 29832);           // get beat
    const std::uint8_t r2 = read4015_now(a);
    check((r2 & 0x40) != 0, "read at 29832 sees bit 6 (schedules ACK)");
    // Tick to 29833 (put, odd): the pending ACK has NOT cleared yet (it
    // clears on the next get beat).
    a.tick();
    check(a.frame_irq(), "flag still set at 29833 (put beat)");
    // A read at 29833 (put) sees bit 6 set.
    const std::uint8_t r3 = read4015_now(a);
    check((r3 & 0x40) != 0, "read at 29833 (put) sees bit 6");
    // Tick to 29834 (get, even): pending ACK clears.
    a.tick();
    check(!a.frame_irq(), "flag cleared at 29834 (get beat)");
    const std::uint8_t r4 = read4015_now(a);
    check((r4 & 0x40) == 0, "read at 29834 sees bit 6 cleared");
}

void test_read_on_put_next_get_yields_40_00() {
    // Two reads: the first on a put beat sees bit 6 ($40), the next on a
    // get beat sees the ACK applied ($00). This documents the hardware
    // behavior that a read on a put beat does not itself clear (it only
    // schedules the ACK), and the following get beat observes the cleared
    // flag.
    bluenes::Apu a;
    a.reset();
    a.set_deferred_ack_enabled(true);
    // Past the IRQ window: run to 29831, then advance to 29833 (put beat).
    run_to(a, 29831);
    run_to(a, 29833);           // 29833 odd = put
    check(a.frame_irq(), "flag set at 29833");
    // Read at 29833 (put): sees $40, schedules ACK.
    const std::uint8_t r_put = read4015_now(a);
    check((r_put & 0x40) != 0, "read at put beat sees bit 6 set ($40)");
    // Tick to 29834 (get beat): pending ACK clears.
    a.tick();
    check(!a.frame_irq(), "ACK cleared at 29834 (get beat)");
    // Read at 29834 (get): sees $00.
    const std::uint8_t r_get = read4015_now(a);
    check((r_get & 0x40) == 0, "read at get beat sees bit 6 clear ($00)");
}

void test_inhibit_clears_pending() {
    bluenes::Apu a;
    a.reset();
    a.set_deferred_ack_enabled(true);
    run_to(a, 29829);
    const std::uint8_t r = read4015_now(a);
    check((r & 0x40) != 0, "read sees bit 6");
    // Write $4017 with inhibit: clears the flag immediately and also
    // clears ack_pending_.
    a.write_4017(0x40);
    check(!a.frame_irq(), "inhibit clears the flag");
    // Advance a get beat: no pending ACK, and no window reassert (inhibit
    // blocks new IRQs) so flag stays clear.
    run_to(a, 29832);
    check(!a.frame_irq(), "no ACK residue after inhibit");
}

void test_reset_clears_pending() {
    bluenes::Apu a;
    a.reset();
    a.set_deferred_ack_enabled(true);
    run_to(a, 29829);
    (void)read4015_now(a);  // schedules ack
    check(a.frame_irq(), "flag set and ack pending");
    a.reset();
    check(!a.frame_irq(), "reset clears the flag");
    // deferred_ack_enabled_ is preserved across reset in this design (only
    // the state is cleared); the pending ACK is cleared in reset().
    check(a.deferred_ack_enabled(), "deferred-ack setting preserved by reset");
    // No spurious clear on next tick.
    run_to(a, 100);
    check(!a.frame_irq(), "no residual flag after reset + tick");
}

}  // namespace

int main() {
    test_off_mode_immediate_ack();
    test_on_mode_first_read_schedules_no_clear();
    test_on_mode_get_beat_clears_flag();
    test_read_on_put_next_get_yields_40_00();
    test_inhibit_clears_pending();
    test_reset_clears_pending();
    if (failures != 0) {
        std::cerr << "apu_deferred_ack_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "apu_deferred_ack_test: PASS\n";
    return 0;
}
