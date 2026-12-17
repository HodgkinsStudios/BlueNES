#ifndef BLUENES_INPUT_DIALOG_HPP
#define BLUENES_INPUT_DIALOG_HPP

#include <gtk/gtk.h>

#include "bluenes/input_config.hpp"

namespace bluenes {

class GamepadBackend;

// Keyboard-only dialog: edits keyboard bindings of an InputConfig. Existing
// overload, unchanged behavior. On Apply writes back into *in_out and
// returns true; on Cancel leaves *in_out untouched and returns false.
bool run_input_dialog(GtkWindow* parent, InputConfig& in_out);

// Gamepad-capable dialog: adds a pad button column for all NES buttons and
// the Save/Load actions. If backend is non-null and available, pad buttons
// arm a row for capture; the dialog polls backend->last_event() on a small
// timer while a row is armed, so the caller's app timer must keep polling
// the backend inside the nested GTK loop. Gameplay capture is off while
// the dialog is modal if the caller paused the emulator as documented; the
// dialog sets capture_enabled(true) only while a row is armed and clears it
// on disarm/close.
//
// Passing a null backend, or one whose available() is false, shows the pad
// column read-only with a status; keyboard bindings remain fully editable.
bool run_input_dialog(GtkWindow* parent, InputConfig& in_out,
                      GamepadBackend* backend);

// Normalize a GTK keyval to the code stored in KeyCode fields. Unchanged.
KeyCode normalize_gdk_keyval(guint keyval);

}  // namespace bluenes

#endif  // BLUENES_INPUT_DIALOG_HPP