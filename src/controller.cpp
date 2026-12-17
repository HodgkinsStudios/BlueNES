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

std::uint8_t Controller::read() {
    if (reads_remaining_ <= 0) {
        // After eight reads the shift register is empty and the data line
        // reads as 1 on a standard NES controller.
        return 1;
    }
    const std::uint8_t bit = shift_ & 0x01;
    shift_ >>= 1;
    --reads_remaining_;
    return bit;
}

}  // namespace bluenes