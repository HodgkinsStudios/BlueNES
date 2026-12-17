#include "bluenes/gamepad_sdl.hpp"

#include <SDL.h>

namespace bluenes {

GamepadBackend::GamepadBackend() {
    if (SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER) != 0) {
        init_ok_ = false;
        last_error_ = SDL_GetError();
        return;
    }
    init_ok_ = true;
    rescan_for_controller();
}

GamepadBackend::~GamepadBackend() {
    close_controller();
    if (init_ok_) SDL_QuitSubSystem(SDL_INIT_GAMECONTROLLER);
}

GamepadBackend::GamepadBackend(GamepadBackend&& o) noexcept
    : init_ok_(o.init_ok_), last_error_(std::move(o.last_error_)),
      input_enabled_(o.input_enabled_), capture_enabled_(o.capture_enabled_),
      last_event_(o.last_event_), controller_(o.controller_),
      controller_instance_(o.controller_instance_) {
    o.init_ok_ = false;
    o.controller_ = nullptr;
    o.controller_instance_ = -1;
}

GamepadBackend& GamepadBackend::operator=(GamepadBackend&& o) noexcept {
    if (this != &o) {
        close_controller();
        if (init_ok_) SDL_QuitSubSystem(SDL_INIT_GAMECONTROLLER);
        init_ok_ = o.init_ok_;
        last_error_ = std::move(o.last_error_);
        input_enabled_ = o.input_enabled_;
        capture_enabled_ = o.capture_enabled_;
        last_event_ = o.last_event_;
        controller_ = o.controller_;
        controller_instance_ = o.controller_instance_;
        o.init_ok_ = false;
        o.controller_ = nullptr;
        o.controller_instance_ = -1;
    }
    return *this;
}

bool GamepadBackend::available() const { return init_ok_; }
const std::string& GamepadBackend::last_error() const { return last_error_; }
bool GamepadBackend::controller_open() const { return controller_ != nullptr; }

void GamepadBackend::set_input_enabled(bool e) { input_enabled_ = e; }
bool GamepadBackend::input_enabled() const { return input_enabled_; }
void GamepadBackend::set_capture_enabled(bool e) { capture_enabled_ = e; }
bool GamepadBackend::capture_enabled() const { return capture_enabled_; }

GamepadBackend::CapturedEvent GamepadBackend::last_event() const { return last_event_; }
void GamepadBackend::clear_last_event() { last_event_ = CapturedEvent{}; }

void GamepadBackend::try_open(int device_index) {
    if (!init_ok_ || controller_ != nullptr) return;
    if (device_index < 0) return;
    if (!SDL_IsGameController(device_index)) return;
    SDL_GameController* gc = SDL_GameControllerOpen(device_index);
    if (!gc) { last_error_ = SDL_GetError(); return; }
    controller_ = gc;
    controller_instance_ = SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(gc));
}

void GamepadBackend::close_controller() {
    if (controller_) { SDL_GameControllerClose(controller_); controller_ = nullptr; }
    controller_instance_ = -1;
}

void GamepadBackend::rescan_for_controller() {
    if (!init_ok_ || controller_ != nullptr) return;
    SDL_PumpEvents();
    const int n = SDL_NumJoysticks();
    for (int i = 0; i < n; ++i) {
        if (SDL_IsGameController(i)) {
            try_open(i);
            if (controller_ != nullptr) return;
        }
    }
}

void GamepadBackend::poll(InputArbiter& arbiter) {
    if (!init_ok_) return;  // subsystem failed; do not drain host queue

    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        switch (ev.type) {
            case SDL_CONTROLLERDEVICEADDED: {
                if (controller_ == nullptr) try_open(ev.cdevice.which);
                break;
            }
            case SDL_CONTROLLERDEVICEREMOVED: {
                if (controller_ != nullptr &&
                    ev.cdevice.which == static_cast<SDL_JoystickID>(controller_instance_)) {
                    close_controller();
                    arbiter.gamepad_disconnected();
                    rescan_for_controller();
                    if (controller_ != nullptr) arbiter.gamepad_connected();
                }
                break;
            }
            case SDL_CONTROLLERBUTTONDOWN:
            case SDL_CONTROLLERBUTTONUP: {
                if (controller_ == nullptr) break;
                if (ev.cbutton.which != static_cast<SDL_JoystickID>(controller_instance_)) break;
                const PadButton b = static_cast<PadButton>(ev.cbutton.button);
                const bool pressed = (ev.type == SDL_CONTROLLERBUTTONDOWN);
                if (capture_enabled_) {
                    // Latch the first press until the dialog clears it. A
                    // press that arrives as a matched down/up pair within
                    // one poll must not be overwritten by the release.
                    if (!last_event_.valid ||
                        (pressed && !last_event_.pressed)) {
                        last_event_ = CapturedEvent{true, b, pressed};
                    }
                }
                if (input_enabled_) {
                    if (pressed) arbiter.gamepad_button_down(b);
                    else arbiter.gamepad_button_up(b);
                }
                break;
            }
            case SDL_CONTROLLERAXISMOTION: {
                if (controller_ == nullptr) break;
                if (ev.caxis.which != static_cast<SDL_JoystickID>(controller_instance_)) break;
                if (!input_enabled_) break;
                int ax = -1;
                if (ev.caxis.axis == SDL_CONTROLLER_AXIS_LEFTX) ax = 0;
                else if (ev.caxis.axis == SDL_CONTROLLER_AXIS_LEFTY) ax = 1;
                if (ax >= 0) arbiter.gamepad_axis(ax, static_cast<int>(ev.caxis.value));
                break;
            }
            default:
                break;
        }
    }
}

}  // namespace bluenes