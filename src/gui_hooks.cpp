#include "bluenes/gui_hooks.hpp"

#include "bluenes/input_dialog.hpp"

namespace bluenes {

void apply_new_config(GuiInput& in, const InputConfig& fresh) {
    in.config = fresh;
    in.arbiter.set_config(in.config);
    in.arbiter.release_all();
}

void release_input(GuiInput& in, Core& core) {
    in.arbiter.release_all();
    core.set_pad_mask(0);
}

gboolean on_key_press(GtkWidget*, GdkEventKey* ev, gpointer ud) {
    AppInputView* v = static_cast<AppInputView*>(ud);
    if (!v->input || !v->rom_loaded || !*v->rom_loaded) return FALSE;
    if (v->paused && *v->paused) return FALSE;
    const KeyCode k = normalize_gdk_keyval(ev->keyval);
    if (k != kInputNone) v->input->arbiter.keyboard_down(k);
    return FALSE;
}

gboolean on_key_release(GtkWidget*, GdkEventKey* ev, gpointer ud) {
    AppInputView* v = static_cast<AppInputView*>(ud);
    if (!v->input) return FALSE;
    const KeyCode k = normalize_gdk_keyval(ev->keyval);
    if (k != kInputNone) v->input->arbiter.keyboard_up(k);
    return FALSE;
}

gboolean on_focus_out(GtkWidget*, GdkEventFocus*, gpointer ud) {
    AppInputView* v = static_cast<AppInputView*>(ud);
    if (v->input && v->core) release_input(*v->input, *v->core);
    return FALSE;
}

}  // namespace bluenes
