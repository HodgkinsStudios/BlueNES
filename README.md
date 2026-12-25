# BLUENES

**Project status: Technical demo / showcase.** This repository is retained as a technical showcase. For the actively maintained NES and Famicom emulator from HodgkinsStudios, see [CipherNES](https://github.com/HodgkinsStudios/CipherNES).

Clean-room C++17 NES emulator for Ubuntu. The project provides a headless
`bluenes` command-line executable and an optional desktop `bluenes-gui`
front end; both are built from the same `bluenes_core` library. Software sprite rendering, a frame-counter interrupt source for the NTSC APU, and pulse-channel PCM output through an SDL2 audio sink on the desktop build are implemented; the full APU mixer and the triangle, noise and DMC voices are not. Accuracy of the emulation is a work in
progress: no claim of cycle-perfect timing or full game compatibility is
made, and details that have not been verified in tests are not advertised
here.

## Build

Requires CMake >= 3.16 and a C++17 compiler. On Ubuntu:

    sudo apt-get install build-essential cmake pkg-config libgtk-3-dev libsdl2-dev

Headless mode does not require `pkg-config`, `libgtk-3-dev`, or `libsdl2-dev`;
GUI mode requires all of them.

Direct CMake, headless (`BLUENES_ENABLE_GUI` is OFF by default):

    cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBLUENES_ENABLE_GUI=OFF
    cmake --build build

Direct CMake, desktop GUI:

    cmake -S . -B build-gui -DCMAKE_BUILD_TYPE=Release -DBLUENES_ENABLE_GUI=ON
    cmake --build build-gui

Helper script (`build.sh` at the repository root), default desktop release:

    ./build.sh
    ./build.sh --headless
    ./build.sh --debug
    ./build.sh --test
    ./build.sh --jobs 8 --build-dir build-local
    ./build.sh --help

`build.sh` uses the directory of the script as the source tree regardless of
the caller's working directory, quotes paths so spaces are handled, and uses
distinct source-relative default build directories (`<script-dir>/build-gui`
for the desktop configuration, `<script-dir>/build-headless` for the headless
one). It checks for `cmake` and, for GUI mode only, `pkg-config`, `gtk+-3.0`,
and `sdl2`; it checks for `ctest` only when `--test` is passed. `--jobs`
requires a positive integer. `--build-dir PATH` must be non-empty. Positional
arguments (including after `--`) are rejected. Single-config generators
(`Unix Makefiles`, `Ninja`) are supported; multi-config generators are
rejected. No `sudo`, downloads, or file deletions are performed by the script.
On success it prints the absolute paths of the executables it built and fails
with a nonzero exit if an expected executable is missing.

## Test

Test suites are registered with CTest and are run from the build directory:

    cd build && ctest --output-on-failure
    cd build-gui && ctest --output-on-failure

Or via the helper script:

    ./build.sh --test
    ./build.sh --headless --test

If you use a custom build directory, invoke `ctest` from inside that
directory (or use `ctest --test-dir <dir>` on newer CMake; the plain `cd`
form above is the compatible one for CMake 3.16).

## Run

Desktop GUI (default script target, `BLUENES_ENABLE_GUI=ON`):

    ./build-gui/bluenes-gui

Headless CLI (`BLUENES_ENABLE_GUI=OFF`):

    ./build-headless/bluenes --help
    ./build-headless/bluenes --rom /path/game.nes --frames 60 --dump-ppm out.ppm

If you built directly with CMake, the executables live in the build directory
you configured (for example `build/bluenes` and `build-gui/bluenes-gui`).

The ROM loader accepts **iNES 1.0** and **NES 2.0** images for mapper 0
(NROM) and mapper 1 (MMC1). NES 2.0 support covers standard NES/Famicom,
NTSC-compatible, submapper 0 cartridges with supported ROM/RAM layouts.
Other mappers, nonzero submappers, and unsupported console, timing, or
memory configurations are rejected at load.

The desktop GUI provides a native File > Open NES ROM dialog, keyboard and
gamepad remapping (including gamepad hotplug), battery-backed cartridge save
files, and save-state slots 1–4. Desktop audio mixes pulse (including sweep), triangle, and noise channels
into 48 kHz mono PCM. DMC sample playback and the full nonlinear mixer are
not implemented. The
headless CLI accepts `--pad-frame`, `--dump-ppm`, `--dump-ram`, `--trace`,
`--read-trace`, and related diagnostic flags; see `--help` for the current
list.

Game compatibility is incomplete. On the CP035 development build the
AccuracyCoin ROM passes 91 of 147 tests; that number is specific to that
build and ROM and is not a general compatibility or accuracy claim.

![AccuracyCoin CP035 results screen: 91 of 147 passed](assets/accuracycoin.png)
