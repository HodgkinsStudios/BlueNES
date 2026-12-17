#ifndef BLUENES_GAMEPAD_SDL_HPP
#define BLUENES_GAMEPAD_SDL_HPP

#include <cstdint>
#include <string>

#include "bluenes/input_config.hpp"

struct _SDL_GameController;

namespace bluenes {

// Standalone SDL2 gamepad backend. Owns SDL_INIT_GAMECONTROLLER and at most
// one open SDL_GameController. Translates SDL events into calls on
// InputArbiter and exposes the most recent button event for remap capture.
//
// Hotplug: constructor rescans for a pre-attached controller; on removal it
// notifies the arbiter (releasing held bits) and rescans at fresh indices.
// No pending index is cached across removals; SDL indices may shift.
//
// Gameplay and capture are independent. When gameplay input is disabled,
// lifecycle events still flow (hotplug works) but button/axis events are
// not fed to the arbiter and no stale press is synthesized on re-enable.
// Capture records into last_event() whenever capture_enabled() is true,
// regardless of gameplay gating.
class GamepadBackend {
public:
    GamepadBackend();
    ~GamepadBackend();
    GamepadBackend(const GamepadBackend&) = delete;
    GamepadBackend& operator=(const GamepadBackend&) = delete;
    GamepadBackend(GamepadBackend&& other) noexcept;
    GamepadBackend& operator=(GamepadBackend&& other) noexcept;

    bool available() const;
    const std::string& last_error() const;

    // Pump SDL events and feed the arbiter when gameplay is enabled.
    // Call once per GUI frame.
    void poll(InputArbiter& arbiter);

    void set_input_enabled(bool enabled);
    bool input_enabled() const;

    void set_capture_enabled(bool enabled);
    bool capture_enabled() const;

    bool controller_open() const;

    struct CapturedEvent {
        bool valid = false;
        PadButton button = kInputNone;
        bool pressed = false;
    };
    CapturedEvent last_event() const;
    void clear_last_event();

private:
    bool init_ok_ = false;
    std::string last_error_;
    bool input_enabled_ = true;
    bool capture_enabled_ = false;
    CapturedEvent last_event_;

    struct _SDL_GameController* controller_ = nullptr;
    std::int64_t controller_instance_ = -1;

    void try_open(int device_index);
    void close_controller();
    void rescan_for_controller();
};

}  // namespace bluenes

#endif  // BLUENES_GAMEPAD_SDL_HPP