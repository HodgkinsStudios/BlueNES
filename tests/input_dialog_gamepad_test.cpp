#include <gtk/gtk.h>
#include <SDL.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>

#include "bluenes/gamepad_sdl.hpp"
#include "bluenes/input_config.hpp"
#include "bluenes/input_dialog.hpp"

namespace {

int failures = 0;
void check(bool cond, const std::string& msg) {
    if (!cond) { std::cerr << "FAIL: " << msg << "\n"; ++failures; }
}

GtkWidget* find_grid(GtkWidget* dialog) {
    GtkWidget* content = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    GList* kids = gtk_container_get_children(GTK_CONTAINER(content));
    GtkWidget* g = nullptr;
    for (GList* l = kids; l; l = l->next) {
        if (GTK_IS_GRID(l->data)) { g = GTK_WIDGET(l->data); break; }
    }
    g_list_free(kids);
    return g;
}

// Find the pad bind button (grid col 3) for a given row.
GtkWidget* find_pad_button(GtkWidget* dialog, int row) {
    GtkWidget* grid = find_grid(dialog);
    if (!grid) return nullptr;
    return gtk_grid_get_child_at(GTK_GRID(grid), 3, row);
}
// Find the keyboard bind button (grid col 1) for a given row.
GtkWidget* find_kb_button(GtkWidget* dialog, int row) {
    GtkWidget* grid = find_grid(dialog);
    if (!grid) return nullptr;
    return gtk_grid_get_child_at(GTK_GRID(grid), 1, row);
}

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

// Push a button event into the SDL queue for the open virtual controller.
void sdl_button_event(SDL_JoystickID inst, Uint8 button, bool down) {
    SDL_Event e;
    SDL_zero(e);
    e.type = down ? SDL_CONTROLLERBUTTONDOWN : SDL_CONTROLLERBUTTONUP;
    e.cbutton.which = inst;
    e.cbutton.button = button;
    e.cbutton.state = down ? SDL_PRESSED : SDL_RELEASED;
    SDL_PushEvent(&e);
}

// Driver: locate the topmost visible dialog, click pad button for row,
// push an SDL button event, and emit the requested response. The polling
// timer inside the dialog (30 ms) reads backend->last_event() on each tick;
// we push the event before emitting the response so the dialog's own poll
// can consume it. The app's timer is not running in this harness, so we
// poll the backend from a small helper timer too.
struct Driver {
    int row = 0;
    Uint8 sdl_button = 0;
    gint response = GTK_RESPONSE_APPLY;
    bluenes::GamepadBackend* backend = nullptr;
    SDL_JoystickID inst = -1;
    bool armed = false;
    bool event_pushed = false;
    guint id = 0;
};

gboolean driver_tick(gpointer ud) {
    Driver* d = static_cast<Driver*>(ud);
    GList* wins = gtk_window_list_toplevels();
    GtkWidget* dlg = nullptr;
    for (GList* l = wins; l; l = l->next) {
        if (GTK_IS_DIALOG(l->data) && gtk_widget_get_visible(GTK_WIDGET(l->data))) {
            dlg = GTK_WIDGET(l->data); break;
        }
    }
    g_list_free(wins);
    if (!dlg) return TRUE;
    if (!d->armed) {
        GtkWidget* btn = find_pad_button(dlg, d->row);
        if (!btn) return TRUE;
        gtk_button_clicked(GTK_BUTTON(btn));
        d->armed = true;
        return TRUE;
    }
    if (!d->event_pushed) {
        sdl_button_event(d->inst, d->sdl_button, true);
        SDL_PumpEvents();
        // Poll the backend once so the dialog's poll timer can read the
        // recorded event; also poll once after the dialog's own timer runs.
        if (d->backend) {
            bluenes::InputArbiter arb(bluenes::InputConfig{});
            d->backend->set_capture_enabled(true);
            d->backend->poll(arb);
        }
        d->event_pushed = true;
        return TRUE;
    }
    // Give the dialog's 30 ms poll timer a chance to read last_event.
    gtk_dialog_response(GTK_DIALOG(dlg), d->response);
    return FALSE;
}

bool drive_pad(bluenes::InputConfig& cfg, bluenes::GamepadBackend* be,
               SDL_JoystickID inst, int row, Uint8 button, gint response) {
    Driver d;
    d.row = row;
    d.sdl_button = button;
    d.response = response;
    d.backend = be;
    d.inst = inst;
    const guint id = g_timeout_add(40, driver_tick, &d);
    const guint hard = g_timeout_add(5000, +[](gpointer) -> gboolean {
        std::fprintf(stderr, "dialog_gamepad_test: hard timeout\n");
        std::exit(2);
    }, nullptr);
    const bool changed = bluenes::run_input_dialog(nullptr, cfg, be);
    if (g_main_context_find_source_by_id(nullptr, id)) g_source_remove(id);
    if (g_main_context_find_source_by_id(nullptr, hard)) g_source_remove(hard);
    return changed;
}

// Helper for the release-only scenario: arm a pad row, wait a few ticks so
// the dialog's poll runs, inject a RELEASE-only event (as if a button was
// already held when the user opened the dialog and released it while
// capturing), wait for the capture timer to run several times, then inject
// a genuine different press and let the dialog accept it.
struct ReleaseThenPressDriver {
    int row = 0;
    Uint8 release_button = 0;      // e.g. SDL_CONTROLLER_BUTTON_START (already held)
    Uint8 press_button = 0;        // e.g. SDL_CONTROLLER_BUTTON_X
    gint response = GTK_RESPONSE_APPLY;
    bluenes::GamepadBackend* backend = nullptr;
    SDL_JoystickID inst = -1;
    int step = 0;
    int ticks_after_release = 0;
    guint id = 0;
};

gboolean release_then_press_tick(gpointer ud) {
    ReleaseThenPressDriver* d = static_cast<ReleaseThenPressDriver*>(ud);
    GList* wins = gtk_window_list_toplevels();
    GtkWidget* dlg = nullptr;
    for (GList* l = wins; l; l = l->next) {
        if (GTK_IS_DIALOG(l->data) && gtk_widget_get_visible(GTK_WIDGET(l->data))) {
            dlg = GTK_WIDGET(l->data); break;
        }
    }
    g_list_free(wins);
    if (!dlg) return TRUE;
    bluenes::InputArbiter arb(bluenes::InputConfig{});
    switch (d->step) {
        case 0: {
            GtkWidget* btn = find_pad_button(dlg, d->row);
            if (!btn) return TRUE;
            gtk_button_clicked(GTK_BUTTON(btn));
            d->step = 1;
            return TRUE;
        }
        case 1: {
            // Release-only event: a button held before arming, released
            // during capture. Must NOT remap and must NOT disarm.
            sdl_button_event(d->inst, d->release_button, false);
            SDL_PumpEvents();
            if (d->backend) d->backend->poll(arb);
            d->step = 2;
            return TRUE;
        }
        case 2: {
            // Let the dialog's 30 ms poll timer observe the release a few
            // times. If the fix were absent, the row would have mapped the
            // release button; with the fix, the row stays armed.
            ++d->ticks_after_release;
            if (d->backend) d->backend->poll(arb);
            if (d->ticks_after_release < 4) return TRUE;
            d->step = 3;
            return TRUE;
        }
        case 3: {
            // Genuine different press: this should be captured.
            sdl_button_event(d->inst, d->press_button, true);
            SDL_PumpEvents();
            if (d->backend) d->backend->poll(arb);
            d->step = 4;
            return TRUE;
        }
        case 4: {
            // Let one more poll tick see the press, then respond.
            gtk_dialog_response(GTK_DIALOG(dlg), d->response);
            return FALSE;
        }
    }
    return TRUE;
}

bool drive_release_then_press(bluenes::InputConfig& cfg,
                              bluenes::GamepadBackend* be, SDL_JoystickID inst,
                              int row, Uint8 release_button, Uint8 press_button,
                              gint response) {
    ReleaseThenPressDriver d;
    d.row = row; d.release_button = release_button;
    d.press_button = press_button; d.response = response;
    d.backend = be; d.inst = inst;
    const guint id = g_timeout_add(40, release_then_press_tick, &d);
    const guint hard = g_timeout_add(5000, +[](gpointer) -> gboolean {
        std::fprintf(stderr, "dialog_gamepad_test: release/press hard timeout\n");
        std::exit(2);
    }, nullptr);
    const bool changed = bluenes::run_input_dialog(nullptr, cfg, be);
    if (g_main_context_find_source_by_id(nullptr, id)) g_source_remove(id);
    if (g_main_context_find_source_by_id(nullptr, hard)) g_source_remove(hard);
    return changed;
}

}  // namespace

int main(int argc, char** argv) {
    if (!gtk_init_check(&argc, &argv)) {
        std::cerr << "dialog_gamepad_test: no display (run under Xvfb)\n";
        return 77;
    }
    if (SDL_Init(SDL_INIT_JOYSTICK | SDL_INIT_GAMECONTROLLER | SDL_INIT_EVENTS) != 0) {
        std::cerr << "dialog_gamepad_test: SDL init failed: " << SDL_GetError() << "\n";
        return 2;
    }
    const int rc = SDL_JoystickAttachVirtual(
        SDL_JOYSTICK_TYPE_GAMECONTROLLER,
        SDL_CONTROLLER_AXIS_MAX, SDL_CONTROLLER_BUTTON_MAX, 0);
    if (rc < 0) {
        std::cerr << "dialog_gamepad_test: virtual controller failed: "
                  << SDL_GetError() << "\n";
        SDL_Quit();
        return 2;
    }
    const SDL_JoystickID inst = SDL_JoystickGetDeviceInstanceID(rc);
    check(inst >= 0, "virtual controller instance id");

    bluenes::GamepadBackend be;
    check(be.available(), "backend available");
    check(be.controller_open(), "pre-attached controller opened");

    // Apply path: arm pad row 0 (NES A), inject SDL A press, Apply.
    {
        bluenes::InputConfig cfg;
        cfg.kb[0] = 0x7a;  // keep default 'z' as a keyboard sentinel
        const bool changed = drive_pad(cfg, &be, inst, 0,
                                       SDL_CONTROLLER_BUTTON_A, GTK_RESPONSE_APPLY);
        check(changed, "pad Apply returns true");
        check(cfg.pad[0] == 0, "pad A binding captured as SDL button 0");
        check(cfg.kb[0] == 0x7a, "keyboard A binding unchanged by pad Apply");
    }
    // Cancel path: arm pad row 1 (NES B), inject SDL B, Cancel.
    {
        bluenes::InputConfig cfg;
        cfg.pad[1] = 99;  // sentinel
        const bool changed = drive_pad(cfg, &be, inst, 1,
                                       SDL_CONTROLLER_BUTTON_B, GTK_RESPONSE_CANCEL);
        check(!changed, "pad Cancel returns false");
        check(cfg.pad[1] == 99, "pad Cancel leaves binding unchanged");
    }

    // Release-only then genuine press: a button held before arming and
    // released during capture must not remap the row; the row stays armed
    // until a real press arrives.
    {
        bluenes::InputConfig cfg;
        cfg.pad[3] = 42;  // sentinel for NES Start (row 3)
        const bool changed = drive_release_then_press(
            cfg, &be, inst,
            /*row=*/3,
            /*release_button=*/SDL_CONTROLLER_BUTTON_START,  // already held
            /*press_button=*/SDL_CONTROLLER_BUTTON_X,        // genuine new press
            GTK_RESPONSE_APPLY);
        check(changed, "release-then-press Apply returns true");
        check(cfg.pad[3] == SDL_CONTROLLER_BUTTON_X,
              "row 3 mapped to the genuine press, not the release");
        check(cfg.pad[3] != SDL_CONTROLLER_BUTTON_START,
              "row 3 not mapped to the released button");
    }

    SDL_JoystickDetachVirtual(rc);
    SDL_Quit();
    if (failures != 0) {
        std::cerr << "dialog_gamepad_test: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "dialog_gamepad_test: PASS\n";
    return 0;
}