#include "bluenes/input_dialog.hpp"

#include <cstdint>
#include <string>

#include "bluenes/gamepad_sdl.hpp"

namespace bluenes {

namespace {

enum class RowKind : std::uint8_t { kNes, kSave, kLoad };

struct Row {
    RowKind kind;
    int index;
    const char* label;
};

const Row kRows[10] = {
    {RowKind::kNes, 0, "A"}, {RowKind::kNes, 1, "B"},
    {RowKind::kNes, 2, "Select"}, {RowKind::kNes, 3, "Start"},
    {RowKind::kNes, 4, "Up"}, {RowKind::kNes, 5, "Down"},
    {RowKind::kNes, 6, "Left"}, {RowKind::kNes, 7, "Right"},
    {RowKind::kSave, 0, "Save State"}, {RowKind::kLoad, 0, "Load State"},
};
constexpr int kRowCount = 10;

struct Ctx {
    InputConfig working;
    GtkWidget* dialog = nullptr;
    GtkWidget* kb_buttons[kRowCount] = {};
    GtkWidget* pad_buttons[kRowCount] = {};
    GtkWidget* status = nullptr;
    GamepadBackend* backend = nullptr;
    bool pad_column = false;
    int capture_kb_row = -1;
    int capture_pad_row = -1;
    guint pad_poll_id = 0;
};

KeyCode* kb_field(InputConfig& cfg, const Row& r) {
    if (r.kind == RowKind::kNes) return &cfg.kb[r.index];
    if (r.kind == RowKind::kSave) return &cfg.save_kb;
    return &cfg.load_kb;
}
PadButton* pad_field(InputConfig& cfg, const Row& r) {
    if (r.kind == RowKind::kNes) return &cfg.pad[r.index];
    if (r.kind == RowKind::kSave) return &cfg.save_pad;
    return &cfg.load_pad;
}

std::string label_of_kb(KeyCode k) {
    if (k == kInputNone) return "(unbound)";
    const gchar* n = gdk_keyval_name(static_cast<guint>(k));
    return n ? std::string(n) : ("key " + std::to_string(k));
}

std::string label_of_pad(PadButton b) {
    if (b == kInputNone) return "(unbound)";
    // SDL_CONTROLLER_BUTTON_* names by value; SDL headers are pulled in via
    // gamepad_sdl.hpp. Only used for display.
    switch (b) {
        case 0: return "A"; case 1: return "B"; case 2: return "X"; case 3: return "Y";
        case 4: return "Back"; case 5: return "Guide"; case 6: return "Start";
        case 7: return "L3"; case 8: return "R3"; case 9: return "LB"; case 10: return "RB";
        case 11: return "D-Pad Up"; case 12: return "D-Pad Down";
        case 13: return "D-Pad Left"; case 14: return "D-Pad Right";
        default: return "button " + std::to_string(b);
    }
}

void refresh(Ctx* c) {
    for (int i = 0; i < kRowCount; ++i) {
        const std::string kt = (c->capture_kb_row == i)
            ? std::string("press a key...")
            : label_of_kb(*kb_field(c->working, kRows[i]));
        gtk_button_set_label(GTK_BUTTON(c->kb_buttons[i]), kt.c_str());
        if (c->pad_column && c->pad_buttons[i]) {
            const std::string pt = (c->capture_pad_row == i)
                ? std::string("press a button...")
                : label_of_pad(*pad_field(c->working, kRows[i]));
            gtk_button_set_label(GTK_BUTTON(c->pad_buttons[i]), pt.c_str());
        }
    }
}

void set_status(Ctx* c, const std::string& s) {
    if (c->status) gtk_label_set_text(GTK_LABEL(c->status), s.c_str());
}

void disarm_pad(Ctx* c) {
    c->capture_pad_row = -1;
    if (c->pad_poll_id) {
        g_source_remove(c->pad_poll_id);
        c->pad_poll_id = 0;
    }
    if (c->backend) {
        c->backend->set_capture_enabled(false);
        c->backend->clear_last_event();
    }
    refresh(c);
}

gboolean pad_poll_tick(gpointer ud) {
    Ctx* c = static_cast<Ctx*>(ud);
    if (c->capture_pad_row < 0 || !c->backend) {
        c->pad_poll_id = 0;
        return FALSE;
    }
    const auto ev = c->backend->last_event();
    if (ev.valid && ev.pressed) {
        // Only a genuine press remaps. A release that slipped in (e.g. a
        // button held before arming, released during capture) is consumed
        // and cleared so it does not stay latched, but the row keeps
        // waiting for the next press.
        *pad_field(c->working, kRows[c->capture_pad_row]) = ev.button;
        disarm_pad(c);
        return FALSE;
    }
    if (ev.valid && !ev.pressed) {
        // Ignore the release and clear it so a subsequent press records
        // freshly, while keeping the row armed.
        c->backend->clear_last_event();
    }
    return TRUE;
}

void arm_pad(Ctx* c, int row) {
    if (!c->backend || !c->backend->available()) {
        set_status(c, "gamepad unavailable (keyboard only)");
        return;
    }
    if (!c->backend->controller_open()) {
        set_status(c, "no controller connected; connect one and press a button");
    } else {
        set_status(c, "press a gamepad button (Backspace/Delete to clear, Esc to cancel)");
    }
    c->capture_kb_row = -1;
    disarm_pad(c);
    c->capture_pad_row = row;
    c->backend->clear_last_event();
    c->backend->set_capture_enabled(true);
    refresh(c);
    c->pad_poll_id = g_timeout_add(30, pad_poll_tick, c);
}

void on_kb_bind_clicked(GtkButton* b, gpointer ud) {
    Ctx* c = static_cast<Ctx*>(ud);
    disarm_pad(c);
    c->capture_kb_row = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "row"));
    refresh(c);
}
void on_pad_bind_clicked(GtkButton* b, gpointer ud) {
    Ctx* c = static_cast<Ctx*>(ud);
    arm_pad(c, GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "row")));
}
void on_kb_clear_clicked(GtkButton* b, gpointer ud) {
    Ctx* c = static_cast<Ctx*>(ud);
    const int i = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "row"));
    *kb_field(c->working, kRows[i]) = kInputNone;
    refresh(c);
}
void on_pad_clear_clicked(GtkButton* b, gpointer ud) {
    Ctx* c = static_cast<Ctx*>(ud);
    const int i = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "row"));
    *pad_field(c->working, kRows[i]) = kInputNone;
    refresh(c);
}

gboolean on_key_press(GtkWidget*, GdkEventKey* ev, gpointer ud) {
    Ctx* c = static_cast<Ctx*>(ud);
    if (c->capture_kb_row < 0) return FALSE;
    if (ev->keyval == GDK_KEY_Escape) { c->capture_kb_row = -1; refresh(c); return TRUE; }
    if (ev->keyval == GDK_KEY_BackSpace || ev->keyval == GDK_KEY_Delete) {
        *kb_field(c->working, kRows[c->capture_kb_row]) = kInputNone;
        c->capture_kb_row = -1; refresh(c); return TRUE;
    }
    const KeyCode k = normalize_gdk_keyval(ev->keyval);
    if (k == kInputNone) return TRUE;
    *kb_field(c->working, kRows[c->capture_kb_row]) = k;
    c->capture_kb_row = -1;
    refresh(c);
    return TRUE;
}

void build_grid(Ctx* c, GtkWidget* grid) {
    for (int i = 0; i < kRowCount; ++i) {
        GtkWidget* lbl = gtk_label_new(kRows[i].label);
        gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
        gtk_grid_attach(GTK_GRID(grid), lbl, 0, i, 1, 1);

        c->kb_buttons[i] = gtk_button_new_with_label("(unbound)");
        gtk_widget_set_hexpand(c->kb_buttons[i], TRUE);
        g_object_set_data(G_OBJECT(c->kb_buttons[i]), "row", GINT_TO_POINTER(i));
        g_signal_connect(c->kb_buttons[i], "clicked", G_CALLBACK(on_kb_bind_clicked), c);
        gtk_grid_attach(GTK_GRID(grid), c->kb_buttons[i], 1, i, 1, 1);

        GtkWidget* kb_clr = gtk_button_new_with_label("Clear");
        g_object_set_data(G_OBJECT(kb_clr), "row", GINT_TO_POINTER(i));
        g_signal_connect(kb_clr, "clicked", G_CALLBACK(on_kb_clear_clicked), c);
        gtk_grid_attach(GTK_GRID(grid), kb_clr, 2, i, 1, 1);

        if (c->pad_column) {
            c->pad_buttons[i] = gtk_button_new_with_label("(unbound)");
            gtk_widget_set_hexpand(c->pad_buttons[i], TRUE);
            g_object_set_data(G_OBJECT(c->pad_buttons[i]), "row", GINT_TO_POINTER(i));
            g_signal_connect(c->pad_buttons[i], "clicked", G_CALLBACK(on_pad_bind_clicked), c);
            gtk_grid_attach(GTK_GRID(grid), c->pad_buttons[i], 3, i, 1, 1);

            GtkWidget* pad_clr = gtk_button_new_with_label("Clear");
            g_object_set_data(G_OBJECT(pad_clr), "row", GINT_TO_POINTER(i));
            g_signal_connect(pad_clr, "clicked", G_CALLBACK(on_pad_clear_clicked), c);
            gtk_grid_attach(GTK_GRID(grid), pad_clr, 4, i, 1, 1);
        }
    }
}

bool run_dialog_impl(GtkWindow* parent, InputConfig& in_out, GamepadBackend* backend) {
    Ctx c;
    c.working = in_out;
    c.backend = backend;
    c.pad_column = (backend != nullptr);

    c.dialog = gtk_dialog_new_with_buttons(
        "Input", parent,
        static_cast<GtkDialogFlags>(GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT),
        "_Cancel", GTK_RESPONSE_CANCEL, "_Apply", GTK_RESPONSE_APPLY, nullptr);
    gtk_window_set_default_size(GTK_WINDOW(c.dialog), 560, 460);

    GtkWidget* area = gtk_dialog_get_content_area(GTK_DIALOG(c.dialog));
    GtkWidget* grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 4);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 8);
    gtk_container_set_border_width(GTK_CONTAINER(grid), 8);
    gtk_container_add(GTK_CONTAINER(area), grid);
    build_grid(&c, grid);

    if (c.pad_column) {
        GtkWidget* hdr = gtk_label_new("Keyboard   |   Gamepad");
        gtk_label_set_xalign(GTK_LABEL(hdr), 0.0f);
        gtk_grid_attach(GTK_GRID(grid), hdr, 0, kRowCount, 5, 1);
        c.status = gtk_label_new("");
        gtk_label_set_xalign(GTK_LABEL(c.status), 0.0f);
        gtk_grid_attach(GTK_GRID(grid), c.status, 0, kRowCount + 1, 5, 1);
        if (!backend->available()) {
            set_status(&c, "gamepad unavailable (keyboard still works)");
        } else if (!backend->controller_open()) {
            set_status(&c, "no controller connected yet; pad column will capture once one appears");
        }
    }

    g_signal_connect(c.dialog, "key-press-event", G_CALLBACK(on_key_press), &c);
    refresh(&c);
    gtk_widget_show_all(c.dialog);
    const gint resp = gtk_dialog_run(GTK_DIALOG(c.dialog));

    disarm_pad(&c);
    if (c.capture_kb_row >= 0) c.capture_kb_row = -1;
    gtk_widget_destroy(c.dialog);

    if (resp == GTK_RESPONSE_APPLY) {
        in_out = c.working;
        return true;
    }
    return false;
}

}  // namespace

KeyCode normalize_gdk_keyval(guint keyval) {
    if (keyval == 0) return kInputNone;
    switch (keyval) {
        case GDK_KEY_Shift_L: case GDK_KEY_Shift_R:
        case GDK_KEY_Control_L: case GDK_KEY_Control_R:
        case GDK_KEY_Alt_L: case GDK_KEY_Alt_R:
        case GDK_KEY_Meta_L: case GDK_KEY_Meta_R:
        case GDK_KEY_Super_L: case GDK_KEY_Super_R:
        case GDK_KEY_Caps_Lock: case GDK_KEY_Num_Lock:
            return kInputNone;
        default: break;
    }
    const guint lower = gdk_keyval_to_lower(keyval);
    if (lower == 0 || lower > 0x10FFFFu) return kInputNone;
    return static_cast<KeyCode>(lower);
}

bool run_input_dialog(GtkWindow* parent, InputConfig& in_out) {
    return run_dialog_impl(parent, in_out, nullptr);
}

bool run_input_dialog(GtkWindow* parent, InputConfig& in_out, GamepadBackend* backend) {
    return run_dialog_impl(parent, in_out, backend);
}

}  // namespace bluenes