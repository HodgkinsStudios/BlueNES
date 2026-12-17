cmake_minimum_required(VERSION 3.16)
project(bluenes LANGUAGES CXX)

# --- Optional GTK3 desktop GUI --------------------------------------------
# Ubuntu build dependencies for the GUI:
#   sudo apt-get install build-essential cmake pkg-config libgtk-3-dev
# The GUI is off by default so a headless build does not require GTK3.
option(BLUENES_ENABLE_GUI "Build the optional GTK3 desktop executable" OFF)

if(BLUENES_ENABLE_GUI)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(GTK3 REQUIRED IMPORTED_TARGET gtk+-3.0)
  pkg_check_modules(SDL2 REQUIRED IMPORTED_TARGET sdl2)
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

add_library(bluenes_core STATIC
  src/core.cpp
  src/apu_channels.cpp
  src/cartridge.cpp
  src/bus.cpp
  src/controller.cpp
  src/rom_image.cpp
  src/cpu.cpp
  src/ppu.cpp
  src/oam.cpp
  src/dma.cpp
  src/framebuffer.cpp
  src/trace.cpp
  src/read_trace.cpp
  src/mapper.cpp
  src/battery_store.cpp
  src/save_state_io.cpp
  src/save_state_file.cpp
  src/save_state_subsystems.cpp
  src/save_state_video.cpp
  src/save_state_cartridge.cpp
  src/save_state_core.cpp
)
target_include_directories(bluenes_core PUBLIC include)
target_compile_options(bluenes_core PRIVATE -Wall -Wextra -Wpedantic)

add_executable(bluenes src/main.cpp)
target_link_libraries(bluenes PRIVATE bluenes_core)
target_compile_options(bluenes PRIVATE -Wall -Wextra -Wpedantic)

enable_testing()

add_executable(bluenes_smoke tests/smoke_test.cpp)
target_link_libraries(bluenes_smoke PRIVATE bluenes_core)
target_compile_options(bluenes_smoke PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME bluenes_smoke COMMAND bluenes_smoke)

add_executable(bluenes_ines tests/ines_test.cpp)
target_link_libraries(bluenes_ines PRIVATE bluenes_core)
target_compile_options(bluenes_ines PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME bluenes_ines COMMAND bluenes_ines)

add_executable(bluenes_cpu tests/cpu_test.cpp)
target_link_libraries(bluenes_cpu PRIVATE bluenes_core)
target_compile_options(bluenes_cpu PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME bluenes_cpu COMMAND bluenes_cpu)

add_executable(bluenes_ppu tests/ppu_test.cpp)
target_link_libraries(bluenes_ppu PRIVATE bluenes_core)
target_compile_options(bluenes_ppu PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME bluenes_ppu COMMAND bluenes_ppu)

add_executable(bluenes_oam tests/oam_test.cpp)
target_link_libraries(bluenes_oam PRIVATE bluenes_core)
target_compile_options(bluenes_oam PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME bluenes_oam COMMAND bluenes_oam)

add_executable(bluenes_video tests/video_test.cpp)
target_link_libraries(bluenes_video PRIVATE bluenes_core)
target_compile_options(bluenes_video PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME bluenes_video COMMAND bluenes_video)

add_executable(bluenes_sprite tests/sprite_test.cpp)
target_link_libraries(bluenes_sprite PRIVATE bluenes_core)
target_compile_options(bluenes_sprite PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME bluenes_sprite COMMAND bluenes_sprite)

add_executable(bluenes_mmc1 tests/mmc1_test.cpp)
target_link_libraries(bluenes_mmc1 PRIVATE bluenes_core)
target_compile_options(bluenes_mmc1 PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME bluenes_mmc1 COMMAND bluenes_mmc1)

add_executable(bluenes_mmc1_integration tests/mmc1_integration_test.cpp)
target_link_libraries(bluenes_mmc1_integration PRIVATE bluenes_core)
target_compile_options(bluenes_mmc1_integration PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME bluenes_mmc1_integration COMMAND bluenes_mmc1_integration)

add_executable(bluenes_battery tests/battery_test.cpp)
target_link_libraries(bluenes_battery PRIVATE bluenes_core)
target_compile_options(bluenes_battery PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME bluenes_battery COMMAND bluenes_battery)

add_executable(bluenes_battery_integration tests/battery_integration_test.cpp)
target_link_libraries(bluenes_battery_integration PRIVATE bluenes_core)
target_compile_options(bluenes_battery_integration PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME bluenes_battery_integration COMMAND bluenes_battery_integration)

# --- Optional GTK3 desktop GUI target -------------------------------------
if(BLUENES_ENABLE_GUI)
  add_executable(bluenes-gui
    src/gui_main.cpp
    src/gui_hooks.cpp
    src/gamepad_sdl.cpp
    src/audio_sink.cpp
    src/input_dialog.cpp
    src/input_config.cpp
  )
  target_link_libraries(bluenes-gui PRIVATE bluenes_core PkgConfig::GTK3 PkgConfig::SDL2)
  target_compile_options(bluenes-gui PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(bluenes_input tests/input_test.cpp src/input_config.cpp)
target_include_directories(bluenes_input PRIVATE include)
target_compile_options(bluenes_input PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME bluenes_input COMMAND bluenes_input)

if(BLUENES_ENABLE_GUI)
  # Keyboard dialog harness: built but not registered with CTest. It needs a
  # display; run manually under Xvfb, e.g. `xvfb-run -a ./build/bluenes-input-dialog-test`.
  add_executable(bluenes-input-dialog-test
    tests/input_dialog_test.cpp
    src/input_dialog.cpp
    src/input_config.cpp
    src/gamepad_sdl.cpp
  )
  target_link_libraries(bluenes-input-dialog-test PRIVATE bluenes_core PkgConfig::GTK3 PkgConfig::SDL2)
  target_compile_options(bluenes-input-dialog-test PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(BLUENES_ENABLE_GUI)
  add_executable(bluenes-gamepad-virtual-test
    tests/gamepad_virtual_test.cpp
    src/gamepad_sdl.cpp
    src/input_config.cpp
  )
  target_link_libraries(bluenes-gamepad-virtual-test PRIVATE bluenes_core PkgConfig::SDL2)
  target_compile_options(bluenes-gamepad-virtual-test PRIVATE -Wall -Wextra -Wpedantic)
  add_test(NAME bluenes-gamepad-virtual-test COMMAND bluenes-gamepad-virtual-test)
  set_tests_properties(bluenes-gamepad-virtual-test PROPERTIES
    ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_AUDIODRIVER=dummy")
endif()

if(BLUENES_ENABLE_GUI)
  # Gamepad dialog harness: built but not registered with CTest. It needs a
  # display; run manually under Xvfb, e.g.
  # `SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy xvfb-run -a ./build/bluenes-input-dialog-gamepad-test`.
  add_executable(bluenes-input-dialog-gamepad-test
    tests/input_dialog_gamepad_test.cpp
    src/input_dialog.cpp
    src/input_config.cpp
    src/gamepad_sdl.cpp
  )
  target_link_libraries(bluenes-input-dialog-gamepad-test PRIVATE bluenes_core PkgConfig::GTK3 PkgConfig::SDL2)
  target_compile_options(bluenes-input-dialog-gamepad-test PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(bluenes_save_state_file tests/save_state_file_test.cpp)
target_link_libraries(bluenes_save_state_file PRIVATE bluenes_core)
target_compile_options(bluenes_save_state_file PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME bluenes_save_state_file COMMAND bluenes_save_state_file)

add_executable(bluenes_save_state_subsystems tests/save_state_subsystems_test.cpp)
target_link_libraries(bluenes_save_state_subsystems PRIVATE bluenes_core)
target_compile_options(bluenes_save_state_subsystems PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME bluenes_save_state_subsystems COMMAND bluenes_save_state_subsystems)

add_executable(bluenes_save_state_video tests/save_state_video_test.cpp)
target_link_libraries(bluenes_save_state_video PRIVATE bluenes_core)
target_compile_options(bluenes_save_state_video PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME bluenes_save_state_video COMMAND bluenes_save_state_video)

add_executable(bluenes_save_state_cartridge tests/save_state_cartridge_test.cpp)
target_link_libraries(bluenes_save_state_cartridge PRIVATE bluenes_core)
target_compile_options(bluenes_save_state_cartridge PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME bluenes_save_state_cartridge COMMAND bluenes_save_state_cartridge)

add_executable(bluenes_save_state_core tests/save_state_core_test.cpp)
target_link_libraries(bluenes_save_state_core PRIVATE bluenes_core)
target_compile_options(bluenes_save_state_core PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME bluenes_save_state_core COMMAND bluenes_save_state_core)

add_executable(bluenes_input_action_latch
  tests/input_action_latch_test.cpp
  src/input_config.cpp
)
target_link_libraries(bluenes_input_action_latch PRIVATE bluenes_core)
target_compile_options(bluenes_input_action_latch PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME bluenes_input_action_latch COMMAND bluenes_input_action_latch)

if(BLUENES_ENABLE_GUI)
  add_executable(bluenes_system_menu_test
    tests/system_menu_test.cpp
    src/gui_hooks.cpp
    src/input_config.cpp
    src/input_dialog.cpp
    src/gamepad_sdl.cpp
    src/audio_sink.cpp
  )
  target_link_libraries(bluenes_system_menu_test PRIVATE bluenes_core PkgConfig::GTK3 PkgConfig::SDL2)
  target_compile_options(bluenes_system_menu_test PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(bluenes_timing_phase tests/timing_phase_test.cpp)
target_link_libraries(bluenes_timing_phase PRIVATE bluenes_core)
target_compile_options(bluenes_timing_phase PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME bluenes_timing_phase COMMAND bluenes_timing_phase)

add_executable(bluenes_palette_quirks tests/palette_quirks_test.cpp)
target_link_libraries(bluenes_palette_quirks PRIVATE bluenes_core)
target_compile_options(bluenes_palette_quirks PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME bluenes_palette_quirks COMMAND bluenes_palette_quirks)

add_executable(bluenes_oamaddr_clear tests/oamaddr_clear_test.cpp)
target_link_libraries(bluenes_oamaddr_clear PRIVATE bluenes_core)
target_compile_options(bluenes_oamaddr_clear PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME bluenes_oamaddr_clear COMMAND bluenes_oamaddr_clear)

add_executable(bluenes_oam_secondary_clear tests/oam_secondary_clear_test.cpp)
target_link_libraries(bluenes_oam_secondary_clear PRIVATE bluenes_core)
target_compile_options(bluenes_oam_secondary_clear PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME bluenes_oam_secondary_clear COMMAND bluenes_oam_secondary_clear)

add_executable(bluenes_oam_write_active tests/oam_write_active_test.cpp)
target_link_libraries(bluenes_oam_write_active PRIVATE bluenes_core)
target_compile_options(bluenes_oam_write_active PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME bluenes_oam_write_active COMMAND bluenes_oam_write_active)


add_executable(bluenes_oam_evaluation_bus tests/oam_evaluation_bus_test.cpp)
target_link_libraries(bluenes_oam_evaluation_bus PRIVATE bluenes_core)
target_compile_options(bluenes_oam_evaluation_bus PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME bluenes_oam_evaluation_bus COMMAND bluenes_oam_evaluation_bus)

add_executable(bluenes_cpu_indexed_dummy_bus tests/cpu_indexed_dummy_bus_test.cpp)
target_link_libraries(bluenes_cpu_indexed_dummy_bus PRIVATE bluenes_core)
target_compile_options(bluenes_cpu_indexed_dummy_bus PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME bluenes_cpu_indexed_dummy_bus COMMAND bluenes_cpu_indexed_dummy_bus)

add_executable(bluenes_apu_frame_irq tests/apu_frame_irq_test.cpp)
target_link_libraries(bluenes_apu_frame_irq PRIVATE bluenes_core)
target_compile_options(bluenes_apu_frame_irq PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME bluenes_apu_frame_irq COMMAND bluenes_apu_frame_irq)

add_executable(bluenes_arr_opcode tests/arr_opcode_test.cpp)
target_link_libraries(bluenes_arr_opcode PRIVATE bluenes_core)
target_compile_options(bluenes_arr_opcode PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME bluenes_arr_opcode COMMAND bluenes_arr_opcode)

add_executable(bluenes_cpu_branch_dummy_bus tests/cpu_branch_dummy_bus_test.cpp)
target_link_libraries(bluenes_cpu_branch_dummy_bus PRIVATE bluenes_core)
target_compile_options(bluenes_cpu_branch_dummy_bus PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME bluenes_cpu_branch_dummy_bus COMMAND bluenes_cpu_branch_dummy_bus)

add_executable(bluenes_cpu_jsr_order tests/cpu_jsr_order_test.cpp)
target_link_libraries(bluenes_cpu_jsr_order PRIVATE bluenes_core)
target_compile_options(bluenes_cpu_jsr_order PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME bluenes_cpu_jsr_order COMMAND bluenes_cpu_jsr_order)

add_executable(bluenes_bus_open_bus tests/bus_open_bus_test.cpp)
target_link_libraries(bluenes_bus_open_bus PRIVATE bluenes_core)
target_compile_options(bluenes_bus_open_bus PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME bluenes_bus_open_bus COMMAND bluenes_bus_open_bus)

add_executable(bluenes_controller_strobe tests/controller_strobe_test.cpp)
target_link_libraries(bluenes_controller_strobe PRIVATE bluenes_core)
target_compile_options(bluenes_controller_strobe PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME bluenes_controller_strobe COMMAND bluenes_controller_strobe)

add_executable(bluenes_apu_length tests/apu_length_test.cpp)
target_link_libraries(bluenes_apu_length PRIVATE bluenes_core)
target_compile_options(bluenes_apu_length PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME bluenes_apu_length COMMAND bluenes_apu_length)

# Audio tests: build both executables and register both in CTest with no
# arguments. The optional ROM-driven PCM mode of bluenes_apu_guest_pcm is
# exercised manually (a ROM path is never passed by CTest).
add_executable(bluenes_apu_channels tests/apu_channels_test.cpp)
target_link_libraries(bluenes_apu_channels PRIVATE bluenes_core)
target_compile_options(bluenes_apu_channels PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME bluenes_apu_channels COMMAND bluenes_apu_channels)

add_executable(bluenes_apu_guest_pcm tests/apu_guest_pcm_test.cpp)
target_link_libraries(bluenes_apu_guest_pcm PRIVATE bluenes_core)
target_compile_options(bluenes_apu_guest_pcm PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME bluenes_apu_guest_pcm COMMAND bluenes_apu_guest_pcm)

if(BLUENES_ENABLE_GUI)
  add_executable(bluenes_audio_sink_dummy_test
    tests/audio_sink_dummy_test.cpp
    src/audio_sink.cpp
  )
  target_link_libraries(bluenes_audio_sink_dummy_test
    PRIVATE bluenes_core PkgConfig::SDL2)
  target_compile_options(bluenes_audio_sink_dummy_test
    PRIVATE -Wall -Wextra -Wpedantic)
  add_test(NAME bluenes_audio_sink_dummy_test
           COMMAND bluenes_audio_sink_dummy_test)
  set_tests_properties(bluenes_audio_sink_dummy_test PROPERTIES
    ENVIRONMENT "SDL_AUDIODRIVER=dummy;SDL_VIDEODRIVER=dummy")
endif()

add_executable(bluenes_bus_oam_dma_timestamp tests/bus_oam_dma_timestamp_test.cpp)
target_link_libraries(bluenes_bus_oam_dma_timestamp PRIVATE bluenes_core)
target_compile_options(bluenes_bus_oam_dma_timestamp PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME bluenes_bus_oam_dma_timestamp COMMAND bluenes_bus_oam_dma_timestamp)

add_executable(bluenes_apu_serialize tests/apu_serialize_test.cpp)
target_link_libraries(bluenes_apu_serialize PRIVATE bluenes_core)
target_compile_options(bluenes_apu_serialize PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME bluenes_apu_serialize COMMAND bluenes_apu_serialize)

add_executable(bluenes_apu_deferred_ack tests/apu_deferred_ack_test.cpp)
target_link_libraries(bluenes_apu_deferred_ack PRIVATE bluenes_core)
target_compile_options(bluenes_apu_deferred_ack PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME bluenes_apu_deferred_ack COMMAND bluenes_apu_deferred_ack)

add_executable(bluenes_apu_inhibit_window tests/apu_inhibit_window_test.cpp)
target_link_libraries(bluenes_apu_inhibit_window PRIVATE bluenes_core)
target_compile_options(bluenes_apu_inhibit_window PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME bluenes_apu_inhibit_window COMMAND bluenes_apu_inhibit_window)
