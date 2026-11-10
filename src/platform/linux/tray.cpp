// Tray icon through AppIndicator (StatusNotifierItem on D-Bus), showing
// the battery glyph of `crate::tray`. The library is loaded at run time:
// without it (or without a tray host) the app runs window-only.
//
//   libayatana-appindicator3.so.1 (or libappindicator3.so.1)
//     icon  = $XDG_RUNTIME_DIR/whisker-tray/whisker-<level>.png (theme path + name)
//     menu  = Open / About / — / Quit (any click opens it; middle click = Open)
//     title = tooltip text (hosts show it where they have no tooltip)
#include <dlfcn.h>
#include <gtk/gtk.h>

#include <array>
#include <cstring>

#include "i18n.hpp"
#include "main.hpp"
#include "platform/linux/internal.hpp"

namespace platform::tray {

namespace fs = std::filesystem;
using ::i18n::T;
using ::i18n::tr;
using ::tray::ICON_SIZE;
using ::tray::Level;
using ::tray::TrayAction;

namespace {

constexpr std::array<const char*, 2> LIBRARIES = {"libayatana-appindicator3.so.1", "libappindicator3.so.1"};
constexpr const char* INDICATOR_ID = "whisker";
constexpr std::string_view ICON_DIR = "whisker-tray";
// `APP_INDICATOR_CATEGORY_APPLICATION_STATUS`.
constexpr int CATEGORY_STATUS = 0;
// `AppIndicatorStatus`: hidden / shown.
constexpr int STATUS_PASSIVE = 0;
constexpr int STATUS_ACTIVE = 1;
constexpr size_t BYTES_PER_PIXEL = 4;

using NewFn = void* (*)(const char*, const char*, int);
using SetIntFn = void (*)(void*, int);
using SetPtrFn = void (*)(void*, void*);
using SetStrFn = void (*)(void*, const char*);
using SetIconFn = void (*)(void*, const char*, const char*);

// The few `app_indicator_*` calls used, resolved from the library.
struct Api {
    NewFn new_;
    SetIntFn set_status;
    SetPtrFn set_menu;
    SetPtrFn set_secondary;
    SetIconFn set_icon_full;
    SetStrFn set_theme_path;
    SetStrFn set_title;
};

struct Item {
    Api api;
    // `AppIndicator*`, a GObject kept for the whole process.
    void* indicator;
    // Owned reference (the menu holds its items).
    GtkWidget* menu;
    void (*on)(TrayAction);
    // Icon name shown now; a new level gets a new name (hosts cache by name).
    std::optional<std::string> shown;
};

thread_local std::optional<Item> ITEM;

// Resolves `name` in `lib` as a function pointer of type `F`; `F` must be
// the C signature of the symbol.
template <class F>
bool symbol(void* lib, const char* name, F& out) {
    void* p = ::dlsym(lib, name);
    if (p == nullptr) {
        return false;
    }
    out = reinterpret_cast<F>(p);
    return true;
}

std::optional<Api> load() {
    // Plain dlopen of a system library; never closed.
    void* lib = nullptr;
    for (const char* n : LIBRARIES) {
        lib = ::dlopen(n, RTLD_LAZY | RTLD_LOCAL);
        if (lib != nullptr) {
            break;
        }
    }
    if (lib == nullptr) {
        return std::nullopt;
    }
    // The types match the AppIndicator 0.1 C API.
    Api a{};
    const bool ok = symbol(lib, "app_indicator_new", a.new_) && symbol(lib, "app_indicator_set_status", a.set_status) &&
                    symbol(lib, "app_indicator_set_menu", a.set_menu) && symbol(lib, "app_indicator_set_secondary_activate_target", a.set_secondary) &&
                    symbol(lib, "app_indicator_set_icon_full", a.set_icon_full) && symbol(lib, "app_indicator_set_icon_theme_path", a.set_theme_path) &&
                    symbol(lib, "app_indicator_set_title", a.set_title);
    if (!ok) {
        return std::nullopt;
    }
    return a;
}

// Calls the hook outside the borrow, so it may update the item.
void fire(TrayAction a) {
    if (!ITEM) {
        return;
    }
    const auto on = ITEM->on;
    on(a);
}

void on_activate(GtkMenuItem*, gpointer action) {
    fire(static_cast<TrayAction>(GPOINTER_TO_INT(action)));
}

GtkWidget* menu_item(GtkWidget* menu, std::string_view title, TrayAction action) {
    const std::string label(title);
    GtkWidget* item = gtk_menu_item_new_with_label(label.c_str());
    g_signal_connect(item, "activate", G_CALLBACK(on_activate), GINT_TO_POINTER(static_cast<int>(action)));
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
    return item;
}

std::optional<fs::path> icon_dir() {
    const auto runtime = sys::runtime_dir();
    if (!runtime) {
        return std::nullopt;
    }
    const fs::path dir = *runtime / ICON_DIR;
    std::error_code e;
    fs::create_directories(dir, e);
    if (e) {
        return std::nullopt;
    }
    return dir;
}

// `whisker-off`, `whisker-57`, `whisker-57c` (charging).
std::string icon_name(Level level) {
    const auto* b = std::get_if<::tray::level::Battery>(&level);
    if (b == nullptr) {
        return "whisker-off";
    }
    if (b->charging) {
        return util::format("whisker-%uc", static_cast<unsigned>(b->pct));
    }
    return util::format("whisker-%u", static_cast<unsigned>(b->pct));
}

// Writes the glyph as `<name>.png` into the icon folder (once per name).
bool write_icon(Level level, std::string_view name) {
    const auto dir = icon_dir();
    if (!dir) {
        return false;
    }
    const fs::path path = *dir / (std::string(name) + ".png");
    std::error_code e;
    if (fs::is_regular_file(path, e)) {
        return true;
    }
    // 0xAARRGGBB in native order is Cairo's ARGB32 (alpha is 0 or 255,
    // so premultiplied is the same).
    std::vector<uint32_t> px = ::tray::glyph(level);
    const int side = static_cast<int>(ICON_SIZE);
    const int stride = static_cast<int>(ICON_SIZE * BYTES_PER_PIXEL);
    // Rust `create_for_data` refuses a buffer too small for the image.
    if (px.size() * BYTES_PER_PIXEL < static_cast<size_t>(stride) * ICON_SIZE || stride != cairo_format_stride_for_width(CAIRO_FORMAT_ARGB32, side)) {
        return false;
    }
    cairo_surface_t* surface = cairo_image_surface_create_for_data(reinterpret_cast<unsigned char*>(px.data()), CAIRO_FORMAT_ARGB32, side, side, stride);
    if (cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(surface);
        return false;
    }
    const bool ok = cairo_surface_write_to_png(surface, path.c_str()) == CAIRO_STATUS_SUCCESS;
    cairo_surface_destroy(surface);
    return ok;
}

} // namespace

void add(void (*on)(TrayAction)) {
    auto api = load();
    if (!api) {
        return;
    }
    const auto dir = icon_dir();
    if (!dir) {
        return;
    }
    // Rust `CString::new` refuses an inner NUL.
    const std::string dir_text = utf8::encode(utf8::chars(dir->native()));
    if (dir_text.find('\0') != std::string::npos) {
        return;
    }

    GtkWidget* menu = gtk_menu_new();
    g_object_ref_sink(menu);
    GtkWidget* open = menu_item(menu, tr(T::TrayOpen), TrayAction::Open);
    menu_item(menu, tr(T::About), TrayAction::About);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
    menu_item(menu, tr(T::TrayQuit), TrayAction::Quit);
    gtk_widget_show_all(menu);

    // Valid strings; the indicator and menu live for the process.
    void* indicator = api->new_(INDICATOR_ID, "", CATEGORY_STATUS);
    if (indicator == nullptr) {
        g_object_unref(menu);
        return;
    }
    // GTK objects owned by `Item` (the menu holds its items).
    api->set_theme_path(indicator, dir_text.c_str());
    api->set_menu(indicator, menu);
    api->set_secondary(indicator, open);
    api->set_status(indicator, STATUS_ACTIVE);

    ITEM = Item{.api = *api, .indicator = indicator, .menu = menu, .on = on, .shown = std::nullopt};
    update(Level{::tray::level::Offline{}}, APP_NAME);
}

void update(Level level, std::string_view tip) {
    const std::string name = icon_name(level);
    const bool fresh = ITEM && ITEM->shown != name;
    if (fresh && !write_icon(level, name)) {
        return;
    }
    // Rust strips NULs from the tip (`replace('\0', "")`).
    std::string c_tip;
    for (char c : tip) {
        if (c != '\0') {
            c_tip.push_back(c);
        }
    }
    if (!ITEM) {
        return;
    }
    // Live indicator; strings outlive the calls (copied inside).
    if (fresh) {
        ITEM->api.set_icon_full(ITEM->indicator, name.c_str(), c_tip.c_str());
    }
    ITEM->api.set_title(ITEM->indicator, c_tip.c_str());
    ITEM->shown = name;
}

void remove() {
    if (!ITEM) {
        return;
    }
    // Live indicator.
    ITEM->api.set_status(ITEM->indicator, STATUS_PASSIVE);
}

} // namespace platform::tray

#ifdef WHISKER_TESTS
#include "test.hpp"

using namespace platform::tray;

TEST(icon_names_differ_per_level) {
    CHECK_EQ(icon_name(Level{::tray::level::Offline{}}), "whisker-off");
    CHECK_EQ(icon_name(Level{::tray::level::Battery{.pct = 57, .charging = true}}), "whisker-57c");
    CHECK_NE(icon_name(Level{::tray::level::Battery{.pct = 57, .charging = false}}), icon_name(Level{::tray::level::Battery{.pct = 58, .charging = false}}));
}

#endif
