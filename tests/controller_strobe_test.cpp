#include "bluenes/bus.hpp"
#include "bluenes/cartridge.hpp"
#include "bluenes/controller.hpp"
#include "bluenes/ppu.hpp"
#include "bluenes/save_state_io.hpp"

#include <cstdint>
#include <iostream>
#include <string>

namespace {

int failures = 0;
void check(bool cond, const std::string& msg) {
    if (!cond) { std::cerr << "FAIL: " << msg << "\n"; ++failures; }
}

void test_high_reads_return_live_a() {
    bluenes::Controller c;
    c.reset();
    c.set_strobe(true);
    c.clear_buttons();
    check(c.read() == 0, "strobe high, A clear: read = 0");
    // Change A while strobe is high; the next read reflects the new live A.
    c.set_button(bluenes::Controller::kA, true);
    check(c.read() == 1, "strobe high, A set while high: read = 1");
    // Reading repeatedly while high does not consume bits.
    check(c.read() == 1, "high read again still 1 (no consumption)");
    c.set_button(bluenes::Controller::kA, false);
    check(c.read() == 0, "strobe high, A cleared: read = 0");
}

void test_falling_edge_captures() {
    bluenes::Controller c;
    c.reset();
    // Set A and Start, hold strobe high (live reads see A only), then fall.
    c.set_button(bluenes::Controller::kA, true);
    c.set_button(bluenes::Controller::kStart, true);
    c.set_strobe(true);
    check(c.read() == 1, "high: A=1");
    // Change buttons BEFORE the falling edge: the capture uses current state
    // at the moment of the fall.
    c.set_button(bluenes::Controller::kB, true);
    c.set_strobe(false);  // falling edge captures A|B|Start
    // Now reads shift out the captured bits in order: A B Select Start Up
    // Down Left Right.
    const std::uint8_t expected[8] = {1, 1, 0, 1, 0, 0, 0, 0};
    for (int i = 0; i < 8; ++i) {
        check(c.read() == expected[i],
              "post-fall bit " + std::to_string(i));
    }
    check(c.read() == 1, "after 8 reads returns 1");
    check(c.read() == 1, "still 1");
}

void test_rising_edge_does_not_consume() {
    bluenes::Controller c;
    c.reset();
    c.set_button(bluenes::Controller::kA, true);
    c.set_strobe(false);
    c.set_strobe(true);  // rising
    check(c.read() == 1, "high read A=1");
    c.set_strobe(false);  // falling captures
    // Normal eight bits available now.
    const std::uint8_t expected[8] = {1, 0, 0, 0, 0, 0, 0, 0};
    for (int i = 0; i < 8; ++i) {
        check(c.read() == expected[i], "after rising+falling bit " + std::to_string(i));
    }
}

void test_bus_write_transitions() {
    bluenes::Cartridge cart;
    bluenes::Controller pad;
    bluenes::Ppu ppu(cart);
    bluenes::Bus bus(cart, pad, ppu, nullptr);
    bus.reset();
    pad.set_button(bluenes::Controller::kA, true);
    pad.set_button(bluenes::Controller::kStart, true);
    // Write 1 (rising): high state; live reads see A only.
    bus.write(0x4016, 0x01);
    check(bus.read(0x4016) == 1, "bus strobe high: A=1");
    // Write 0 (falling): captures A|Start.
    bus.write(0x4016, 0x00);
    const std::uint8_t expected[8] = {1, 0, 0, 1, 0, 0, 0, 0};
    for (int i = 0; i < 8; ++i) {
        check(bus.read(0x4016) == expected[i],
              "bus post-fall bit " + std::to_string(i));
    }
    check(bus.read(0x4016) == 1, "bus after 8 reads: 1");
}

void test_serialize_while_high() {
    bluenes::Controller c;
    c.reset();
    c.set_button(bluenes::Controller::kA, true);
    c.set_strobe(true);
    bluenes::ByteWriter w;
    check(c.serialize(w), "serialize high strobe");
    bluenes::ByteReader r(w.data().data(), w.data().size());
    bluenes::Controller c2;
    c2.reset();
    std::string err;
    check(c2.deserialize(r, &err), "deserialize high strobe");
    check(c2.strobe(), "strobe_ preserved high");
    // While high, reads reflect live A without consumption.
    check(c2.read() == 1, "post-load high read A=1");
    // Change A and read live.
    c2.set_button(bluenes::Controller::kA, false);
    check(c2.read() == 0, "post-load high read reflects live A change");
    // Falling edge captures the buttons at the moment of the fall.
    c2.set_button(bluenes::Controller::kA, true);
    c2.set_button(bluenes::Controller::kSelect, true);
    c2.set_strobe(false);
    const std::uint8_t expected[8] = {1, 0, 1, 0, 0, 0, 0, 0};
    for (int i = 0; i < 8; ++i) {
        check(c2.read() == expected[i],
              "post-load falling capture bit " + std::to_string(i));
    }
}

}  // namespace

int main() {
    test_high_reads_return_live_a();
    test_falling_edge_captures();
    test_rising_edge_does_not_consume();
    test_bus_write_transitions();
    test_serialize_while_high();
    if (failures != 0) {
        std::cerr << "controller_strobe_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "controller_strobe_test: PASS\n";
    return 0;
}