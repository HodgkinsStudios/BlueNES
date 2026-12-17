#ifndef BLUENES_CONTROLLER_HPP
#define BLUENES_CONTROLLER_HPP

#include <cstdint>
#include <string>

namespace bluenes {

class ByteWriter;
class ByteReader;


// Standard NES controller shift register. The caller drives input buttons
// via set_button(), then latches with latch(), then shifts out bits with
// read(). Only the shift-register wiring is implemented in PASS 2A; no
// input source (keyboard, gamepad, GTK) is attached yet.
class Controller {
public:
    // Button bit positions, matching the NES standard controller order as
    // shifted out ($4016 reads): A, B, Select, Start, Up, Down, Left, Right.
    enum Button : std::uint8_t {
        kA      = 0,
        kB      = 1,
        kSelect = 2,
        kStart  = 3,
        kUp     = 4,
        kDown   = 5,
        kLeft   = 6,
        kRight  = 7
    };

    Controller();

    void reset();

    // Set the state of one button. Multiple buttons may be held at once.
    void set_button(Button b, bool pressed);
    void clear_buttons();

    // Latch the current button state into the shift register.
    void latch();
    // Hardware strobe ($4016 write bit 0). While high the shift register
    // continuously reflects the live button state and reads do not consume
    // bits; a high->low transition captures the current buttons into the
    // shift register for the next eight reads. The direct latch() interface
    // remains as a one-shot capture regardless of strobe state.
    void set_strobe(bool high);
    bool strobe() const;

    // Read the next bit from the shift register. After eight reads the
    // register returns 1s (standard NES controller behavior).
    std::uint8_t read();

public:
    bool serialize(class ByteWriter& w) const;
    bool deserialize(class ByteReader& r, std::string* error);

private:
    std::uint8_t buttons_ = 0;
    std::uint8_t shift_ = 0;
    bool strobe_ = false;
    int reads_remaining_ = 0;
};

}  // namespace bluenes

#endif  // BLUENES_CONTROLLER_HPP