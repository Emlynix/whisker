// Private helpers of the Linux backend: the `pub(super)` items of its
// modules (`sys`, `bus`, `tray`, `keymap`, `descriptor`, `window`,
// `install`) and the Rust std behaviour they rely on (UTF-8 checked
// reads, `io::Error` text, `Command::spawn`, `Path::parent`). Only
// `src/platform/linux/*.cpp` include this header.
//
// Linux backend (Rust `platform/linux/mod.rs`): GTK 3 window, Cairo shapes
// and Pango text, hidraw HID access, evdev statistics, D-Bus (GIO) for
// theme, notifications and BlueZ, XDG autostart and a per-user install
// under `~/.local`.
//
//   window ── GtkWindow + DrawingArea ── gfx (Cairo + PangoCairo)
//     ├─ tray (AppIndicator, loaded at run time)   keymap: evdev -> VK
//     └─ bus (session D-Bus: portal theme, notifications)
//   hid ── descriptor (report descriptor parser) ── sysfs
//   input (evdev) · bluetooth (BlueZ, system D-Bus)
//   autostart / install / single ── sys (folders, locale, theme, date)
#pragma once

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include <vector>

#include "tray.hpp"
#include "util.hpp"

// GdkPixbuf, declared the way the GDK headers do.
typedef struct _GdkPixbuf GdkPixbuf;

namespace platform {

// ---- sys (sys.cpp) ----------------------------------------------------------

namespace sys {

// `$HOME`, else the home folder of the user's passwd entry.
std::optional<std::filesystem::path> home_dir();

// `$XDG_DATA_HOME` or `~/.local/share`.
std::optional<std::filesystem::path> data_dir();

// Per-user folder for the instance lock and socket: `$XDG_RUNTIME_DIR`
// (private, cleared at logout), else `~/.cache`.
std::optional<std::filesystem::path> runtime_dir();

// Rust `gtk::init()`: `gtk_init_check` once, then the default main context
// is acquired for good (so `post` never runs a closure on the caller).
bool init_gtk();

// Rust `gtk::is_initialized_main_thread()`.
bool gtk_main_thread();

// Rust `std::env::var(v).ok()`: unset or not UTF-8 is `None`.
std::optional<std::string> env(const char* var);

// Rust `std::fs::read`: the whole file.
std::optional<std::string> read_file(const std::filesystem::path& path);

// Rust `std::fs::read_to_string`: `None` also when the bytes are not UTF-8.
std::optional<std::string> read_text(const std::filesystem::path& path);

// Rust `std::fs::write` (create 0666 & umask, or truncate). Empty = success.
std::error_code write_file(const std::filesystem::path& path, std::string_view bytes);

// Rust `io::Error` display: `"No such file or directory (os error 2)"`.
std::string error_text(const std::error_code& e);

// Rust `std::env::current_exe()` with its error.
std::expected<std::filesystem::path, std::error_code> exe_path();

// Standard streams of a spawned child.
enum class Stdio {
    // Rust default: the parent's.
    Inherit,
    // `Stdio::null()` for stdin, stdout and stderr.
    Null,
};

// Rust `Command::new(exe).args(args).spawn()`: `PATH` is searched for a
// bare name, the child is not waited for. Empty = started.
std::error_code spawn_args(const std::filesystem::path& exe, std::span<const std::string_view> args, Stdio io);

// Rust `Path::parent()`: `None` for `/` and the empty path.
std::optional<std::filesystem::path> parent(const std::filesystem::path& p);

// Rust `char::is_whitespace` (Unicode White_Space).
constexpr bool is_whitespace(char32_t c) {
    return (c >= 0x09 && c <= 0x0D) || c == 0x20 || c == 0x85 || c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) || c == 0x2028 ||
           c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000;
}

// Rust `char::is_control` (general category Cc).
constexpr bool is_control(char32_t c) {
    return c <= 0x1F || (c >= 0x7F && c <= 0x9F);
}

// Rust `str::trim_end` (Unicode white space) of valid UTF-8.
std::string_view trim_end(std::string_view s);

// Rust `str::trim` (Unicode white space) of valid UTF-8.
std::string_view trim(std::string_view s);

// Rust `str::lines()`: split at `\n`, a trailing `\r` dropped, no empty last line.
std::vector<std::string_view> lines(std::string_view s);

// Rust `std::str::from_utf8(..).is_ok()`.
bool valid_utf8(std::string_view s);

// Rust `T::from_str_radix(s, radix)` / `s.parse::<T>()` for unsigned `T`:
// an optional `+`, then at least one digit, no overflow.
template <class T>
std::optional<T> parse_uint(std::string_view s, int radix) {
    static_assert(std::is_unsigned_v<T>);
    if (s.starts_with('+')) {
        s.remove_prefix(1);
    }
    if (s.empty()) {
        return std::nullopt;
    }
    T v{};
    const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), v, radix);
    if (ec != std::errc{} || end != s.data() + s.size()) {
        return std::nullopt;
    }
    return v;
}

} // namespace sys

// ---- bus (bus.cpp) ----------------------------------------------------------

namespace bus {

// Portal colour scheme: `Some(true)` dark, `Some(false)` light, `None`
// when there is no portal or no preference.
std::optional<bool> portal_dark();

// Calls `on_change` when the portal's colour scheme changes.
void watch_scheme(void (*on_change)());

// Calls `on_open` when the user clicks one of our notifications.
void watch_clicks(void (*on_open)());

// Shows a desktop notification; `open` labels the click action. Async:
// the UI never waits for the notification daemon.
void notify(std::string_view title, std::string_view text, std::string_view open);

} // namespace bus

// ---- tray (tray.cpp) --------------------------------------------------------

namespace tray {

// Adds the item if AppIndicator is available; `on` receives clicks.
void add(void (*on)(::tray::TrayAction));

void update(::tray::Level level, std::string_view tip);

// The menu's profile list, the active one marked; none hides "Profile".
void set_profiles(std::span<const std::string> names, size_t active);

// Hides the item (the process ends right after).
void remove();

} // namespace tray

// ---- keymap (keymap.cpp) ----------------------------------------------------

namespace keymap {

// `(vk, extended)` of a GDK hardware keycode.
std::optional<std::pair<uint16_t, bool>> vk_of(uint16_t keycode);

} // namespace keymap

// ---- descriptor (descriptor.cpp) --------------------------------------------

namespace descriptor {

// One top-level collection with Windows-style report lengths.
struct Collection {
    uint16_t usage_page = 0;
    uint16_t usage = 0;
    size_t input_len = 0;
    size_t output_len = 0;
    size_t feature_len = 0;

    bool operator==(const Collection&) const = default;
};

// Top-level collections of a raw report descriptor, in order. Stops at a
// truncated item, so garbage never panics.
std::vector<Collection> collections(std::span<const uint8_t> desc);

} // namespace descriptor

// ---- window (window.cpp) ----------------------------------------------------

namespace window {

// Wayland app id / X11 class; matches the installed `.desktop` file.
inline constexpr std::string_view APP_ID = "com.emlynix.whisker";

// App icon decoded from the Windows `.ico` (largest image); the caller
// owns the reference (`g_object_unref`).
GdkPixbuf* app_icon();

} // namespace window

// ---- install (install.cpp) --------------------------------------------------

namespace install {

// `[Desktop Entry]` group launching `exe` (with `arg`).
std::optional<std::string> desktop_entry(const std::filesystem::path& exe, std::optional<std::string_view> arg);

} // namespace install

} // namespace platform
