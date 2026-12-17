#include "bluenes/input_config.hpp"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace bluenes {

InputConfig::InputConfig() {
    // Defaults: keyboard arrows/ZX/Enter/Space, gamepad buttons 0..7 as a
    // conventional SDL mapping; Save/Load unbound until the user sets them.
    for (int i = 0; i < kNesButtonCount; ++i) {
        kb[i] = kInputNone;
        pad[i] = kInputNone;
    }
    // Defaults are numeric GDK keyvals (lowercase), matching the GTK
    // frontend's normalize_gdk_keyval so Z/X work with normal presses.
    kb[0] = 0x7a;   // A      -> 'z'
    kb[1] = 0x78;   // B      -> 'x'
    kb[2] = 0x20;   // Select -> space
    kb[3] = 0xff0d; // Start  -> Return
    kb[4] = 0xff52; // Up     -> Up arrow
    kb[5] = 0xff54; // Down   -> Down arrow
    kb[6] = 0xff51; // Left   -> Left arrow
    kb[7] = 0xff53; // Right  -> Right arrow
    // SDL2 SDL_CONTROLLER_BUTTON_* values, verbatim:
    //   A=0, B=1, BACK=4, START=6, DPAD_UP=11, DPAD_DOWN=12,
    //   DPAD_LEFT=13, DPAD_RIGHT=14.
    pad[0] = 0;    // NES A      <- SDL_CONTROLLER_BUTTON_A
    pad[1] = 1;    // NES B      <- SDL_CONTROLLER_BUTTON_B
    pad[2] = 4;    // NES Select <- SDL_CONTROLLER_BUTTON_BACK
    pad[3] = 6;    // NES Start  <- SDL_CONTROLLER_BUTTON_START
    pad[4] = 11;   // NES Up     <- SDL_CONTROLLER_BUTTON_DPAD_UP
    pad[5] = 12;   // NES Down   <- SDL_CONTROLLER_BUTTON_DPAD_DOWN
    pad[6] = 13;   // NES Left   <- SDL_CONTROLLER_BUTTON_DPAD_LEFT
    pad[7] = 14;   // NES Right  <- SDL_CONTROLLER_BUTTON_DPAD_RIGHT
}

namespace {

bool mkdir_p(const std::string& path, std::string* error) {
    if (path.empty()) return false;
    std::string current;
    if (path[0] == '/') current = "/";
    std::size_t i = (path[0] == '/') ? 1 : 0;
    while (i <= path.size()) {
        const std::size_t next = path.find('/', i);
        const std::string part = (next == std::string::npos)
            ? path.substr(i)
            : path.substr(i, next - i);
        if (!part.empty()) {
            if (current.empty()) current = part;
            else if (current == "/") current += part;
            else current += "/" + part;
            struct stat st;
            if (stat(current.c_str(), &st) != 0) {
                if (mkdir(current.c_str(), 0755) != 0 && errno != EEXIST) {
                    if (error) *error = "mkdir '" + current + "': " + std::strerror(errno);
                    return false;
                }
            }
        }
        if (next == std::string::npos) break;
        i = next + 1;
    }
    return true;
}

// Parse a single key=value line into the right field of cfg.
// Returns false on unknown key or bad value, so a malformed file fails
// cleanly rather than partially applying.
bool parse_line(InputConfig& cfg, const std::string& key, const std::string& val) {
    auto to_int = [](const std::string& s, int& out) -> bool {
        if (s.empty()) return false;
        // Reject leading/trailing whitespace and signs other than leading +/-.
        char* end = nullptr;
        errno = 0;
        const long v = std::strtol(s.c_str(), &end, 10);
        if (errno == ERANGE) return false;
        if (end == s.c_str() || *end != '\0') return false;
        if (v < -2147483647L - 1L || v > 2147483647L) return false;
        out = static_cast<int>(v);
        return true;
    };

    // Keyboard bindings: "kb_<idx>" with idx 0..7.
    if (key.rfind("kb_", 0) == 0) {
        if (key.size() != 4) return false;  // "kb_N" is exactly 4 chars
        const char c = key[3];
        if (c < '0' || c > '7') return false;
        int v = 0;
        if (!to_int(val, v)) return false;
        cfg.kb[c - '0'] = v;
        return true;
    }

    // Gamepad bindings: "pad_<idx>" with idx 0..7.
    if (key.rfind("pad_", 0) == 0) {
        if (key.size() != 5) return false;  // "pad_N" is exactly 5 chars
        const char c = key[4];
        if (c < '0' || c > '7') return false;
        int v = 0;
        if (!to_int(val, v)) return false;
        cfg.pad[c - '0'] = v;
        return true;
    }

    int v = 0;
    if (key == "save_kb")  { if (!to_int(val, v)) return false; cfg.save_kb = v;  return true; }
    if (key == "load_kb")  { if (!to_int(val, v)) return false; cfg.load_kb = v;  return true; }
    if (key == "save_pad") { if (!to_int(val, v)) return false; cfg.save_pad = v; return true; }
    if (key == "load_pad") { if (!to_int(val, v)) return false; cfg.load_pad = v; return true; }
    if (key == "deadzone") {
        if (!to_int(val, v)) return false;
        if (v < 0) return false;
        if (v > 32767) return false;
        cfg.stick_deadzone = v;
        return true;
    }
    if (key == "prefer") {
        if (val == "keyboard") { cfg.prefer = ActiveDevice::kKeyboard; return true; }
        if (val == "gamepad")  { cfg.prefer = ActiveDevice::kGamepad;  return true; }
        return false;
    }

    // Unknown key: forward-compatible ignore. Known prefixes with bad shape
    // were already rejected above ("kb_" with wrong length or bad index is
    // an error, not an unknown key).
    return true;
}

}  // namespace

bool InputConfig::load(const std::string& root, std::string* error, bool* created) {
    if (created) *created = false;
    const std::string path = root + "/input.cfg";
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) {
        if (errno == ENOENT) {
            // Missing file: defaults already in *this; report created=false.
            return true;
        }
        if (error) *error = "open '" + path + "': " + std::strerror(errno);
        return false;
    }
    InputConfig candidate = *this;  // parse into a copy, apply only on success
    char line[512];
    int lineno = 0;
    bool ok = true;
    std::string parse_err;
    while (std::fgets(line, sizeof(line), f)) {
        ++lineno;
        std::string s(line);
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
        if (s.empty()) continue;
        if (s[0] == '#') continue;
        const std::size_t eq = s.find('=');
        if (eq == std::string::npos) {
            ok = false;
            parse_err = "line " + std::to_string(lineno) + ": missing '='";
            break;
        }
        const std::string k = s.substr(0, eq);
        const std::string v = s.substr(eq + 1);
        if (!parse_line(candidate, k, v)) {
            ok = false;
            parse_err = "line " + std::to_string(lineno) + ": bad key/value '" + k + "'";
            break;
        }
    }
    std::fclose(f);
    if (!ok) {
        if (error) *error = parse_err;
        return false;
    }
    *this = candidate;
    return true;
}

bool InputConfig::save(const std::string& root, std::string* error) const {
    if (!mkdir_p(root, error)) return false;
    const std::string path = root + "/input.cfg";
    const std::string tmp = path + ".tmp." + std::to_string(::getpid());
    std::FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f) {
        if (error) *error = "open '" + tmp + "': " + std::strerror(errno);
        return false;
    }
    for (int i = 0; i < kNesButtonCount; ++i) {
        std::fprintf(f, "kb_%d=%d\n", i, kb[i]);
    }
    for (int i = 0; i < kNesButtonCount; ++i) {
        std::fprintf(f, "pad_%d=%d\n", i, pad[i]);
    }
    std::fprintf(f, "save_kb=%d\n", save_kb);
    std::fprintf(f, "load_kb=%d\n", load_kb);
    std::fprintf(f, "save_pad=%d\n", save_pad);
    std::fprintf(f, "load_pad=%d\n", load_pad);
    std::fprintf(f, "deadzone=%d\n", stick_deadzone);
    const char* pref =
        prefer == ActiveDevice::kGamepad ? "gamepad" : "keyboard";
    std::fprintf(f, "prefer=%s\n", pref);
    const bool err = std::ferror(f) != 0;
    if (std::fclose(f) != 0 || err) {
        if (error) *error = "write '" + tmp + "' failed";
        std::remove(tmp.c_str());
        return false;
    }
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        if (error) *error = "rename '" + tmp + "' -> '" + path + "': " + std::strerror(errno);
        return false;
    }
    return true;
}

InputArbiter::InputArbiter(const InputConfig& cfg) : cfg_(cfg) {
    active_ = cfg_.prefer;
}

void InputArbiter::set_config(const InputConfig& cfg) { cfg_ = cfg; }

std::uint8_t InputArbiter::keyboard_bit_for(KeyCode key) const {
    if (key == kInputNone) return 0;
    for (int i = 0; i < kNesButtonCount; ++i) {
        if (cfg_.kb[i] == key) return static_cast<std::uint8_t>(1u << i);
    }
    return 0;
}

std::uint8_t InputArbiter::gamepad_bit_for(PadButton button) const {
    if (button == kInputNone) return 0;
    for (int i = 0; i < kNesButtonCount; ++i) {
        if (cfg_.pad[i] == button) return static_cast<std::uint8_t>(1u << i);
    }
    return 0;
}

void InputArbiter::on_genuine_input(ActiveDevice dev) {
    active_ = dev;
}

void InputArbiter::keyboard_down(KeyCode key) {
    if (key == kInputNone) return;
    const std::uint8_t bit = keyboard_bit_for(key);
    if (bit != 0) {
        if ((kb_held_ & bit) == 0) {
            kb_held_ |= bit;
            on_genuine_input(ActiveDevice::kKeyboard);
        }
    }
    if (cfg_.save_kb != kInputNone && key == cfg_.save_kb) {
        if (!save_kb_held_) save_press_pending_ = true;  // 0->1 only
        save_kb_held_ = true;
    }
    if (cfg_.load_kb != kInputNone && key == cfg_.load_kb) {
        if (!load_kb_held_) load_press_pending_ = true;
        load_kb_held_ = true;
    }
}

void InputArbiter::keyboard_up(KeyCode key) {
    if (key == kInputNone) return;
    const std::uint8_t bit = keyboard_bit_for(key);
    if (bit != 0) kb_held_ = static_cast<std::uint8_t>(kb_held_ & ~bit);
    if (cfg_.save_kb != kInputNone && key == cfg_.save_kb) save_kb_held_ = false;
    if (cfg_.load_kb != kInputNone && key == cfg_.load_kb) load_kb_held_ = false;
}

void InputArbiter::gamepad_button_down(PadButton button) {
    if (button == kInputNone) return;
    const std::uint8_t bit = gamepad_bit_for(button);
    if (bit != 0) {
        if ((pad_btn_held_ & bit) == 0) {
            pad_btn_held_ |= bit;
            on_genuine_input(ActiveDevice::kGamepad);
        }
    }
    if (cfg_.save_pad != kInputNone && button == cfg_.save_pad) {
        if (!save_pad_held_) save_press_pending_ = true;
        save_pad_held_ = true;
    }
    if (cfg_.load_pad != kInputNone && button == cfg_.load_pad) {
        if (!load_pad_held_) load_press_pending_ = true;
        load_pad_held_ = true;
    }
}

void InputArbiter::gamepad_button_up(PadButton button) {
    if (button == kInputNone) return;
    const std::uint8_t bit = gamepad_bit_for(button);
    if (bit != 0) pad_btn_held_ = static_cast<std::uint8_t>(pad_btn_held_ & ~bit);
    if (cfg_.save_pad != kInputNone && button == cfg_.save_pad) save_pad_held_ = false;
    if (cfg_.load_pad != kInputNone && button == cfg_.load_pad) load_pad_held_ = false;
}

void InputArbiter::gamepad_axis(int axis_index, int value) {
    // Axis 0 = X, axis 1 = Y for the left stick. Other axes ignored.
    // The stick owns its own direction bit per axis; the d-pad owns its
    // bits in pad_btn_held_. The two are independent: stick returning to
    // neutral clears only the stick's own direction bit, never a held
    // d-pad bit.
    if (axis_index != 0 && axis_index != 1) return;
    const int dz = cfg_.stick_deadzone;
    const bool is_x = (axis_index == 0);
    int& ax = is_x ? axis_x_ : axis_y_;
    bool& active = is_x ? axis_x_active_ : axis_y_active_;
    std::uint8_t& dirbit = is_x ? stick_x_dir_ : stick_y_dir_;
    const std::uint8_t pos_mask = is_x ? kNesMaskRight : kNesMaskDown;
    const std::uint8_t neg_mask = is_x ? kNesMaskLeft : kNesMaskUp;

    ax = value;
    const int absv = (value < 0) ? -value : value;
    const bool now_active = absv > dz;

    if (now_active && !active) {
        // Crossing out of the dead zone from neutral: genuine input.
        active = true;
        const std::uint8_t dir = (value < 0) ? neg_mask : pos_mask;
        dirbit = dir;
        stick_held_ = static_cast<std::uint8_t>(stick_held_ & ~(pos_mask | neg_mask));
        stick_held_ |= dir;
        on_genuine_input(ActiveDevice::kGamepad);
    } else if (!now_active && active) {
        // Returning to neutral: release only the stick's own direction bit.
        active = false;
        dirbit = 0;
        stick_held_ = static_cast<std::uint8_t>(stick_held_ & ~(pos_mask | neg_mask));
    } else if (now_active && active) {
        // Still pushed. A direct reversal to the opposite direction is
        // genuine input (the user changed intent); repeating the same
        // direction is not.
        const std::uint8_t dir = (value < 0) ? neg_mask : pos_mask;
        if (dir != dirbit) {
            dirbit = dir;
            stick_held_ = static_cast<std::uint8_t>(stick_held_ & ~(pos_mask | neg_mask));
            stick_held_ |= dir;
            on_genuine_input(ActiveDevice::kGamepad);
        }
    }
    // Staying inside the dead zone: no change, no genuine input, no switch.
}

void InputArbiter::gamepad_connected() {
    // Nothing to do on connect; the arbiter will switch on first genuine
    // input. Active device is unchanged.
}

void InputArbiter::gamepad_disconnected() {
    // Drop both the gamepad button/d-pad bits and the stick direction bits
    // so nothing stays stuck and the two sources stay independent.
    pad_btn_held_ = 0;
    stick_held_ = 0;
    save_pad_held_ = false;
    load_pad_held_ = false;
    axis_x_ = 0;
    axis_y_ = 0;
    axis_x_active_ = false;
    axis_y_active_ = false;
    stick_x_dir_ = 0;
    stick_y_dir_ = 0;
    if (active_ == ActiveDevice::kGamepad) {
        active_ = ActiveDevice::kNone;
    }
}

void InputArbiter::release_all() {
    kb_held_ = 0;
    pad_btn_held_ = 0;
    stick_held_ = 0;
    save_kb_held_ = false;
    load_kb_held_ = false;
    save_pad_held_ = false;
    load_pad_held_ = false;
    save_press_pending_ = false;
    load_press_pending_ = false;
    axis_x_ = 0;
    axis_y_ = 0;
    axis_x_active_ = false;
    axis_y_active_ = false;
    stick_x_dir_ = 0;
    stick_y_dir_ = 0;
}

ActiveDevice InputArbiter::active_device() const { return active_; }

std::uint8_t InputArbiter::current_pad_mask() const {
    if (active_ == ActiveDevice::kKeyboard) return kb_held_;
    if (active_ == ActiveDevice::kGamepad) {
        // Combine gamepad button/d-pad bits and stick direction bits.
        // Both sources are independent and their union is what the CPU
        // sees. A held d-pad bit is never cleared by stick neutral.
        return static_cast<std::uint8_t>(pad_btn_held_ | stick_held_);
    }
    return 0;
}

bool InputArbiter::save_action_down() const { return save_kb_held_ || save_pad_held_; }
bool InputArbiter::load_action_down() const { return load_kb_held_ || load_pad_held_; }

bool InputArbiter::consume_save_action_press() {
    if (!save_press_pending_) return false;
    save_press_pending_ = false;
    return true;
}

bool InputArbiter::consume_load_action_press() {
    if (!load_press_pending_) return false;
    load_press_pending_ = false;
    return true;
}

void InputArbiter::discard_action_presses() {
    save_press_pending_ = false;
    load_press_pending_ = false;
}

}  // namespace bluenes
