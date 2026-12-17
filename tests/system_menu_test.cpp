#include <gtk/gtk.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#define main gui_main_disabled
#include "../src/gui_main.cpp"
#undef main

namespace {

int failures = 0;
void check(bool cond, const std::string& msg) {
    if (!cond) { std::cerr << "FAIL: " << msg << "\n"; ++failures; }
}

std::vector<std::uint8_t> make_nrom() {
    std::vector<std::uint8_t> img;
    img.reserve(16 + 32 * 1024 + 8 * 1024);
    img.push_back('N'); img.push_back('E'); img.push_back('S'); img.push_back(0x1A);
    img.push_back(2); img.push_back(1);
    img.push_back(0x00); img.push_back(0x00);
    for (int i = 0; i < 8; ++i) img.push_back(0);
    std::vector<std::uint8_t> prg(32 * 1024, 0xEA);
    prg[0]=0xA9; prg[1]=0xFF;
    prg[2]=0xE6; prg[3]=0x10;
    prg[4]=0x4C; prg[5]=0x02; prg[6]=0x80;
    prg[0x7FFC]=0x00; prg[0x7FFD]=0x80;
    img.insert(img.end(), prg.begin(), prg.end());
    for (int i = 0; i < 8 * 1024; ++i) img.push_back(0);
    return img;
}

std::string tmp_home() {
    std::string tmpl = "/tmp/bluenes_sysmenu_XXXXXX";
    std::vector<char> b(tmpl.begin(), tmpl.end()); b.push_back('\0');
    char* d = ::mkdtemp(b.data());
    return d ? std::string(d) : std::string();
}

void write_file(const std::string& p, const std::vector<std::uint8_t>& v) {
    std::FILE* f = std::fopen(p.c_str(), "wb");
    if (f) { std::fwrite(v.data(), 1, v.size(), f); std::fclose(f); }
}

GtkWidget* find_item(GtkWidget* menu, const char* label) {
    GList* kids = gtk_container_get_children(GTK_CONTAINER(menu));
    GtkWidget* found = nullptr;
    for (GList* l = kids; l; l = l->next) {
        if (!GTK_IS_MENU_ITEM(l->data)) continue;
        const char* lbl = gtk_menu_item_get_label(GTK_MENU_ITEM(l->data));
        if (lbl && std::strcmp(lbl, label) == 0) { found = GTK_WIDGET(l->data); break; }
        GtkWidget* sub = gtk_menu_item_get_submenu(GTK_MENU_ITEM(l->data));
        if (sub) { GtkWidget* d = find_item(sub, label); if (d) { found = d; break; } }
    }
    g_list_free(kids);
    return found;
}

void build_menu(App* app, GtkWidget*& menubar) {
    menubar = gtk_menu_bar_new();
    GtkWidget* file_item = gtk_menu_item_new_with_label("File");
    GtkWidget* file_menu = gtk_menu_new();
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(file_item), file_menu);
    menu_item(file_menu, "Reset", G_CALLBACK(on_reset), app);
    menu_item(file_menu, "Exit", G_CALLBACK(on_file_exit), app);
    gtk_menu_shell_append(GTK_MENU_SHELL(menubar), file_item);
    gtk_menu_shell_append(GTK_MENU_SHELL(menubar), build_system_menu(app));
}

}  // namespace

int main(int argc, char** argv) {
    if (!gtk_init_check(&argc, &argv)) {
        std::cerr << "system_menu_test: no display\n";
        return 77;
    }
    const std::string home = tmp_home();
    ::setenv("HOME", home.c_str(), 1);
    const std::string romdir = home + "/roms";
    ::mkdir(romdir.c_str(), 0755);
    const std::string rom = romdir + "/nrom.nes";
    write_file(rom, make_nrom());

    // Stack App; widgets live in this same frame until the end of main.
    App app;
    app.window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_default_size(GTK_WINDOW(app.window), 320, 260);
    // Owned by the window; the harness creates every widget it references
    // and lets GTK destroy them at window teardown. `app` stays alive until
    // after gtk_widget_destroy, so no callback can see a dead App.
    GtkWidget* vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_container_add(GTK_CONTAINER(app.window), vbox);

    // The production Load callback calls gtk_widget_queue_draw(app->canvas);
    // give the harness App a real canvas so that call is valid.
    app.canvas = gtk_drawing_area_new();
    gtk_widget_set_size_request(app.canvas, 256, 240);
    gtk_box_pack_start(GTK_BOX(vbox), app.canvas, TRUE, TRUE, 0);

    GtkWidget* menubar = nullptr;
    build_menu(&app, menubar);
    gtk_box_pack_start(GTK_BOX(vbox), menubar, FALSE, FALSE, 0);

    app.status = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(app.status), 0.0f);
    gtk_box_pack_start(GTK_BOX(vbox), app.status, FALSE, FALSE, 4);

    // Realize the widgets so callbacks that inspect/redraw them work (the
    // queue_draw in the Load callback is a no-op on unrealized widgets but
    // we want the canvas real, and the window shown for gtk_window_is_active
    // to have any meaning if later tests depend on it).
    gtk_widget_show_all(app.window);

    GtkWidget* save_item = find_item(menubar, "Save State");
    GtkWidget* load_item = find_item(menubar, "Load State");
    check(save_item && load_item, "Save/Load menu items exist");

    // No-ROM action safe.
    on_system_save(nullptr, &app);
    check(std::string(gtk_label_get_text(GTK_LABEL(app.status))).find("no ROM") != std::string::npos,
          "save with no ROM reports safe status");
    on_system_load(nullptr, &app);
    check(std::string(gtk_label_get_text(GTK_LABEL(app.status))).find("no ROM") != std::string::npos,
          "load with no ROM reports safe status");

    // Load synthetic ROM and default slot check.
    std::string lerr;
    check(app.core.load_rom_file(rom, &lerr), "load synthetic NROM");
    app.core.reset();
    app.rom_loaded = true;
    check(app.state_slot == 1, "default slot is 1");

    // Slot radio exclusivity via real toggled signals.
    GtkWidget* r1 = find_item(menubar, "Slot 1");
    GtkWidget* r2 = find_item(menubar, "Slot 2");
    GtkWidget* r3 = find_item(menubar, "Slot 3");
    GtkWidget* r4 = find_item(menubar, "Slot 4");
    check(r1 && r2 && r3 && r4, "four slot radios exist");
    check(gtk_check_menu_item_get_active(GTK_CHECK_MENU_ITEM(r1)), "slot 1 active by default");
    gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(r2), TRUE);
    check(app.state_slot == 2, "slot 2 active sets slot 2");
    check(!gtk_check_menu_item_get_active(GTK_CHECK_MENU_ITEM(r1)), "slot 1 deactivated (exclusive)");
    gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(r4), TRUE);
    check(app.state_slot == 4, "slot 4 active sets slot 4");
    gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(r1), TRUE);
    check(app.state_slot == 1, "back to slot 1");

    // Save at a nontrivial point, advance, load, compare via public Core.
    app.core.run_cpu_cycles(25000);
    const std::uint64_t cyc_at_save = app.core.cpu_cycles();
    const std::uint8_t ram_at_save = app.core.bus().read(0x0010);
    on_system_save(nullptr, &app);
    check(std::string(gtk_label_get_text(GTK_LABEL(app.status))).find("saved") != std::string::npos,
          "save status reports success");
    app.core.run_cpu_cycles(15000);
    check(app.core.cpu_cycles() > cyc_at_save, "cycles advanced after save");
    on_system_load(nullptr, &app);
    check(std::string(gtk_label_get_text(GTK_LABEL(app.status))).find("loaded") != std::string::npos,
          "load status reports success");
    check(app.core.cpu_cycles() <= cyc_at_save + 1000 &&
          app.core.cpu_cycles() >= cyc_at_save - 1000,
          "loaded cycles back near save point");
    check(app.core.bus().read(0x0010) == ram_at_save, "loaded RAM $10 matches save point");

    // No unintended slot files.
    const std::string root = std::string(home) + "/.local/share/HodgkinsStudios/BLUENES";
    struct stat st;
    check(stat(bluenes::save_state_path(root, app.core.state_rom_key(), 1).c_str(), &st) == 0,
          "slot 1 file exists");
    check(stat(bluenes::save_state_path(root, app.core.state_rom_key(), 2).c_str(), &st) != 0,
          "slot 2 untouched");
    check(stat(bluenes::save_state_path(root, app.core.state_rom_key(), 3).c_str(), &st) != 0,
          "slot 3 untouched");
    check(stat(bluenes::save_state_path(root, app.core.state_rom_key(), 4).c_str(), &st) != 0,
          "slot 4 untouched");

    // Destroy GTK widgets while `app` is still alive; callbacks that fire
    // during teardown still see a valid App. Removing the top-level window
    // destroys the vbox, canvas, menubar, radios, and status label.
    if (app.window) {
        gtk_widget_destroy(app.window);
        app.window = nullptr;
        app.canvas = nullptr;
        app.status = nullptr;
    }
    std::string cmd = "rm -rf '" + home + "'";
    (void)std::system(cmd.c_str());
    if (failures != 0) { std::cerr << "system_menu_test: " << failures << " failure(s)\n"; return 1; }
    std::cout << "system_menu_test: PASS\n";
    return 0;
}