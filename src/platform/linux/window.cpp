// Platform shell: one GTK 3 window whose drawing area is painted by
// `gfx`, the GLib main loop, mouse/keyboard input, the tray item and
// desktop notifications. Mouse input goes through `shell::Pointer`,
// whose `Act`s are handed to `Hooks`. Knows nothing about the mouse or
// the app's state.
//
//   GtkWindow (close = hide, focus-out = focus lost, keys -> keymap)
//     ├─ GtkHeaderBar: title bar in the theme's colours (CSS)
//     └─ GtkDrawingArea: draw -> Hooks::draw, pointer -> Pointer
//   tray (AppIndicator) · bus (portal theme, notifications)
//   GLib main context: post() = invoke, set_timer() = timeout source
//
// Debug aid: with `WHISKER_SNAPSHOT=/path/frame.png` the whole window
// is written to that PNG after each frame (screenshots where the
// compositor allows none).
#include <gtk/gtk.h>

#include <cmath>
#include <cstdlib>
#include <unordered_map>
#include <unordered_set>

#include "i18n.hpp"
#include "whisker.hpp"
#include "platform/linux/internal.hpp"
#include "platform/platform.hpp"
#include "shell.hpp"

namespace platform::window {

using ::shell::FileAsk;
using ::shell::Hooks;
using ::shell::KeyEvent;
using ::shell::Mods;
using ::shell::Phase;
using ::shell::Pointer;
using ::tray::Level;
using ::tray::TrayAction;

namespace {

#ifndef NDEBUG
// Writes every frame to this PNG when set (debug screenshots).
constexpr const char* SNAPSHOT_VAR = "WHISKER_SNAPSHOT";
#endif
constexpr unsigned char ICON_BYTES[] = {
#embed "assets/icon.ico"
};
// Primary (left) mouse button in GDK numbering.
constexpr guint BUTTON_PRIMARY = 1;
constexpr const char* HAND_CURSOR = "pointer";

struct Shell {
    ::platform::gfx::Gfx gfx;
    Hooks hooks;
    Pointer pointer;
    // Keys held now, to flag auto-repeat (GDK 3 has no repeat bit).
    std::unordered_set<uint16_t> held;
    // The hand cursor is shown.
    bool hand = false;
};

// GTK objects of the window, kept alive for the process.
struct Ui {
    GtkWidget* window;
    GtkWidget* area;
    GtkCssProvider* css;
    std::unordered_map<size_t, guint> timers;
};

// Debug snapshot progress: one at a time, and not while it draws.
enum class Snap {
    Idle,
    Queued,
    Drawing,
};

enum class Edge {
    Down,
    Up,
};

// Rust `thread_local! { RefCell<Option<..>> }`: one value on the UI
// thread, borrowed by one caller at a time (`try_borrow_mut`).
template <class T>
struct Cell {
    std::optional<T> value;
    bool borrowed = false;
};

thread_local Cell<Shell> SHELL;
thread_local Cell<Ui> UI;
#ifndef NDEBUG
thread_local Snap SNAP = Snap::Idle;
#endif

// Runs `f` on the value unless it is missing or already borrowed; the
// result is wrapped like Rust's `Option<R>` (`bool` for no result).
template <class T, class F>
auto with(Cell<T>& cell, F f) {
    using R = std::invoke_result_t<F&, T&>;
    if constexpr (std::is_void_v<R>) {
        if (cell.borrowed || !cell.value) {
            return false;
        }
        cell.borrowed = true;
        f(*cell.value);
        cell.borrowed = false;
        return true;
    } else {
        std::optional<R> out;
        if (cell.borrowed || !cell.value) {
            return out;
        }
        cell.borrowed = true;
        out = f(*cell.value);
        cell.borrowed = false;
        return out;
    }
}

template <class F>
auto with_shell(F f) {
    return with(SHELL, f);
}

template <class F>
auto with_ui(F f) {
    return with(UI, f);
}

// One closure handed to `post`.
using Posted = util::Job;

gboolean run_posted(gpointer data) {
    (*static_cast<Posted*>(data))();
    return G_SOURCE_REMOVE;
}

void drop_posted(gpointer data) {
    delete static_cast<Posted*>(data);
}

// Hides the window; the app stays in the tray.
void hide() {
    with_ui([](Ui& u) { gtk_widget_hide(u.window); });
    with_shell([](Shell& s) { s.gfx.release(); });
    if (const auto f = with_shell([](Shell& s) { return s.hooks.hidden; }); f && *f) {
        (*f)();
    }
}

gboolean on_timer(gpointer data) {
    const size_t id = GPOINTER_TO_SIZE(data);
    if (const auto f = with_shell([](Shell& s) { return s.hooks.timer; }); f && *f) {
        (*f)(id);
    }
    return G_SOURCE_CONTINUE;
}

// `#rrggbb` of a colour (alpha dropped).
std::string hex(::gfx::Color c) {
    return util::format("#%06x", c._0 & 0xFF'FFFFu);
}

void on_tray(TrayAction a) {
    if (const auto f = with_shell([](Shell& s) { return s.hooks.tray; }); f && *f) {
        (*f)(a);
    }
}

void on_settings() {
    if (const auto f = with_shell([](Shell& s) { return s.hooks.settings; }); f && *f) {
        (*f)();
    }
}

std::pair<float, float> pos(double x, double y) {
    return {static_cast<float>(x), static_cast<float>(y)};
}

void set_cursor(bool hand) {
    const bool changed = with_shell([&](Shell& s) { return std::exchange(s.hand, hand) != hand; }).value_or(false);
    if (!changed) {
        return;
    }
    with_ui([&](Ui& u) {
        GdkWindow* win = gtk_widget_get_window(u.area);
        if (win == nullptr) {
            return;
        }
        GdkCursor* cursor = hand ? gdk_cursor_new_from_name(gdk_window_get_display(win), HAND_CURSOR) : nullptr;
        gdk_window_set_cursor(win, cursor);
        if (cursor != nullptr) {
            g_object_unref(cursor);
        }
    });
}

void on_move(std::pair<float, float> p) {
    const auto [x, y] = p;
    std::optional<std::tuple<void (*)(::view::Act, size_t, Phase), ::view::Act, size_t>> call;
    bool busy = false;
    with_shell([&](Shell& s) {
        ::shell::Moved m = s.pointer.moved(x, y);
        if (auto* d = std::get_if<::shell::moved::Drag>(&m)) {
            call.emplace(s.hooks.drag, d->_0, d->_1);
        } else if (std::holds_alternative<::shell::moved::Redraw>(m)) {
            invalidate();
        }
        busy = s.pointer.busy();
    });
    set_cursor(busy);
    if (call && std::get<0>(*call)) {
        auto& [f, act, v] = *call;
        f(act, v, Phase::Move);
    }
}

// One wheel click as one notch, positive = away from the user.
void on_wheel(std::pair<float, float> p, GdkScrollDirection dir) {
    const auto [x, y] = p;
    int32_t notches = 0;
    switch (dir) {
    case GDK_SCROLL_UP:
        notches = 1;
        break;
    case GDK_SCROLL_DOWN:
        notches = -1;
        break;
    default:
        return;
    }
    const auto f = with_shell([](Shell& s) { return s.hooks.wheel; });
    if (!f || !*f) {
        return;
    }
    (*f)(x, y, notches);
}

void on_down(std::pair<float, float> p) {
    const auto [x, y] = p;
    // GTK grabs the pointer for the held button: drags keep arriving here.
    const auto call = with_shell([&](Shell& s) {
        using Call = std::tuple<void (*)(::view::Act, size_t, Phase), ::view::Act, size_t>;
        return s.pointer.down(x, y).transform([&](auto av) { return Call(s.hooks.drag, av.first, av.second); });
    });
    if (!call || !*call || !std::get<0>(**call)) {
        return;
    }
    auto& [f, act, v] = **call;
    f(act, v, Phase::Move);
}

void on_up(std::pair<float, float> p) {
    const auto [x, y] = p;
    std::optional<std::tuple<void (*)(::view::Act, size_t, Phase), ::view::Act, size_t>> drag_call;
    std::optional<std::pair<void (*)(::view::Act), ::view::Act>> click;
    with_shell([&](Shell& s) {
        ::shell::Released r = s.pointer.up(x, y);
        if (auto* d = std::get_if<::shell::released::Drag>(&r)) {
            drag_call.emplace(s.hooks.drag, d->_0, d->_1);
        } else if (auto* c = std::get_if<::shell::released::Click>(&r)) {
            click.emplace(s.hooks.act, c->_0);
        }
    });
    if (drag_call && std::get<0>(*drag_call)) {
        auto& [f, act, v] = *drag_call;
        f(act, v, Phase::Done);
    }
    if (click && click->first) {
        click->first(click->second);
    }
}

gboolean on_key(GdkEventKey* e, Edge edge) {
    const uint16_t code = e->hardware_keycode;
    const auto mapped = keymap::vk_of(code);
    if (!mapped) {
        return FALSE;
    }
    const auto [vk, extended] = *mapped;
    const bool down = edge == Edge::Down;
    // A press of a key already held is auto-repeat.
    const bool repeat = with_shell([&](Shell& s) {
                            if (down) {
                                return !s.held.insert(code).second;
                            }
                            s.held.erase(code);
                            return false;
                        }).value_or(false);
    const auto f = with_shell([](Shell& s) { return s.hooks.key; });
    if (!f || !*f) {
        return FALSE;
    }
    if ((*f)(KeyEvent{.vk = vk, .down = down, .extended = extended, .repeat = repeat})) {
        return TRUE;
    }
    return FALSE;
}

void render(cairo_t* cr, float w, float h) {
    with_shell([&](Shell& s) {
        s.gfx.begin(cr, w, h);
        if (s.hooks.draw) {
            auto hits = s.hooks.draw(s.gfx, s.pointer.hot());
            s.pointer.set_hits(std::move(hits));
        }
        s.gfx.end();
    });
}

#ifndef NDEBUG
// Debug builds only: release never writes window images.
bool snapshot_wanted() {
    return std::getenv(SNAPSHOT_VAR) != nullptr;
}

// Draws the whole window into an image at device resolution and saves
// it to `WHISKER_SNAPSHOT` as PNG.
void snapshot() {
    SNAP = Snap::Drawing;
    const char* path = std::getenv(SNAPSHOT_VAR);
    with_ui([&](Ui& u) {
        const int w = gtk_widget_get_allocated_width(u.window);
        const int h = gtk_widget_get_allocated_height(u.window);
        const int scale = gtk_widget_get_scale_factor(u.window);
        cairo_surface_t* image = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w * scale, h * scale);
        if (cairo_surface_status(image) != CAIRO_STATUS_SUCCESS) {
            cairo_surface_destroy(image);
            return;
        }
        cairo_surface_set_device_scale(image, scale, scale);
        cairo_t* icr = cairo_create(image);
        if (cairo_status(icr) == CAIRO_STATUS_SUCCESS) {
            gtk_widget_draw(u.window, icr);
        }
        cairo_destroy(icr);
        if (path != nullptr) {
            cairo_surface_write_to_png(image, path);
        }
        cairo_surface_destroy(image);
    });
    SNAP = Snap::Idle;
}

gboolean on_snapshot(gpointer) {
    snapshot();
    return G_SOURCE_REMOVE;
}
#endif

gboolean on_draw(GtkWidget* area, cairo_t* cr, gpointer) {
    render(cr, static_cast<float>(gtk_widget_get_allocated_width(area)), static_cast<float>(gtk_widget_get_allocated_height(area)));
#ifndef NDEBUG
    if (!snapshot_wanted() || SNAP != Snap::Idle) {
        return TRUE;
    }
    // Once the frame is shown, draw the whole window (title bar too).
    SNAP = Snap::Queued;
    g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, on_snapshot, nullptr, nullptr);
#endif
    return TRUE;
}

gboolean on_delete(GtkWidget*, GdkEvent*, gpointer) {
    hide();
    return TRUE;
}

gboolean on_focus_out(GtkWidget*, GdkEventFocus*, gpointer) {
    with_shell([](Shell& s) { s.held.clear(); });
    if (const auto f = with_shell([](Shell& s) { return s.hooks.focus_lost; }); f && *f) {
        (*f)();
    }
    return FALSE;
}

gboolean on_key_press(GtkWidget*, GdkEventKey* e, gpointer) {
    return on_key(e, Edge::Down);
}

gboolean on_key_release(GtkWidget*, GdkEventKey* e, gpointer) {
    return on_key(e, Edge::Up);
}

gboolean on_motion(GtkWidget*, GdkEventMotion* e, gpointer) {
    on_move(pos(e->x, e->y));
    return TRUE;
}

gboolean on_press(GtkWidget*, GdkEventButton* e, gpointer) {
    // Double-click events repeat a press already delivered.
    if (e->button != BUTTON_PRIMARY || e->type != GDK_BUTTON_PRESS) {
        return TRUE;
    }
    const auto p = pos(e->x, e->y);

    // The empty part of the title bar moves the window.
    if (!with_shell([&](Shell& s) { return s.pointer.caption_at(p.first, p.second); }).value_or(false)) {
        on_down(p);
        return TRUE;
    }
    const int x = util::to_int<int32_t>(e->x_root);
    const int y = util::to_int<int32_t>(e->y_root);
    with_ui([&](Ui& u) { gtk_window_begin_move_drag(GTK_WINDOW(u.window), static_cast<gint>(e->button), x, y, e->time); });
    return TRUE;
}

gboolean on_release(GtkWidget*, GdkEventButton* e, gpointer) {
    if (e->button == BUTTON_PRIMARY) {
        on_up(pos(e->x, e->y));
    }
    return TRUE;
}

gboolean on_scroll(GtkWidget*, GdkEventScroll* e, gpointer) {
    on_wheel(pos(e->x, e->y), e->direction);
    return TRUE;
}

gboolean on_leave(GtkWidget*, GdkEventCrossing*, gpointer) {
    with_shell([](Shell& s) { s.pointer.leave(); });
    set_cursor(false);
    invalidate();
    return FALSE;
}

// Window and drawing-area signals into the shell.
void connect(GtkWidget* window, GtkWidget* area) {
    g_signal_connect(window, "delete-event", G_CALLBACK(on_delete), nullptr);
    g_signal_connect(window, "focus-out-event", G_CALLBACK(on_focus_out), nullptr);
    g_signal_connect(window, "key-press-event", G_CALLBACK(on_key_press), nullptr);
    g_signal_connect(window, "key-release-event", G_CALLBACK(on_key_release), nullptr);

    g_signal_connect(area, "draw", G_CALLBACK(on_draw), nullptr);
    g_signal_connect(area, "motion-notify-event", G_CALLBACK(on_motion), nullptr);
    g_signal_connect(area, "button-press-event", G_CALLBACK(on_press), nullptr);
    g_signal_connect(area, "button-release-event", G_CALLBACK(on_release), nullptr);
    g_signal_connect(area, "scroll-event", G_CALLBACK(on_scroll), nullptr);
    g_signal_connect(area, "leave-notify-event", G_CALLBACK(on_leave), nullptr);
}

void on_theme_name(GObject*, GParamSpec*, gpointer) {
    on_settings();
}

// Calls `Hooks::settings` when the desktop switches light/dark: the
// portal's colour scheme or the GTK theme.
void watch_theme() {
    bus::watch_scheme(on_settings);
    if (GtkSettings* s = gtk_settings_get_default()) {
        g_signal_connect(s, "notify::gtk-theme-name", G_CALLBACK(on_theme_name), nullptr);
    }
}

void on_notification_click() {
    on_tray(TrayAction{::tray::tray_action::Open{}});
}

// The GTK (or desktop portal) file chooser; `None` if it was cancelled.
std::optional<std::filesystem::path> file_dialog(FileAsk ask, const std::string& title, const std::string& name, const std::string& ext) {
    const auto window = with_ui([](Ui& u) { return u.window; });
    if (!window) {
        return std::nullopt;
    }
    GtkFileChooserAction action = GTK_FILE_CHOOSER_ACTION_OPEN;
    switch (ask) {
    case FileAsk::Open:
        action = GTK_FILE_CHOOSER_ACTION_OPEN;
        break;
    case FileAsk::Save:
        action = GTK_FILE_CHOOSER_ACTION_SAVE;
        break;
    }
    GtkFileChooserNative* dialog = gtk_file_chooser_native_new(title.c_str(), GTK_WINDOW(*window), action, nullptr, nullptr);
    GtkFileChooser* chooser = GTK_FILE_CHOOSER(dialog);
    GtkFileFilter* filter = gtk_file_filter_new();
    const std::string pattern = "*." + ext;
    const std::string filter_name = std::string(APP_NAME) + " (*." + ext + ")";
    gtk_file_filter_add_pattern(filter, pattern.c_str());
    gtk_file_filter_set_name(filter, filter_name.c_str());
    gtk_file_chooser_add_filter(chooser, filter);
    if (ask == FileAsk::Save) {
        gtk_file_chooser_set_do_overwrite_confirmation(chooser, TRUE);
        gtk_file_chooser_set_current_name(chooser, name.c_str());
    }

    const bool chosen = gtk_native_dialog_run(GTK_NATIVE_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT;
    gchar* file = gtk_file_chooser_get_filename(chooser);
    std::optional<std::filesystem::path> path;
    if (file != nullptr && chosen) {
        path = std::filesystem::path(file);
    }
    g_free(file);
    gtk_native_dialog_destroy(GTK_NATIVE_DIALOG(dialog));
    g_object_unref(dialog);
    return path;
}

// One `ask_file` request, waiting for the main loop's idle turn.
struct FileRequest {
    FileAsk ask;
    std::string title;
    std::string name;
    std::string ext;
    util::MoveFn<void(std::optional<std::filesystem::path>)> done;
};

gboolean run_file_request(gpointer data) {
    auto* r = static_cast<FileRequest*>(data);
    r->done(file_dialog(r->ask, r->title, r->name, r->ext));
    return G_SOURCE_REMOVE;
}

void drop_file_request(gpointer data) {
    delete static_cast<FileRequest*>(data);
}

} // namespace

void post(util::Job f) {
    g_main_context_invoke_full(nullptr, G_PRIORITY_DEFAULT_IDLE, run_posted, new Posted(std::move(f)), drop_posted);
}

void invalidate() {
    with_ui([](Ui& u) { gtk_widget_queue_draw(u.area); });
}

void show() {
    with_ui([](Ui& u) {
        gtk_widget_show_all(u.window);
        gtk_window_present(GTK_WINDOW(u.window));
    });
}

bool is_active() {
    return with_ui([](Ui& u) { return gtk_window_is_active(GTK_WINDOW(u.window)) != FALSE; }).value_or(false);
}

void minimize() {
    with_ui([](Ui& u) { gtk_window_iconify(GTK_WINDOW(u.window)); });
}

void close() {
    hide();
}

void quit() {
    tray::remove();
    with_ui([](Ui& u) {
        for (const auto& [id, t] : u.timers) {
            g_source_remove(t);
        }
        u.timers.clear();
        gtk_widget_hide(u.window);
    });
    if (gtk_main_level() > 0) {
        gtk_main_quit();
    }
}

void set_timer(size_t id, uint32_t ms) {
    kill_timer(id);
    const guint source = g_timeout_add_full(G_PRIORITY_DEFAULT, ms, on_timer, GSIZE_TO_POINTER(id), nullptr);
    with_ui([&](Ui& u) { u.timers[id] = source; });
}

void kill_timer(size_t id) {
    const auto t = with_ui([&](Ui& u) -> std::optional<guint> {
        const auto it = u.timers.find(id);
        if (it == u.timers.end()) {
            return std::nullopt;
        }
        const guint source = it->second;
        u.timers.erase(it);
        return source;
    });
    if (t && *t) {
        g_source_remove(**t);
    }
}

void set_title_colors(TitleColors c) {
    const std::string bg = hex(c.bg), text = hex(c.text), border = hex(c.border);
    const std::string css = "headerbar { background: " + bg + "; color: " + text + "; border-color: " + border +
                            "; box-shadow: none; }\n"
                            "headerbar .title, headerbar button { color: " +
                            text + "; }";
    if (GtkSettings* s = gtk_settings_get_default()) {
        g_object_set(s, "gtk-application-prefer-dark-theme", c.shade == Shade::Dark ? TRUE : FALSE, nullptr);
    }
    with_ui([&](Ui& u) { gtk_css_provider_load_from_data(u.css, css.data(), static_cast<gssize>(css.size()), nullptr); });
}

Mods modifiers() {
    guint state = 0;
    if (GdkDisplay* d = gdk_display_get_default()) {
        if (GdkKeymap* k = gdk_keymap_get_for_display(d)) {
            // `from_bits_truncate`: only the known modifier bits.
            state = gdk_keymap_get_modifier_state(k) & GDK_MODIFIER_MASK;
        }
    }
    const auto on = [&](guint m) { return (state & m) != 0; };
    return Mods{.ctrl = on(GDK_CONTROL_MASK), .shift = on(GDK_SHIFT_MASK), .alt = on(GDK_MOD1_MASK), .win = on(GDK_SUPER_MASK | GDK_MOD4_MASK)};
}

bool set_clipboard(std::string_view text) {
    GtkClipboard* clip = gtk_clipboard_get(GDK_SELECTION_CLIPBOARD);
    gtk_clipboard_set_text(clip, text.data(), static_cast<gint>(text.size()));
    gtk_clipboard_store(clip);
    return true;
}

std::optional<std::string> clipboard_text(size_t limit) {
    gchar* raw = gtk_clipboard_wait_for_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD));
    if (raw == nullptr) {
        return std::nullopt;
    }
    const std::string_view text(raw);

    // The first `limit` characters (GTK hands out UTF-8).
    size_t end = 0;
    for (size_t n = 0; n < limit && end < text.size(); n++) {
        utf8::next(text, end);
    }
    std::string out(text.substr(0, end));
    g_free(raw);
    return out;
}

void set_tray(Level level, std::string_view tip) {
    tray::update(level, tip);
}

void set_tray_profiles(std::span<const std::string> names, size_t active) {
    tray::set_profiles(names, active);
}

void ask_file(FileAsk ask, std::string_view title, std::string_view name, std::string_view ext,
              util::MoveFn<void(std::optional<std::filesystem::path>)> done) {
    auto* r = new FileRequest{.ask = ask, .title = std::string(title), .name = std::string(name), .ext = std::string(ext), .done = std::move(done)};
    g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, run_file_request, r, drop_file_request);
}

void notify(std::string_view title, std::string_view text) {
    bus::notify(title, text, ::i18n::tr(::i18n::T::TrayOpen));
}

GdkPixbuf* app_icon() {
    GdkPixbufLoader* loader = gdk_pixbuf_loader_new();
    GdkPixbuf* icon = nullptr;
    if (gdk_pixbuf_loader_write(loader, ICON_BYTES, sizeof ICON_BYTES, nullptr) && gdk_pixbuf_loader_close(loader, nullptr)) {
        icon = gdk_pixbuf_loader_get_pixbuf(loader);
        if (icon != nullptr) {
            g_object_ref(icon);
        }
    }
    g_object_unref(loader);
    return icon;
}

bool create(std::string_view title, float w, float h, Hooks hooks) {
    const std::string app_id(APP_ID);
    const std::string app_name(APP_NAME);
    const std::string c_title(title);
    g_set_prgname(app_id.c_str());
    g_set_application_name(app_name.c_str());
    if (!sys::init_gtk()) {
        return false;
    }

    GtkWidget* window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    // The app draws its own title bar.
    gtk_window_set_decorated(GTK_WINDOW(window), FALSE);
    gtk_window_set_title(GTK_WINDOW(window), c_title.c_str());
    gtk_window_set_resizable(GTK_WINDOW(window), FALSE);
    gtk_window_set_position(GTK_WINDOW(window), GTK_WIN_POS_CENTER);
    if (GdkPixbuf* icon = app_icon()) {
        gtk_window_set_icon(GTK_WINDOW(window), icon);
        g_object_unref(icon);
    }

    GtkWidget* area = gtk_drawing_area_new();
    gtk_widget_set_size_request(area, util::to_int<int32_t>(std::round(w)), util::to_int<int32_t>(std::round(h)));
    gtk_widget_add_events(area, GDK_POINTER_MOTION_MASK | GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_SCROLL_MASK | GDK_LEAVE_NOTIFY_MASK);
    gtk_container_add(GTK_CONTAINER(window), area);
    connect(window, area);

    GtkCssProvider* css = gtk_css_provider_new();
    if (GdkScreen* screen = gdk_screen_get_default()) {
        gtk_style_context_add_provider_for_screen(screen, GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    }

    SHELL.value.emplace(Shell{.gfx = ::platform::gfx::Gfx::new_(), .hooks = hooks, .pointer = Pointer{}, .held = {}, .hand = false});
    UI.value.emplace(Ui{.window = window, .area = area, .css = css, .timers = {}});
    tray::add(on_tray);
    bus::watch_clicks(on_notification_click);
    watch_theme();
    return true;
}

void run() {
    gtk_main();
}

} // namespace platform::window

#ifdef WHISKER_TESTS
#include <array>
#include <atomic>
#include <thread>

#include "test.hpp"

TEST_CASE("posts_run_once_in_order_on_the_ui_thread") {
    // As `sys::init_gtk`: the UI thread owns the default context.
    GMainContext* ui = g_main_context_default();
    CHECK(g_main_context_acquire(ui));
    constexpr size_t THREADS = 4;
    constexpr size_t JOBS = 2000;
    const auto me = std::this_thread::get_id();
    std::atomic<size_t> ran{0};
    std::atomic<size_t> elsewhere{0};
    // Next job number per producer; touched by jobs only.
    std::array<size_t, THREADS> next{};
    bool ordered = true;

    std::vector<std::thread> producers;
    for (size_t t = 0; t < THREADS; t++) {
        producers.emplace_back([&, t] {
            for (size_t i = 0; i < JOBS; i++) {
                platform::window::post([&, t, i] {
                    if (std::this_thread::get_id() != me) {
                        elsewhere++;
                    }
                    ordered = ordered && next[t] == i;
                    next[t] = i + 1;
                    ran++;
                });
            }
        });
    }
    // Drain like the main loop, bounded so a lost job fails, not hangs.
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (ran.load() < THREADS * JOBS && std::chrono::steady_clock::now() < limit) {
        if (!g_main_context_iteration(ui, FALSE)) {
            std::this_thread::yield();
        }
    }
    for (std::thread& p : producers) {
        p.join();
    }
    g_main_context_release(ui);

    CHECK_EQ(ran.load(), THREADS * JOBS);
    CHECK_EQ(elsewhere.load(), size_t{0});
    CHECK(ordered);
}

#endif
