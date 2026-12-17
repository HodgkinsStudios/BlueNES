#include "bluenes/controller.hpp"

namespace bluenes {

Controller::Controller() = default;

void Controller::reset() {
    buttons_ = 0;
    shift_ = 0;
    strobe_ = false;
    reads_remaining_ = 0;
}

void Controller::set_button(Button b, bool pressed) {
    const std::uint8_t mask = static_cast<std::uint8_t>(1u << b);
    if (pressed) {
        buttons_ |= mask;
    } else {
        buttons_ &= static_cast<std::uint8_t>(~mask);
    }
}

void Controller::clear_buttons() { buttons_ = 0; }

void Controller::latch() {
    shift_ = buttons_;
    reads_remaining_ = 8;
}

void Controller::set_strobe(bool high) {
    const bool was_high = strobe_;
    strobe_ = high;
    if (!high && was_high) {
        // Falling edge: capture current buttons for the next eight reads.
        shift_ = buttons_;
        reads_remaining_ = 8;
    }
    // Rising edge does not modify the shift register; the high state is
    // handled in read() by returning the live button state.
}

bool Controller::strobe() const { return strobe_; }

std::uint8_t Controller::read() {
    if (strobe_) {
        // Strobe high: the standard controller's serial output continuously
        // reflects the A button (bit 0). The read does not consume a bit.
        return static_cast<std::uint8_t>(buttons_ & 0x01);
    }
    if (reads_remaining_ <= 0) {
        return 1;
    }
    const std::uint8_t bit = static_cast<std::uint8_t>(shift_ & 0x01);
    shift_ >>= 1;
    --reads_remaining_;
    return bit;
}

}  // namespace bluenes