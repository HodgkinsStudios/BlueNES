#!/usr/bin/env bash
# BLUENES build script.
# Default: desktop release build (GTK3 + SDL2) in ./build-gui.
# --headless: headless release build (no GTK3/SDL2) in ./build-headless.
#
# Ubuntu build dependencies:
#   sudo apt-get install build-essential cmake pkg-config \
#        libgtk-3-dev libsdl2-dev
# Headless never requires pkg-config; GUI requires pkg-config + GTK3 + SDL2.
# Generator: cmake default (or CMAKE_GENERATOR), single-config only
#   (Unix Makefiles, Ninja). Multi-config generators are rejected.

set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" >/dev/null 2>&1 && pwd -P)"
SRC_DIR="${SCRIPT_DIR}"

MODE="gui"          # gui | headless
BUILD_TYPE="Release"
RUN_TESTS=0
JOBS=""
BUILD_DIR=""

usage() {
    cat <<EOF
Usage: $(basename -- "$0") [options]

Default: desktop (GUI) Release build.

Options:
  --headless        Build headless only (no GTK3/SDL2); off-GUI build.
  --debug           Build with CMAKE_BUILD_TYPE=Debug (default Release).
  --test            Run CTest after a successful build (ctest from build dir).
  --jobs N          Pass -jN to the build tool (N must be a positive integer).
  --build-dir PATH  Use PATH as the build directory (overrides default).
  --help            Show this message and exit.
  --                Stop option parsing; remaining arguments are rejected.

Environment:
  CMAKE_GENERATOR   If set, passed to cmake -G; otherwise cmake default.
  CC, CXX           Passed through to cmake via the environment.
  CFLAGS, CXXFLAGS  Passed through to cmake via the environment.

Ubuntu packages needed:
  build-essential cmake pkg-config libgtk-3-dev libsdl2-dev
  (headless mode does not require pkg-config, libgtk-3-dev, or libsdl2-dev).

Default build directories (source-relative):
  <script-dir>/build-gui       (desktop, BLUENES_ENABLE_GUI=ON)
  <script-dir>/build-headless  (headless, BLUENES_ENABLE_GUI=OFF)
EOF
}

die() { printf 'build.sh: error: %s\n' "$*" >&2; exit 2; }
warn() { printf 'build.sh: warning: %s\n' "$*" >&2; }

# ---- argument parsing ------------------------------------------------------
while [ $# -gt 0 ]; do
    case "$1" in
        --headless)  MODE="headless"; shift ;;
        --debug)     BUILD_TYPE="Debug"; shift ;;
        --test)      RUN_TESTS=1; shift ;;
        --jobs)
            [ $# -ge 2 ] || die "--jobs requires a positive integer value"
            JOBS="$2"
            case "$JOBS" in
                ''|*[!0-9]*) die "--jobs value '$JOBS' is not a positive integer" ;;
            esac
            # Strip leading zeros so "08" does not trip bash octal.
            JOBS="$((10#$JOBS))"
            [ "$JOBS" -gt 0 ] || die "--jobs value must be positive, got '$JOBS'"
            shift 2 ;;
        --build-dir)
            [ $# -ge 2 ] || die "--build-dir requires a non-empty value"
            BUILD_DIR="$2"
            [ -n "$BUILD_DIR" ] || die "--build-dir value is empty"
            shift 2 ;;
        --help|-h)   usage; exit 0 ;;
        --)
            shift
            if [ $# -gt 0 ]; then
                die "unexpected positional argument after --: '$1'"
            fi
            break ;;
        -*)          die "unknown option '$1' (use --help)" ;;
        *)           die "unexpected positional argument '$1' (use --help)" ;;
    esac
done

# ---- defaults for build dir and generator ----------------------------------
if [ -z "$BUILD_DIR" ]; then
    if [ "$MODE" = "gui" ]; then
        BUILD_DIR="${SRC_DIR}/build-gui"
    else
        BUILD_DIR="${SRC_DIR}/build-headless"
    fi
fi

CMAKE_GEN_ARGS=()
if [ -n "${CMAKE_GENERATOR:-}" ]; then
    case "$CMAKE_GENERATOR" in
        "Ninja Multi-Config"|"Visual Studio"*|"Xcode"*|"Green Hills"*|"Watcom"*)
            die "multi-config generator '$CMAKE_GENERATOR' is not supported; use Unix Makefiles or Ninja" ;;
    esac
    CMAKE_GEN_ARGS=(-G "$CMAKE_GENERATOR")
fi

GUI_ON="OFF"
if [ "$MODE" = "gui" ]; then GUI_ON="ON"; fi

# ---- tool and dependency checks --------------------------------------------
command -v cmake >/dev/null 2>&1 || die "cmake not found; install: sudo apt-get install cmake"

if [ "$MODE" = "gui" ]; then
    command -v pkg-config >/dev/null 2>&1 || die "pkg-config not found (GUI mode); install: sudo apt-get install pkg-config"
    pkg-config --exists gtk+-3.0 || die "GTK3 dev files not found; install: sudo apt-get install libgtk-3-dev"
    pkg-config --exists sdl2     || die "SDL2 dev files not found; install: sudo apt-get install libsdl2-dev"
fi

if [ "$RUN_TESTS" -eq 1 ]; then
    command -v ctest >/dev/null 2>&1 || die "ctest not found (--test); install: sudo apt-get install cmake"
fi

# ---- configure, build, optional test ---------------------------------------
mkdir -p -- "$BUILD_DIR"

printf 'build.sh: configuring %s (%s) in %s\n' "$MODE" "$BUILD_TYPE" "$BUILD_DIR"
cmake -S "$SRC_DIR" -B "$BUILD_DIR" \
    "${CMAKE_GEN_ARGS[@]}" \
    -DCMAKE_BUILD_TYPE="$BUILD_TYPE" \
    -DBLUENES_ENABLE_GUI="$GUI_ON"

BUILD_ARGS=(--build "$BUILD_DIR")
if [ -n "$JOBS" ]; then
    BUILD_ARGS+=(--parallel "$JOBS")
fi

printf 'build.sh: building\n'
cmake "${BUILD_ARGS[@]}"

if [ "$RUN_TESTS" -eq 1 ]; then
    printf 'build.sh: running ctest in %s\n' "$BUILD_DIR"
    ( cd -- "$BUILD_DIR" && ctest --output-on-failure )
fi

# ---- report executable paths; fail if an expected executable is missing ----
EXE_HEADLESS="${BUILD_DIR}/bluenes"
EXE_GUI="${BUILD_DIR}/bluenes-gui"

report_exe() {
    local path="$1"
    local label="$2"
    if [ ! -x "$path" ]; then
        die "expected executable missing after successful build: $label ($path)"
    fi
    printf 'build.sh: built: %s\n' "$path"
}

if [ "$MODE" = "gui" ]; then
    report_exe "$EXE_GUI" "bluenes-gui"
    report_exe "$EXE_HEADLESS" "bluenes"
else
    report_exe "$EXE_HEADLESS" "bluenes"
fi