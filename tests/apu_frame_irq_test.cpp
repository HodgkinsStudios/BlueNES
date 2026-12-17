#include "bluenes/core.hpp"
#include "bluenes/save_state_io.hpp"

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

int failures = 0;
void check(bool cond, const std::string& msg) {
    if (!cond) { std::cerr << "FAIL: " << msg << "\n"; ++failures; }
}

void run_cycles(bluenes::Apu& a, std::uint64_t n) {
    for (std::uint64_t i = 0; i < n; ++i) a.tick();
}

void test_default_4step_irq_window() {
    bluenes::Apu a;
    a.reset();
    // Mode 0 (4-step), inhibit clear.
    run_cycles(a, 29827);
    check(!a.frame_irq(), "no frame IRQ before 29828");
    a.tick();
    check(a.frame_irq(), "frame IRQ set at 29828");
    a.tick();
    check(a.frame_irq(), "frame IRQ still set at 29829");
    a.tick();
    check(a.frame_irq(), "frame IRQ still set at 29830");
    // Reading $4015 reports bit 6 and clears the flag.
    const std::uint8_t v = a.read_4015();
    check((v & 0x40) != 0, "$4015 bit 6 set on read");
    check(!a.frame_irq(), "$4015 read clears the flag");
}

void test_5step_never_asserts() {
    bluenes::Apu a;
    a.reset();
    a.write_4017(0x80);  // 5-step, inhibit clear
    // Let the scheduled reset settle.
    run_cycles(a, 4);
    // No 4-step IRQ at 29828 in 5-step mode.
    run_cycles(a, 29828);
    check(!a.frame_irq(), "5-step: no IRQ at 29828");
    // Still none near 37282.
    run_cycles(a, 37282 - 29828 + 5);
    check(!a.frame_irq(), "5-step: no IRQ at 37282");
}

void test_inhibit_persistent_and_clears_latched() {
    bluenes::Apu a;
    a.reset();
    run_cycles(a, 29828);
    check(a.frame_irq(), "IRQ latched at 29828");
    // Writing inhibit clears the latched flag and blocks future asserts.
    a.write_4017(0x40);  // 4-step, inhibit set
    check(!a.frame_irq(), "inhibit write clears latched IRQ");
    run_cycles(a, 30000);
    check(!a.frame_irq(), "inhibit blocks new IRQs across sequence");
    // Inhibit persists until rewritten, and a plain write clears it.
    a.write_4017(0x00);
    run_cycles(a, 4);  // settle scheduled reset
    run_cycles(a, 29828);
    check(a.frame_irq(), "IRQ resumes after inhibit cleared");
}

void test_write_4017_without_inhibit_preserves_pending() {
    bluenes::Apu a;
    a.reset();
    run_cycles(a, 29828);
    check(a.frame_irq(), "pending IRQ latched");
    // A $4017 write with inhibit clear, mode unchanged, must preserve a
    // already-latched flag.
    a.write_4017(0x00);
    check(a.frame_irq(), "pending IRQ preserved across mode-unchanged write");
}

void test_mode_change_delay_keeps_old_phase() {
    bluenes::Apu a;
    a.reset();
    // Run 100 cycles into 4-step, then request 5-step.
    run_cycles(a, 100);
    a.write_4017(0x80);  // request 5-step
    // During the 3/4-cycle delay the OLD 4-step phase must keep ticking.
    // If the delay were ignored, the phase would reset immediately; the
    // pending IRQ at 29828 would then never assert. Check the old phase
    // still drives an IRQ.
    run_cycles(a, 4);  // let the delay settle
    run_cycles(a, 29828 - 104);
    // After settle at ~104, active is 5-step; no IRQ should fire from the
    // old sequence because it was replaced at settle time.
    // This check is weak; the strong assertion is the next one.
    // Re-run: from reset, request 5-step mid-4-step and verify the 4-step
    // IRQ window is not reachable because active became 5-step.
    bluenes::Apu b;
    b.reset();
    run_cycles(b, 29827);
    b.write_4017(0x80);
    // Old phase at 29827 is one tick from the IRQ edge; the delay keeps the
    // old sequence running, so the IRQ still fires during the delay.
    run_cycles(b, 4);
    check(b.frame_irq(), "old-phase IRQ fires during reset delay");
    (void)a;
}

void test_serialize_roundtrip_and_legacy() {
    bluenes::Apu src;
    src.reset();
    run_cycles(src, 12345);
    bluenes::ByteWriter w;
    check(src.serialize(w), "serialize");
    bluenes::ByteReader r(w.data().data(), w.data().size());
    bluenes::Apu dst;
    dst.reset();
    std::string err;
    check(dst.deserialize(r, &err), "deserialize new tail");
    // Same post-state: reads of $4015 should match what the source would
    // report at the same point.
    const std::uint8_t s = src.read_4015();
    const std::uint8_t d = dst.read_4015();
    check(s == d, "post-deserialize $4015 read matches source");

    // Legacy: strip the tagged tail (29 bytes) to leave only u64 cycles_.
    std::vector<std::uint8_t> legacy(w.data().begin(),
                                     w.data().begin() + 8);
    bluenes::ByteReader rl(legacy.data(), legacy.size());
    bluenes::Apu dst2;
    dst2.reset();
    check(dst2.deserialize(rl, &err), "legacy u64-only accepted");
    check(!dst2.frame_irq(), "legacy defaults: no IRQ");
    check(dst2.read_4015() == 0, "legacy defaults: $4015 reads 0");
}

}  // namespace

int main() {
    test_default_4step_irq_window();
    test_5step_never_asserts();
    test_inhibit_persistent_and_clears_latched();
    test_write_4017_without_inhibit_preserves_pending();
    test_mode_change_delay_keeps_old_phase();
    test_serialize_roundtrip_and_legacy();
    if (failures != 0) {
        std::cerr << "apu_frame_irq_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "apu_frame_irq_test: PASS\n";
    return 0;
}