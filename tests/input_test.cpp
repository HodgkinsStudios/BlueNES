#include "bluenes/input_config.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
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

std::string make_temp_root() {
    std::string tmpl = "/tmp/bluenes_input_test_XXXXXX";
    std::vector<char> buf(tmpl.begin(), tmpl.end());
    buf.push_back('\0');
    char* d = ::mkdtemp(buf.data());
    if (!d) return std::string();
    return std::string(d);
}
void rm_tree(const std::string& root) {
    const std::string cmd = "rm -rf '" + root + "'";
    (void)std::system(cmd.c_str());
}
void write_file(const std::string& path, const std::string& s) {
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return;
    std::fwrite(s.data(), 1, s.size(), f);
    std::fclose(f);
}

void test_roundtrip_bindings() {
    const std::string root = make_temp_root();
    // Baseline: the defaults are the documented SDL_CONTROLLER_BUTTON values.
    bluenes::InputConfig base;
    check(base.pad[0] == 0 && base.pad[1] == 1, "default pad A=0, B=1");
    check(base.pad[2] == 4 && base.pad[3] == 6, "default pad Select=4, Start=6");
    check(base.pad[4] == 11 && base.pad[5] == 12, "default pad Up=11, Down=12");
    check(base.pad[6] == 13 && base.pad[7] == 14, "default pad Left=13, Right=14");

    // Distinct non-default values so a parser that ignores pad_* is caught.
    bluenes::InputConfig cfg;
    cfg.kb[0] = 111; cfg.kb[7] = 222;
    cfg.pad[0] = 42;  cfg.pad[3] = 99;  cfg.pad[5] = 123;  cfg.pad[7] = 200;
    cfg.save_kb = 70; cfg.load_kb = 71;
    cfg.save_pad = 90; cfg.load_pad = 91;
    cfg.stick_deadzone = 12345;
    cfg.prefer = bluenes::ActiveDevice::kGamepad;
    std::string err;
    check(cfg.save(root, &err), "save succeeds");

    bluenes::InputConfig loaded;
    check(loaded.load(root, &err), "load succeeds");
    check(loaded.kb[0] == 111 && loaded.kb[7] == 222, "kb round-trips");
    check(loaded.pad[0] == 42,  "pad[0] round-trips (non-default)");
    check(loaded.pad[3] == 99,  "pad[3] round-trips (non-default)");
    check(loaded.pad[5] == 123, "pad[5] round-trips (non-default)");
    check(loaded.pad[7] == 200, "pad[7] round-trips (non-default)");
    // Defaults untouched where we did not set them.
    check(loaded.pad[1] == 1 && loaded.pad[2] == 4 && loaded.pad[4] == 11 &&
          loaded.pad[6] == 13, "unmodified pad defaults survive round-trip");
    check(loaded.save_kb == 70 && loaded.load_kb == 71, "kb action round-trips");
    check(loaded.save_pad == 90 && loaded.load_pad == 91, "pad action round-trips");
    check(loaded.stick_deadzone == 12345, "deadzone round-trips");
    check(loaded.prefer == bluenes::ActiveDevice::kGamepad, "prefer round-trips");
    rm_tree(root);
}

void test_malformed_rejected() {
    const std::string root = make_temp_root();
    write_file(root + "/input.cfg", "kb_0=notanint\n");
    bluenes::InputConfig cfg;
    std::string err;
    check(!cfg.load(root, &err), "malformed value rejected");
    check(!err.empty(), "malformed error message set");
    write_file(root + "/input.cfg", "no_equals_here\n");
    bluenes::InputConfig cfg2;
    check(!cfg2.load(root, &err), "line without '=' rejected");
    rm_tree(root);
}

void test_genuine_device_switch() {
    bluenes::InputConfig cfg;
    bluenes::InputArbiter a(cfg);
    check(a.active_device() == bluenes::ActiveDevice::kKeyboard, "initial device is keyboard");
    a.gamepad_button_down(cfg.pad[0]);
    check(a.active_device() == bluenes::ActiveDevice::kGamepad, "gamepad A switches to gamepad");
    check(a.current_pad_mask() == 0x01, "mask has A bit");
    a.gamepad_button_up(cfg.pad[0]);
    a.keyboard_down(cfg.kb[1]);
    check(a.active_device() == bluenes::ActiveDevice::kKeyboard, "keyboard B switches back");
    check(a.current_pad_mask() == 0x02, "mask has B bit");
}

void test_no_switch_on_deadzone_noise() {
    bluenes::InputConfig cfg;
    bluenes::InputArbiter a(cfg);
    a.keyboard_down(cfg.kb[0]);
    check(a.active_device() == bluenes::ActiveDevice::kKeyboard, "keyboard active");
    const int dz = cfg.stick_deadzone;
    a.gamepad_axis(0, dz - 1);
    a.gamepad_axis(1, dz - 1);
    check(a.active_device() == bluenes::ActiveDevice::kKeyboard, "inside dead zone: no switch");
    check(a.current_pad_mask() == 0x01, "mask unchanged (keyboard A)");
    a.gamepad_axis(0, -(dz - 1));
    check(a.active_device() == bluenes::ActiveDevice::kKeyboard, "negative inside dead zone: no switch");
}

void test_no_switch_on_held_repeat() {
    bluenes::InputConfig cfg;
    bluenes::InputArbiter a(cfg);
    a.gamepad_button_down(cfg.pad[0]);
    check(a.active_device() == bluenes::ActiveDevice::kGamepad, "gamepad active after press");
    // Keyboard takes over while gamepad A is still held.
    a.keyboard_down(cfg.kb[1]);
    check(a.active_device() == bluenes::ActiveDevice::kKeyboard, "keyboard takes over");
    // Repeating the same gamepad button (already held) must not switch back.
    a.gamepad_button_down(cfg.pad[0]);
    check(a.active_device() == bluenes::ActiveDevice::kKeyboard, "held repeat does not switch");
}

void test_dpad_survives_stick_neutral() {
    bluenes::InputConfig cfg;
    bluenes::InputArbiter a(cfg);
    // Hold D-pad Left (pad[6] = 13) and push stick Left then neutral.
    a.gamepad_button_down(cfg.pad[6]);
    a.gamepad_axis(0, -30000);
    check((a.current_pad_mask() & 0x40) != 0, "Left bit set with d-pad+stick");
    a.gamepad_axis(0, 0);
    check((a.current_pad_mask() & 0x40) != 0, "d-pad Left survives stick neutral");
}

void test_reversed_stick_takes_over_after_keyboard() {
    bluenes::InputConfig cfg;
    bluenes::InputArbiter a(cfg);
    a.gamepad_axis(0, 30000);
    check(a.active_device() == bluenes::ActiveDevice::kGamepad, "stick takes over initially");
    a.keyboard_down(cfg.kb[0]);
    check(a.active_device() == bluenes::ActiveDevice::kKeyboard, "keyboard takes over");
    // Repeating same stick direction must not switch back.
    a.gamepad_axis(0, 30000);
    check(a.active_device() == bluenes::ActiveDevice::kKeyboard, "same direction repeat does not switch");
    // Reversal to opposite direction is genuine input and switches back.
    a.gamepad_axis(0, -30000);
    check(a.active_device() == bluenes::ActiveDevice::kGamepad, "reversed stick takes over");
}

void test_clear_on_disconnect_and_focus_loss() {
    bluenes::InputConfig cfg;
    bluenes::InputArbiter a(cfg);
    a.gamepad_button_down(cfg.pad[0]);
    a.gamepad_axis(0, 30000);
    a.gamepad_disconnected();
    check(a.current_pad_mask() == 0, "disconnect clears gamepad bits");
    check(a.active_device() == bluenes::ActiveDevice::kNone, "disconnect resets to none");
    // Focus loss while keyboard held.
    a.keyboard_down(cfg.kb[2]);
    a.release_all();
    check(a.current_pad_mask() == 0, "release_all clears keyboard bits");
}

void test_save_load_action_levels() {
    bluenes::InputConfig cfg;
    cfg.save_kb = 70; cfg.load_kb = 71;
    cfg.save_pad = 9; cfg.load_pad = 10;
    bluenes::InputArbiter a(cfg);
    check(!a.save_action_down() && !a.load_action_down(), "actions initially up");
    a.keyboard_down(70);
    check(a.save_action_down(), "keyboard save action down");
    a.keyboard_up(70);
    check(!a.save_action_down(), "keyboard save action up");
    a.keyboard_down(71);
    check(a.load_action_down(), "keyboard load action down");
    a.keyboard_up(71);
    a.gamepad_button_down(9);
    check(a.save_action_down(), "gamepad save action down");
    a.gamepad_button_up(9);
    a.gamepad_button_down(10);
    check(a.load_action_down(), "gamepad load action down");
    a.gamepad_button_up(10);
    check(!a.load_action_down(), "gamepad load action up");
}

}  // namespace

int main() {
    test_roundtrip_bindings();
    test_malformed_rejected();
    test_genuine_device_switch();
    test_no_switch_on_deadzone_noise();
    test_no_switch_on_held_repeat();
    test_dpad_survives_stick_neutral();
    test_reversed_stick_takes_over_after_keyboard();
    test_clear_on_disconnect_and_focus_loss();
    test_save_load_action_levels();
    if (failures != 0) { std::cerr << "input_test: " << failures << " failure(s)\n"; return 1; }
    std::cout << "input_test: PASS\n";
    return 0;
}