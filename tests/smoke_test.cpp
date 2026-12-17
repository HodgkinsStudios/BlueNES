#include "bluenes/core.hpp"

#include <cstdint>
#include <iostream>

int main() {
    bluenes::Core core;
    core.reset();

    if (core.ppu_frames() != 0) {
        std::cerr << "smoke: expected 0 frames after reset\n";
        return 1;
    }

    core.run_frame();
    if (core.ppu_frames() != 1) {
        std::cerr << "smoke: expected 1 frame after run_frame\n";
        return 1;
    }

    core.run_frame();
    if (core.ppu_frames() != 2) {
        std::cerr << "smoke: expected 2 frames after second run_frame\n";
        return 1;
    }

    core.reset();
    if (core.ppu_frames() != 0) {
        std::cerr << "smoke: expected 0 frames after second reset\n";
        return 1;
    }

    if (core.rom_path().empty() == false) {
        std::cerr << "smoke: expected empty rom path after reset\n";
        return 1;
    }

    std::cout << "smoke: PASS\n";
    return 0;
}