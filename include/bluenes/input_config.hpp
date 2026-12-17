#ifndef BLUENES_INPUT_CONFIG_HPP
#define BLUENES_INPUT_CONFIG_HPP

#include <cstdint>
#include <string>

namespace bluenes {

// Abstract input codes. The GUI maps GTK keyvals to KeyCode and SDL
// gamepad buttons/axes to PadButton. -1 means "unbound".
using KeyCode = int;
using PadButton = int;
constexpr int kInputNone = -1;

// NES button bit assignments, matching Core::set_pad_mask and
// Controller::Button. Save and Load are not NES pad bits; they are named
// actions with keyboard bindings stored for future save-state support.
enum class NesButton : std::uint8_t {
    kA = 0, kB = 1, kSelect = 2, kStart = 3,
    kUp = 4, kDown = 5, kLeft = 6, kRight = 7
};
constexpr int kNesButtonCount = 8;
constexpr std::uint8_t kNesMaskA      = 0x01;
constexpr std::uint8_t kNesMaskB      = 0x02;
constexpr std::uint8_t kNesMaskSelect = 0x04;
constexpr std::uint8_t kNesMaskStart  = 0x08;
constexpr std::uint8_t kNesMaskUp     = 0x10;
constexpr std::uint8_t kNesMaskDown   = 0x20;
constexpr std::uint8_t kNesMaskLeft   = 0x40;
constexpr std::uint8_t kNesMaskRight  = 0x80;

// Named actions outside the NES pad bit set.
enum class NamedAction : std::uint8_t {
    kSaveState = 0,
    kLoadState = 1
};

enum class ActiveDevice : std::uint8_t {
    kNone = 0, kKeyboard = 1, kGamepad = 2
};

// Persistent configuration: bindings, dead zone, initial device preference.
// Defaults are sensible and are used when no config file exists.
struct InputConfig {
    KeyCode kb[kNesButtonCount];        // keyboard binding per NES button
    PadButton pad[kNesButtonCount];     // gamepad binding per NES button
    KeyCode save_kb = kInputNone;       // keyboard binding for Save State
    KeyCode load_kb = kInputNone;       // keyboard binding for Load State
    PadButton save_pad = kInputNone;    // gamepad binding for Save State
    PadButton load_pad = kInputNone;    // gamepad binding for Load State
    int stick_deadzone = 16384;         // 0..32767, SDL axis units
    ActiveDevice prefer = ActiveDevice::kKeyboard;

    InputConfig();

    // Load from <root>/input.cfg. Missing file -> defaults, returns true
    // with *created=false. Malformed file -> returns false with *error set
    // and does not modify *this.
    bool load(const std::string& root, std::string* error, bool* created = nullptr);

    // Save to <root>/input.cfg atomically. Creates root if needed.
    bool save(const std::string& root, std::string* error) const;
};

// Input arbitration and held-button state. Owns no devices; the GUI feeds
// events in and reads the mask out.
class InputArbiter {
public:
    explicit InputArbiter(const InputConfig& cfg);

    // Rebind config (does not clear held state; the GUI may call
    // release_all() if it changes bindings mid-session).
    void set_config(const InputConfig& cfg);

    // Keyboard events. KeyCode is the abstract key from the GUI.
    void keyboard_down(KeyCode key);
    void keyboard_up(KeyCode key);

    // Gamepad button events. PadButton is the abstract button.
    void gamepad_button_down(PadButton button);
    void gamepad_button_up(PadButton button);

    // Gamepad axis event. axis_index is arbitrary; value is -32768..32767.
    // Dead-zone crossing for the standard left stick is interpreted as
    // directional input on the corresponding buttons. The GUI may also feed
    // explicit button events for d-pad; both paths are handled.
    void gamepad_axis(int axis_index, int value);

    // Hotplug signals from the GUI.
    void gamepad_connected();
    void gamepad_disconnected();

    // Release every held button on every device (focus loss, ROM change).
    void release_all();

    // Active device after the most recent genuine input.
    ActiveDevice active_device() const;

    // NES pad bitmask of the currently held buttons on the active device.
    std::uint8_t current_pad_mask() const;

    // True if the named action key is currently held on the keyboard.
    // The GUI polls these to trigger Save/Load; no state is fired here.
    bool save_action_down() const;
    bool load_action_down() const;
    // One-consumable pending press for the Save/Load actions. Set on a 0->1
    // transition of the corresponding action key/button on any device. The
    // pending flag persists across the release and is consumed once by the
    // GUI (returns true and clears). Repeated same-device down events while
    // the button is already held do not re-set the flag (no repeat). A press
    // followed by a release within one poll still leaves the flag set.
    bool consume_save_action_press();
    bool consume_load_action_press();

    // Discard pending action presses without consuming them. Called on
    // focus loss, modal open, or when no ROM is loaded so a latched press
    // does not fire later.
    void discard_action_presses();

private:
    InputConfig cfg_;
    ActiveDevice active_ = ActiveDevice::kKeyboard;

    std::uint8_t kb_held_ = 0;        // NES button bits held on keyboard
    std::uint8_t pad_btn_held_ = 0;   // gamepad button/d-pad bits held
    std::uint8_t stick_held_ = 0;     // gamepad left-stick direction bits
    bool save_kb_held_ = false;
    bool load_kb_held_ = false;
    bool save_pad_held_ = false;
    bool load_pad_held_ = false;
    bool save_press_pending_ = false;
    bool load_press_pending_ = false;

    // Gamepad left-stick state, for dead-zone edge detection.
    int axis_x_ = 0;
    int axis_y_ = 0;
    bool axis_x_active_ = false;
    bool axis_y_active_ = false;
    std::uint8_t stick_x_dir_ = 0;    // current direction bit for X axis (or 0)
    std::uint8_t stick_y_dir_ = 0;    // current direction bit for Y axis (or 0)

    std::uint8_t keyboard_bit_for(KeyCode key) const;
    std::uint8_t gamepad_bit_for(PadButton button) const;
    void on_genuine_input(ActiveDevice dev);
};

}  // namespace bluenes

#endif  // BLUENES_INPUT_CONFIG_HPP
