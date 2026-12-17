#include <gtk/gtk.h>
#include <SDL.h>
#include "bluenes/audio_sink.hpp"
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>

#include "bluenes/core.hpp"
#include "bluenes/input_config.hpp"
#include "bluenes/input_dialog.hpp"
#include "bluenes/gui_hooks.hpp"
#include "bluenes/gamepad_sdl.hpp"

namespace {

struct App {
    bluenes::Core core;
    GtkWidget* window = nullptr;
    GtkWidget* canvas = nullptr;
    GtkWidget* status = nullptr;
    bool rom_loaded = false;
    // Absolute monotonic deadline (microseconds) for the next emulated frame.
    // 0 means "not primed"; on the next tick the deadline is initialised to
    // now + period. Preserves the exact 16667 us period across ticks,
    // independent of the GTK timer's own quantization.
    gint64 next_frame_us = 0;
    bluenes::GuiInput input;
    bool paused = false;
    bluenes::AppInputView input_view;
    bluenes::GamepadBackend gamepad;
    bool gamepad_input_ok = false;
    bool gamepad_gate_was_enabled = false;
    int state_slot = 1;
    bluenes::AudioSink audio_sink;
    bool audio_paused = false;   // tracks the modal-pause transition
};

void set_status(App* app, const std::string& msg) {
    if (app->status) {
        gtk_label_set_text(GTK_LABEL(app->status), msg.c_str());
    }
}

// Draw the framebuffer scaled to preserve 256:240 aspect within allocation.
gboolean on_draw(GtkWidget* widget, cairo_t* cr, gpointer user_data) {
    App* app = static_cast<App*>(user_data);
    const int aw = gtk_widget_get_allocated_width(widget);
    const int ah = gtk_widget_get_allocated_height(widget);

    cairo_set_source_rgb(cr, 0, 0, 0);
    cairo_paint(cr);

    if (!app->rom_loaded) {
        return TRUE;
    }

    constexpr int kFbW = bluenes::Framebuffer::kWidth;
    constexpr int kFbH = bluenes::Framebuffer::kHeight;
    const double scale = std::min(static_cast<double>(aw) / kFbW,
                                  static_cast<double>(ah) / kFbH);
    const double dw = kFbW * scale;
    const double dh = kFbH * scale;
    const double ox = (aw - dw) * 0.5;
    const double oy = (ah - dh) * 0.5;

    cairo_surface_t* surf = cairo_image_surface_create(
        CAIRO_FORMAT_RGB24, kFbW, kFbH);
    unsigned char* dst = cairo_image_surface_get_data(surf);
    const int stride = cairo_image_surface_get_stride(surf);
    const std::uint8_t* src = app->core.ppu().framebuffer().data();
    for (int y = 0; y < kFbH; ++y) {
        std::uint32_t* row = reinterpret_cast<std::uint32_t*>(dst + y * stride);
        for (int x = 0; x < kFbW; ++x) {
            const std::uint8_t r = src[(y * kFbW + x) * 3 + 0];
            const std::uint8_t g = src[(y * kFbW + x) * 3 + 1];
            const std::uint8_t b = src[(y * kFbW + x) * 3 + 2];
            row[x] = (static_cast<std::uint32_t>(r) << 16) |
                     (static_cast<std::uint32_t>(g) << 8) |
                     static_cast<std::uint32_t>(b);
        }
    }
    cairo_surface_mark_dirty(surf);
    cairo_save(cr);
    cairo_translate(cr, ox, oy);
    cairo_scale(cr, scale, scale);
    cairo_set_source_surface(cr, surf, 0, 0);
    cairo_paint(cr);
    cairo_restore(cr);
    cairo_surface_destroy(surf);
    return TRUE;
}

void do_open(App* app) {
    GtkFileChooserNative* dlg = gtk_file_chooser_native_new(
        "Open NES ROM", GTK_WINDOW(app->window),
        GTK_FILE_CHOOSER_ACTION_OPEN, "_Open", "_Cancel");
    GtkFileFilter* filter = gtk_file_filter_new();
    gtk_file_filter_set_name(filter, "NES ROM (*.nes)");
    gtk_file_filter_add_pattern(filter, "*.nes");
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dlg), filter);
    const gint resp = gtk_native_dialog_run(GTK_NATIVE_DIALOG(dlg));
    std::string path;
    if (resp == GTK_RESPONSE_ACCEPT) {
        gchar* f = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dlg));
        if (f) { path = f; g_free(f); }
    }
    g_object_unref(dlg);
    if (path.empty()) {
        return;  // cancel: no changes
    }
    std::string err;
    if (!app->core.load_rom_file(path, &err)) {
        set_status(app, std::string("load failed: ") + err);
        return;  // prior ROM preserved by Core::load_rom_file
    }
    app->core.reset();
    app->audio_sink.clear_queue();
    app->core.enable_audio(app->audio_sink.is_open());
    app->rom_loaded = true;
    set_status(app, std::string("loaded: ") + path);
}

void do_reset(App* app) {
    if (!app->rom_loaded) { set_status(app, "reset: no ROM loaded"); return; }
    bluenes::release_input(app->input, app->core);
    app->core.reset();
    app->audio_sink.clear_queue();
    app->core.enable_audio(app->audio_sink.is_open());
    set_status(app, "reset");
}

void do_config_input(App* app) {
    app->paused = true;
    bluenes::release_input(app->input, app->core);
    bluenes::InputConfig fresh = app->input.config;
    if (bluenes::run_input_dialog(GTK_WINDOW(app->window), fresh, &app->gamepad)) {
        bluenes::apply_new_config(app->input, fresh);
        const std::string root = bluenes::BatteryStore::default_root();
        std::string err;
        if (root.empty() || !app->input.config.save(root, &err)) {
            set_status(app, std::string("input config save failed: ") + err);
        } else {
            set_status(app, "input config saved");
        }
    }
    bluenes::release_input(app->input, app->core);
    app->paused = false;
}

void do_exit(App* app) {
    const auto st = app->core.flush_battery();
    if (app->core.cartridge().has_battery() &&
        app->core.cartridge().has_prg_ram() &&
        st != bluenes::BatteryStore::Status::kOk) {
        const std::string msg = std::string("Battery save failed: ") +
                                app->core.battery_last_error();
        set_status(app, msg);
        // Modal dialog so the error survives the quit; the user must
        // acknowledge it before the window is destroyed.
        GtkWidget* dlg = gtk_message_dialog_new(
            GTK_WINDOW(app->window),
            GTK_DIALOG_MODAL,
            GTK_MESSAGE_ERROR,
            GTK_BUTTONS_OK,
            "%s", msg.c_str());
        gtk_window_set_title(GTK_WINDOW(dlg), "BLUENES");
        gtk_dialog_run(GTK_DIALOG(dlg));
        gtk_widget_destroy(dlg);
    }
    gtk_main_quit();
}

void do_system_save(App* app) {
    if (!app->rom_loaded) { set_status(app, "save state: no ROM loaded"); return; }
    std::string err;
    if (!app->core.save_state(app->state_slot, &err)) {
        set_status(app, std::string("save state failed: ") + err);
        return;
    }
    set_status(app, "state saved to slot " + std::to_string(app->state_slot));
}

void do_system_load(App* app) {
    if (!app->rom_loaded) { set_status(app, "load state: no ROM loaded"); return; }
    std::string err;
    if (!app->core.load_state(app->state_slot, &err)) {
        set_status(app, std::string("load state failed: ") + err);
        return;
    }
    app->audio_sink.clear_queue();
    gtk_widget_queue_draw(app->canvas);
    set_status(app, "state loaded from slot " + std::to_string(app->state_slot));
}

void on_system_save(GtkMenuItem*, gpointer a) { do_system_save(static_cast<App*>(a)); }
void on_system_load(GtkMenuItem*, gpointer a) { do_system_load(static_cast<App*>(a)); }

void poll_state_action_edges(App* app) {
    // Discard latched action presses when they must not fire: modal open,
    // no ROM loaded, or window not focused. This is the same focus check
    // the gameplay gate uses.
    const bool window_active =
        app->window != nullptr &&
        gtk_window_is_active(GTK_WINDOW(app->window)) != FALSE;
    if (app->paused || !app->rom_loaded || !window_active) {
        app->input.arbiter.discard_action_presses();
        return;
    }
    if (app->input.arbiter.consume_save_action_press()) do_system_save(app);
    if (app->input.arbiter.consume_load_action_press()) do_system_load(app);
}

gboolean on_tick(gpointer user_data) {
    App* app = static_cast<App*>(user_data);

    // Effective gameplay gate: gamepad initialized, ROM loaded, not paused
    // on a modal, and the GTK window is the active (focused) window. The
    // focus check is what stops SDL gameplay input when the user alt-tabs
    // away: SDL still delivers events, but the arbiter must not see them.
    const bool window_active = gtk_window_is_active(GTK_WINDOW(app->window)) != FALSE;
    const bool gameplay_enabled = app->gamepad.available() &&
                                  app->rom_loaded &&
                                  !app->paused &&
                                  window_active;

    // On the enabled -> disabled transition, clear held gamepad state once
    // so a button held at the moment of focus loss or modal open does not
    // stay pressed when the gate re-opens. The arbiter owns the held bits;
    // gamepad_disconnected() releases only the gamepad side, leaving any
    // keyboard-held bits untouched.
    if (app->gamepad_gate_was_enabled && !gameplay_enabled) {
        app->input.arbiter.gamepad_disconnected();
    }
    app->gamepad_gate_was_enabled = gameplay_enabled;
    app->gamepad.set_input_enabled(gameplay_enabled);

    // Poll SDL events every tick regardless of the gate so hotplug keeps
    // working and remap capture (when enabled in the dialog tranche) can
    // observe events. The gate above stops gameplay delivery inside poll().
    if (app->gamepad.available()) {
        app->gamepad.poll(app->input.arbiter);
    }
    poll_state_action_edges(app);

    if (app->paused || !app->rom_loaded) {
        app->next_frame_us = 0;
        // Pause the audio device and clear its queue once on the transition
        // into pause / no-ROM; resume clears the queue again to avoid
        // playing stale samples when the modal closes.
        if (!app->audio_paused) {
            app->audio_sink.set_paused(true);
            app->audio_sink.clear_queue();
            app->audio_paused = true;
        }
        return TRUE;
    }
    if (app->audio_paused) {
        app->audio_sink.clear_queue();
        app->audio_sink.set_paused(false);
        app->audio_paused = false;
    }

    constexpr gint64 kPeriodUs = 16667;
    const gint64 now_us = g_get_monotonic_time();

    if (app->next_frame_us == 0) {
        app->next_frame_us = now_us + kPeriodUs;
        return TRUE;
    }

    const gint64 backlog = now_us - app->next_frame_us;
    if (backlog > 2 * kPeriodUs) {
        app->next_frame_us = now_us + kPeriodUs;
        return TRUE;
    }

    int frames_run = 0;
    while (app->next_frame_us <= now_us && frames_run < 2) {
        app->core.set_pad_mask(app->input.arbiter.current_pad_mask());
        app->core.run_frame();
        // Drain the PCM produced by this frame and queue it. Bounded by
        // the mixer's ring (4096 samples); the drain is non-blocking. No
        // guest progression: the sink only consumes already-rendered PCM.
        if (app->audio_sink.is_open() && app->core.audio_enabled()) {
            std::int16_t pcm[4096];
            int n;
            while ((n = app->core.drain_audio(pcm, 4096)) > 0) {
                app->audio_sink.queue(pcm, n);
            }
        }
        app->next_frame_us += kPeriodUs;
        ++frames_run;
    }

    if (frames_run > 0) {
        gtk_widget_queue_draw(app->canvas);
    }
    return TRUE;
}

gboolean on_delete(GtkWidget*, GdkEvent*, gpointer user_data) {
    do_exit(static_cast<App*>(user_data));
    return TRUE;
}

void menu_item(GtkWidget* menu, const char* label, GCallback cb, App* app) {
    GtkWidget* item = gtk_menu_item_new_with_label(label);
    g_signal_connect(item, "activate", cb, app);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
}

void on_open(GtkMenuItem*, gpointer a) {
    App* app = static_cast<App*>(a);
    app->paused = true;
    bluenes::release_input(app->input, app->core);
    do_open(app);
    app->paused = false;
}
void on_reset(GtkMenuItem*, gpointer a) { do_reset(static_cast<App*>(a)); }
void on_file_exit(GtkMenuItem*, gpointer a) { do_exit(static_cast<App*>(a)); }
void on_config_input(GtkMenuItem*, gpointer a) { do_config_input(static_cast<App*>(a)); }

void on_slot_toggled(GtkCheckMenuItem* item, gpointer a) {
    App* app = static_cast<App*>(a);
    if (!gtk_check_menu_item_get_active(item)) return;
    const int s = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(item), "slot"));
    if (s >= 1 && s <= 4) app->state_slot = s;
}





int run_smoke_test(const std::string& rom_path) {
    App app;
    // Step 1: default state.
    if (app.rom_loaded) {
        std::fprintf(stderr, "smoke: FAIL default rom_loaded is true\n");
        return 1;
    }
    // Step 2: load, reset, run one frame.
    if (!rom_path.empty()) {
        std::string err;
        if (!app.core.load_rom_file(rom_path, &err)) {
            std::fprintf(stderr, "smoke: FAIL load '%s': %s\n",
                         rom_path.c_str(), err.c_str());
            return 1;
        }
        app.core.reset();
        app.rom_loaded = true;
        // Advance a bounded number of frames. Pass if the PPU produced
        // frames (the counter moves) and the framebuffer becomes non-black
        // at any sampled frame, or if the cartridge legitimately renders
        // black at boot (SMB1) as long as the CPU has not halted and the
        // PPU kept stepping. The intent is "the machine ran", not "the
        // first frame has visible pixels".
        const std::uint64_t frames_before = app.core.ppu_frames();
        constexpr int kMaxFrames = 60;
        bool saw_nonblack = false;
        constexpr int kFbW = bluenes::Framebuffer::kWidth;
        constexpr int kFbH = bluenes::Framebuffer::kHeight;
        for (int f = 0; f < kMaxFrames; ++f) {
            app.core.run_frame();
            if (app.core.cpu().halted()) break;
            const std::uint8_t* fb = app.core.ppu().framebuffer().data();
            for (int i = 0; i < kFbW * kFbH * 3; ++i) {
                if (fb[i] != 0) { saw_nonblack = true; break; }
            }
            if (saw_nonblack) break;
        }
        const std::uint64_t frames_after = app.core.ppu_frames();
        if (frames_after <= frames_before) {
            std::fprintf(stderr, "smoke: FAIL PPU frame counter did not advance\n");
            return 1;
        }
        if (!saw_nonblack && app.core.cpu().halted()) {
            std::fprintf(stderr, "smoke: FAIL CPU halted before any frame\n");
            return 1;
        }
        // Note: !saw_nonblack with the CPU still running is accepted
        // because SMB1 and similar cartridges legitimately boot black.

        // Step 3: invalid load must fail and leave the loaded cartridge intact.
        std::string bad = rom_path + ".definitely_missing";
        std::string err2;
        if (app.core.load_rom_file(bad, &err2)) {
            std::fprintf(stderr, "smoke: FAIL invalid path was accepted\n");
            return 1;
        }
        if (!app.rom_loaded ||
            !app.core.cartridge().loaded() ||
            app.core.rom_path() != rom_path) {
            std::fprintf(stderr,
                         "smoke: FAIL prior cartridge not preserved after bad load\n");
            return 1;
        }
    }
    // Step 4: flush like do_exit.
    const auto st = app.core.flush_battery();
    if (app.core.cartridge().has_battery() &&
        app.core.cartridge().has_prg_ram() &&
        st != bluenes::BatteryStore::Status::kOk) {
        std::fprintf(stderr, "smoke: FAIL battery flush: %s\n",
                     app.core.battery_last_error().c_str());
        return 1;
    }
    std::printf("smoke: PASS rom_path=%s loaded=%d\n",
                rom_path.c_str(), app.rom_loaded ? 1 : 0);
    return 0;
}

GtkWidget* build_system_menu(App* app) {
    GtkWidget* sys_item = gtk_menu_item_new_with_label("System");
    GtkWidget* sys_menu = gtk_menu_new();
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(sys_item), sys_menu);
    menu_item(sys_menu, "Save State", G_CALLBACK(on_system_save), app);
    menu_item(sys_menu, "Load State", G_CALLBACK(on_system_load), app);
    GtkWidget* slot_item = gtk_menu_item_new_with_label("State Slot");
    GtkWidget* slot_menu = gtk_menu_new();
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(slot_item), slot_menu);
    GSList* slot_group = nullptr;
    for (int s = 1; s <= 4; ++s) {
        char label[32];
        std::snprintf(label, sizeof(label), "Slot %d", s);
        GtkWidget* radio = gtk_radio_menu_item_new_with_label(slot_group, label);
        slot_group = gtk_radio_menu_item_get_group(GTK_RADIO_MENU_ITEM(radio));
        g_object_set_data(G_OBJECT(radio), "slot", GINT_TO_POINTER(s));
        g_signal_connect(radio, "toggled", G_CALLBACK(on_slot_toggled), app);
        gtk_menu_shell_append(GTK_MENU_SHELL(slot_menu), radio);
        if (s == 1) gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(radio), TRUE);
    }
    gtk_menu_shell_append(GTK_MENU_SHELL(sys_menu), slot_item);
    return sys_item;
}

}  // namespace

int main(int argc, char** argv) {
    // Smoke mode: `bluenes-gui --smoke-test PATH` or `bluenes-gui --smoke-test`
    // (no path). Runs without opening a window and exits with a status code.
    // Requires a display for gtk_init; under Xvfb this works.
    std::string smoke_path;
    bool smoke = false;
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--smoke-test") {
            smoke = true;
            if (i + 1 < argc && argv[i + 1][0] != '-') {
                smoke_path = argv[i + 1];
                ++i;
            }
        }
    }
    gtk_init(&argc, &argv);
    if (smoke) {
        return run_smoke_test(smoke_path);
    }
    App app;
    if (!app.gamepad.available()) {
        std::fprintf(stderr, "bluenes-gui: gamepad unavailable: %s "
                             "(keyboard input still works)\n",
                     app.gamepad.last_error().c_str());
        set_status(&app, std::string("gamepad unavailable: ") +
                             app.gamepad.last_error() +
                             " (keyboard input still works)");
    }
    app.input_view.input = &app.input;
    app.input_view.core = &app.core;
    app.input_view.paused = &app.paused;
    app.input_view.rom_loaded = &app.rom_loaded;
    {
        const std::string root = bluenes::BatteryStore::default_root();
        std::string err;
        bool created = false;
        if (!root.empty()) app.input.config.load(root, &err, &created);
        app.input.arbiter.set_config(app.input.config);
    }

    app.window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(app.window), "BLUENES");
    gtk_window_set_default_size(GTK_WINDOW(app.window), 768, 720);
    g_signal_connect(app.window, "delete-event", G_CALLBACK(on_delete), &app);
    g_signal_connect(app.window, "key-press-event",
                     G_CALLBACK(bluenes::on_key_press), &app.input_view);
    g_signal_connect(app.window, "key-release-event",
                     G_CALLBACK(bluenes::on_key_release), &app.input_view);
    g_signal_connect(app.window, "focus-out-event",
                     G_CALLBACK(bluenes::on_focus_out), &app.input_view);

    GtkWidget* vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_container_add(GTK_CONTAINER(app.window), vbox);

    GtkWidget* menubar = gtk_menu_bar_new();
    GtkWidget* file_item = gtk_menu_item_new_with_label("File");
    GtkWidget* file_menu = gtk_menu_new();
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(file_item), file_menu);
    menu_item(file_menu, "Open NES ROM...", G_CALLBACK(on_open), &app);
    menu_item(file_menu, "Reset", G_CALLBACK(on_reset), &app);
    menu_item(file_menu, "Exit", G_CALLBACK(on_file_exit), &app);
    gtk_menu_shell_append(GTK_MENU_SHELL(menubar), file_item);
    GtkWidget* cfg_item = gtk_menu_item_new_with_label("Config");
    GtkWidget* cfg_menu = gtk_menu_new();
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(cfg_item), cfg_menu);
    menu_item(cfg_menu, "Input...", G_CALLBACK(on_config_input), &app);
    gtk_menu_shell_append(GTK_MENU_SHELL(menubar), cfg_item);

    GtkWidget* sys_item = build_system_menu(&app);
    gtk_menu_shell_append(GTK_MENU_SHELL(menubar), sys_item);
    gtk_box_pack_start(GTK_BOX(vbox), menubar, FALSE, FALSE, 0);

    app.canvas = gtk_drawing_area_new();
    gtk_widget_set_hexpand(app.canvas, TRUE);
    gtk_widget_set_vexpand(app.canvas, TRUE);
    g_signal_connect(app.canvas, "draw", G_CALLBACK(on_draw), &app);
    gtk_box_pack_start(GTK_BOX(vbox), app.canvas, TRUE, TRUE, 0);

    app.status = gtk_label_new("no ROM loaded");
    // Open the SDL audio sink once, independently of the gamepad path.
    // A failure here is surfaced but gameplay continues silently.
    if (!app.audio_sink.open()) {
        std::fprintf(stderr,
                     "bluenes-gui: audio sink unavailable: %s\n",
                     app.audio_sink.last_error());
    }
    gtk_label_set_xalign(GTK_LABEL(app.status), 0.0f);
    gtk_box_pack_start(GTK_BOX(vbox), app.status, FALSE, FALSE, 4);

    g_timeout_add(4, on_tick, &app);
    gtk_widget_show_all(app.window);
    gtk_main();
    return 0;
}
