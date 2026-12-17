#include <gtk/gtk.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>

#include "bluenes/input_config.hpp"
#include "bluenes/input_dialog.hpp"

namespace {

int failures = 0;
void check(bool cond, const std::string& msg) {
    if (!cond) { std::cerr << "FAIL: " << msg << "\n"; ++failures; }
}

// Find the single GtkGrid child inside the dialog's content area (a GtkBox).
GtkWidget* find_grid(GtkWidget* dialog) {
    GtkWidget* content = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    GList* kids = gtk_container_get_children(GTK_CONTAINER(content));
    GtkWidget* grid = nullptr;
    for (GList* l = kids; l; l = l->next) {
        if (GTK_IS_GRID(l->data)) { grid = GTK_WIDGET(l->data); break; }
    }
    g_list_free(kids);
    return grid;
}

// Emit a real key-press-event through the dialog's signal path so the
// installed handler runs and its handled return value is observable.
bool emit_key(GtkWidget* dialog, guint keyval) {
    GdkEvent* ev = gdk_event_new(GDK_KEY_PRESS);
    GdkWindow* win = gtk_widget_get_window(dialog);
    if (win) ev->key.window = GDK_WINDOW(g_object_ref(win));
    ev->key.send_event = TRUE;
    ev->key.time = GDK_CURRENT_TIME;
    ev->key.keyval = keyval;
    ev->key.hardware_keycode = 0;
    ev->key.group = 0;
    gboolean handled = FALSE;
    g_signal_emit_by_name(dialog, "key-press-event", ev, &handled);
    gdk_event_free(ev);
    return handled != FALSE;
}

struct Driver {
    int row = 0;
    guint keyval = 0;
    gint response = GTK_RESPONSE_APPLY;
    bool fired = false;
    guint tick_id = 0;
};

gboolean driver_tick(gpointer ud) {
    Driver* d = static_cast<Driver*>(ud);
    if (d->fired) return TRUE;
    GList* wins = gtk_window_list_toplevels();
    GtkWidget* dlg = nullptr;
    for (GList* l = wins; l; l = l->next) {
        if (GTK_IS_DIALOG(l->data) && gtk_widget_get_visible(GTK_WIDGET(l->data))) {
            dlg = GTK_WIDGET(l->data);
            break;
        }
    }
    g_list_free(wins);
    if (!dlg) return TRUE;
    GtkWidget* grid = find_grid(dlg);
    if (!grid) return TRUE;
    GtkWidget* btn = gtk_grid_get_child_at(GTK_GRID(grid), 1, d->row);
    if (!btn) return TRUE;
    gtk_button_clicked(GTK_BUTTON(btn));
    const bool handled = emit_key(dlg, d->keyval);
    if (!handled) {
        std::fprintf(stderr, "driver: key event not handled\n");
    }
    gtk_dialog_response(GTK_DIALOG(dlg), d->response);
    d->fired = true;
    return FALSE;
}

bool drive_dialog(bluenes::InputConfig& cfg, int row, guint keyval, gint response) {
    Driver d;
    d.row = row;
    d.keyval = keyval;
    d.response = response;
    const guint tick_id = g_timeout_add(30, driver_tick, &d);
    const guint hard_id = g_timeout_add(5000, +[](gpointer) -> gboolean {
        std::fprintf(stderr, "input_dialog_test: hard timeout\n");
        std::exit(2);
    }, nullptr);
    const bool changed = bluenes::run_input_dialog(nullptr, cfg);
    if (g_main_context_find_source_by_id(nullptr, tick_id)) {
        g_source_remove(tick_id);
    }
    if (g_main_context_find_source_by_id(nullptr, hard_id)) {
        g_source_remove(hard_id);
    }
    return changed;
}

}  // namespace

int main(int argc, char** argv) {
    if (!gtk_init_check(&argc, &argv)) {
        std::cerr << "input_dialog_test: no display (run under Xvfb)\n";
        return 77;
    }

    {
        bluenes::InputConfig c;
        check(c.kb[0] == 0x7a, "default A -> 'z'");
        check(c.kb[1] == 0x78, "default B -> 'x'");
        check(c.kb[2] == 0x20, "default Select -> space");
        check(c.kb[3] == 0xff0d, "default Start -> Return");
        check(c.kb[4] == 0xff52 && c.kb[5] == 0xff54, "default Up/Down arrows");
        check(c.kb[6] == 0xff51 && c.kb[7] == 0xff53, "default Left/Right arrows");
    }
    check(bluenes::normalize_gdk_keyval(GDK_KEY_Shift_L) == bluenes::kInputNone, "Shift_L rejected");
    check(bluenes::normalize_gdk_keyval(GDK_KEY_Control_L) == bluenes::kInputNone, "Control_L rejected");
    check(bluenes::normalize_gdk_keyval(GDK_KEY_Z) == 0x7a, "Shifted Z normalizes to 'z'");

    {
        bluenes::InputConfig cfg;
        const guint key = 'q';
        const bool changed = drive_dialog(cfg, 0, key, GTK_RESPONSE_APPLY);
        check(changed, "Apply returns true");
        check(cfg.kb[0] == static_cast<bluenes::KeyCode>(key), "Apply captured 'q' into A");
    }
    {
        bluenes::InputConfig cfg;
        cfg.kb[0] = 0x61;  // sentinel 'a'
        const bool changed = drive_dialog(cfg, 0, 'q', GTK_RESPONSE_CANCEL);
        check(!changed, "Cancel returns false");
        check(cfg.kb[0] == 0x61, "Cancel leaves A binding unchanged");
    }

    if (failures != 0) {
        std::cerr << "input_dialog_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "input_dialog_test: PASS\n";
    return 0;
}