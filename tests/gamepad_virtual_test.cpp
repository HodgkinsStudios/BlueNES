#include <SDL.h>

#include <cstdint>
#include <cstdio>
#include <iostream>
#include <string>

#include "bluenes/gamepad_sdl.hpp"
#include "bluenes/input_config.hpp"

namespace {

int failures = 0;
void check(bool cond, const std::string& msg) {
    if (!cond) { std::cerr << "FAIL: " << msg << "\n"; ++failures; }
}

// Create a virtual game controller. Returns false if SDL refuses; callers
// must treat that as an explicit failure, not a pass.
bool add_virtual_controller(int* out_index) {
    SDL_JoystickType type = SDL_JOYSTICK_TYPE_GAMECONTROLLER;
    const int rc = SDL_JoystickAttachVirtual(
        type, SDL_CONTROLLER_AXIS_MAX, SDL_CONTROLLER_BUTTON_MAX, 0);
    if (rc < 0) {
        std::cerr << "virtual controller attach failed: " << SDL_GetError() << "\n";
        return false;
    }
    if (out_index) *out_index = rc;
    return true;
}

void pump(bluenes::GamepadBackend& gp, bluenes::InputArbiter& arb) {
    SDL_PumpEvents();
    gp.poll(arb);
}

// Emit a controller button event for the given instance as if from SDL.
void emit_button(SDL_JoystickID inst, Uint8 button, bool down) {
    SDL_Event e;
    SDL_zero(e);
    e.type = down ? SDL_CONTROLLERBUTTONDOWN : SDL_CONTROLLERBUTTONUP;
    e.cbutton.which = inst;
    e.cbutton.button = button;
    e.cbutton.state = down ? SDL_PRESSED : SDL_RELEASED;
    SDL_PushEvent(&e);
}

void emit_axis(SDL_JoystickID inst, Uint8 axis, Sint16 value) {
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_CONTROLLERAXISMOTION;
    e.caxis.which = inst;
    e.caxis.axis = axis;
    e.caxis.value = value;
    SDL_PushEvent(&e);
}

}  // namespace

int main() {
    // Use the joystick subsystem explicitly so a headless CI run works.
    if (SDL_Init(SDL_INIT_JOYSTICK | SDL_INIT_GAMECONTROLLER | SDL_INIT_EVENTS) != 0) {
        std::cerr << "SDL init failed: " << SDL_GetError() << "\n";
        return 2;
    }

    int idx1 = -1;
    if (!add_virtual_controller(&idx1)) {
        std::cerr << "virtual controller 1 required for this test\n";
        SDL_Quit();
        return 2;
    }
    SDL_JoystickID id1 = SDL_JoystickGetDeviceInstanceID(idx1);
    check(id1 >= 0, "virtual controller 1 has an instance id");

    // Backend is constructed AFTER the virtual controller exists, so the
    // pre-attached controller must be discovered by rescan in the ctor.
    bluenes::InputConfig cfg;
    bluenes::InputArbiter arb(cfg);
    bluenes::GamepadBackend gp;
    check(gp.available(), "backend reports available");
    check(gp.controller_open(), "pre-attached controller opened in ctor");

    // Button A (SDL button 0) maps to NES A (bit 0x01).
    emit_button(id1, SDL_CONTROLLER_BUTTON_A, true);
    pump(gp, arb);
    check(arb.active_device() == bluenes::ActiveDevice::kGamepad,
          "button A switches active device to gamepad");
    check((arb.current_pad_mask() & 0x01) != 0, "A bit set");

    // Stale event from an unrelated instance must be ignored.
    emit_button(static_cast<SDL_JoystickID>(id1 + 9999),
                SDL_CONTROLLER_BUTTON_B, true);
    pump(gp, arb);
    check((arb.current_pad_mask() & 0x02) == 0, "stale instance event ignored");

    // D-pad Right is SDL button 14 -> NES Right (bit 0x80).
    emit_button(id1, SDL_CONTROLLER_BUTTON_DPAD_RIGHT, true);
    pump(gp, arb);
    check((arb.current_pad_mask() & 0x80) != 0, "D-pad Right bit set");

    // Left stick axis X positive beyond dead zone -> Right (0x80).
    emit_button(id1, SDL_CONTROLLER_BUTTON_DPAD_RIGHT, false);
    pump(gp, arb);
    emit_axis(id1, SDL_CONTROLLER_AXIS_LEFTX, 30000);
    pump(gp, arb);
    check((arb.current_pad_mask() & 0x80) != 0, "stick Right bit set");

    // Second controller connects while the first is open. Backend keeps the
    // first open; the second is seen but not attached.
    int idx2 = -1;
    if (!add_virtual_controller(&idx2)) {
        std::cerr << "virtual controller 2 required for this test\n";
        SDL_Quit();
        return 2;
    }
    check(idx2 != idx1, "second virtual controller got a distinct index");
    pump(gp, arb);
    check(gp.controller_open(), "first controller still open after second plug");

    // First detaches while stick Right is held. Held bits must clear; the
    // arbiter must be told of the disconnect; and the backend must rescan
    // and open the second controller at its shifted index.
    SDL_JoystickDetachVirtual(idx1);
    pump(gp, arb);
    check(gp.controller_open(), "backend re-opened with the second controller");
    check(arb.current_pad_mask() == 0,
          "held gamepad bits cleared after disconnect");
    check(arb.active_device() != bluenes::ActiveDevice::kGamepad,
          "active device no longer gamepad after disconnect");

    // Find the second controller's current instance ID (its index may have
    // shifted after the removal). Feed a button from it and verify mapping.
    SDL_JoystickID id2 = -1;
    const int n = SDL_NumJoysticks();
    for (int i = 0; i < n; ++i) {
        if (SDL_IsGameController(i)) {
            const SDL_JoystickID cand = SDL_JoystickGetDeviceInstanceID(i);
            if (cand >= 0) { id2 = cand; break; }
        }
    }
    check(id2 >= 0, "second controller has a live instance id");
    emit_button(id2, SDL_CONTROLLER_BUTTON_START, true);
    pump(gp, arb);
    check((arb.current_pad_mask() & 0x08) != 0, "Start bit set on second controller");

    // Capture while gameplay is gated off: events record into last_event
    // but the arbiter receives nothing.
    gp.set_input_enabled(false);
    gp.set_capture_enabled(true);
    gp.clear_last_event();
    emit_button(id2, SDL_CONTROLLER_BUTTON_Y, true);  // SDL Y, not bound
    pump(gp, arb);
    const auto ev = gp.last_event();
    check(ev.valid, "capture recorded an event while gameplay disabled");
    check(ev.button == SDL_CONTROLLER_BUTTON_Y, "capture button is SDL Y");
    // The arbiter must not have received it: Y is not in the NES mask.
    check((arb.current_pad_mask() & 0x08) == 0x08, "Start bit unchanged by Y");

    // Re-enable gameplay. The still-held Start from before must not have
    // been released by the gating (Start was pressed before disabling);
    // the backend delivers the next event normally.
    gp.set_capture_enabled(false);
    gp.set_input_enabled(true);
    emit_button(id2, SDL_CONTROLLER_BUTTON_START, false);
    pump(gp, arb);
    check((arb.current_pad_mask() & 0x08) == 0, "Start bit cleared on release");

    // Cleanup: detach the remaining virtual controller.
    if (idx2 >= 0) SDL_JoystickDetachVirtual(idx2);
    SDL_Quit();

    if (failures != 0) {
        std::cerr << "gamepad_virtual_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "gamepad_virtual_test: PASS\n";
    return 0;
}