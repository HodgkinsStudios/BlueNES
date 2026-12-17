#ifndef BLUENES_GUI_HOOKS_HPP
#define BLUENES_GUI_HOOKS_HPP

#include <gtk/gtk.h>

#include "bluenes/core.hpp"
#include "bluenes/input_config.hpp"

namespace bluenes {

// Value-owned GUI input state. Lives inside the GUI's App struct by value;
// no heap allocation, no raw pointers.
struct GuiInput {
    InputConfig config;
    InputArbiter arbiter{config};
};

// Replace the arbiter's config after a successful Input dialog Apply, and
// release any held keys so the new bindings start clean.
void apply_new_config(GuiInput& in, const InputConfig& fresh);

// Release all held input and zero the pad mask on the Core.
void release_input(GuiInput& in, Core& core);

// Signal handlers wired from gui_main.cpp. Each takes the App* as user_data
// via the small AppInputView struct below, which is the only thing they
// touch, so gui_main.cpp does not need to expose its App type here.
struct AppInputView {
    GuiInput* input = nullptr;
    Core* core = nullptr;
    bool* paused = nullptr;
    bool* rom_loaded = nullptr;
};

gboolean on_key_press(GtkWidget*, GdkEventKey*, gpointer app_view);
gboolean on_key_release(GtkWidget*, GdkEventKey*, gpointer app_view);
gboolean on_focus_out(GtkWidget*, GdkEventFocus*, gpointer app_view);

}  // namespace bluenes

#endif  // BLUENES_GUI_HOOKS_HPP
