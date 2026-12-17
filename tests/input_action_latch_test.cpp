#include "bluenes/input_config.hpp"

#include <cstdint>
#include <iostream>
#include <string>

namespace {

int failures = 0;
void check(bool cond, const std::string& msg) {
    if (!cond) { std::cerr << "FAIL: " << msg << "\n"; ++failures; }
}

bluenes::InputConfig make_cfg() {
    bluenes::InputConfig c;
    c.save_kb = 70; c.load_kb = 71;
    c.save_pad = 9; c.load_pad = 10;
    return c;
}

void test_press_and_release_same_poll_sets_pending() {
    bluenes::InputConfig c = make_cfg();
    bluenes::InputArbiter a(c);
    // Tap: down then up before any consume.
    a.keyboard_down(c.save_kb);
    a.keyboard_up(c.save_kb);
    check(a.consume_save_action_press(), "press+release same poll sets pending");
    check(!a.consume_save_action_press(), "pending cleared after one consume");
}

void test_held_repeat_does_not_reset_pending() {
    bluenes::InputConfig c = make_cfg();
    bluenes::InputArbiter a(c);
    a.keyboard_down(c.save_kb);
    check(a.consume_save_action_press(), "first press consumed");
    // Held: repeated down events while already held must not re-arm.
    a.keyboard_down(c.save_kb);
    a.keyboard_down(c.save_kb);
    check(!a.consume_save_action_press(), "held repeat does not re-arm pending");
    // Release then re-press: new edge fires.
    a.keyboard_up(c.save_kb);
    a.keyboard_down(c.save_kb);
    check(a.consume_save_action_press(), "re-press after release re-arms");
}

void test_gamepad_action_latch() {
    bluenes::InputConfig c = make_cfg();
    bluenes::InputArbiter a(c);
    a.gamepad_button_down(c.load_pad);
    a.gamepad_button_up(c.load_pad);
    check(a.consume_load_action_press(), "gamepad press+release sets pending");
    check(!a.consume_load_action_press(), "gamepad pending cleared after consume");
    // Same-device repeat suppressed.
    a.gamepad_button_down(c.load_pad);
    check(a.consume_load_action_press(), "gamepad press consumed");
    a.gamepad_button_down(c.load_pad);
    check(!a.consume_load_action_press(), "gamepad held repeat suppressed");
}

void test_mixed_device_action_latch() {
    bluenes::InputConfig c = make_cfg();
    bluenes::InputArbiter a(c);
    // Keyboard save and gamepad save are independent sources for the same
    // action; either can arm the pending flag.
    a.keyboard_down(c.save_kb);
    check(a.consume_save_action_press(), "kb save consumed");
    a.keyboard_up(c.save_kb);            // release before next test
    a.gamepad_button_down(c.save_pad);
    check(a.consume_save_action_press(), "pad save consumed");
    a.gamepad_button_up(c.save_pad);     // release before next test

    // Both simultaneously: two fresh 0->1 edges land in the same poll.
    // They coalesce into a single pending flag that one consume clears.
    a.keyboard_down(c.save_kb);
    a.gamepad_button_down(c.save_pad);
    a.keyboard_up(c.save_kb);
    a.gamepad_button_up(c.save_pad);
    check(a.consume_save_action_press(), "coalesced pending after simultaneous press");
    check(!a.consume_save_action_press(), "no second pending after coalesced consume");
}

void test_release_all_discards_pending() {
    bluenes::InputConfig c = make_cfg();
    bluenes::InputArbiter a(c);
    a.keyboard_down(c.save_kb);
    a.keyboard_down(c.load_kb);
    a.release_all();
    check(!a.consume_save_action_press(), "release_all discards save pending");
    check(!a.consume_load_action_press(), "release_all discards load pending");
}

void test_discard_action_presses_discards() {
    bluenes::InputConfig c = make_cfg();
    bluenes::InputArbiter a(c);
    a.keyboard_down(c.save_kb);
    a.keyboard_up(c.save_kb);
    a.keyboard_down(c.load_kb);
    a.keyboard_up(c.load_kb);
    a.discard_action_presses();
    check(!a.consume_save_action_press(), "discard clears save pending");
    check(!a.consume_load_action_press(), "discard clears load pending");
}

void test_level_accessor_still_reflects_held() {
    // Sanity: the old level accessors (save_action_down / load_action_down)
    // still reflect held state and are not affected by the latch lifecycle.
    bluenes::InputConfig c = make_cfg();
    bluenes::InputArbiter a(c);
    check(!a.save_action_down(), "level: save not down initially");
    a.keyboard_down(c.save_kb);
    check(a.save_action_down(), "level: save down while held");
    (void)a.consume_save_action_press();
    check(a.save_action_down(), "level: save still down after consume");
    a.keyboard_up(c.save_kb);
    check(!a.save_action_down(), "level: save up after release");
}

}  // namespace

int main() {
    test_press_and_release_same_poll_sets_pending();
    test_held_repeat_does_not_reset_pending();
    test_gamepad_action_latch();
    test_mixed_device_action_latch();
    test_release_all_discards_pending();
    test_discard_action_presses_discards();
    test_level_accessor_still_reflects_held();
    if (failures != 0) {
        std::cerr << "input_action_latch_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "input_action_latch_test: PASS\n";
    return 0;
}