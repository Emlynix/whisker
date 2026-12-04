// Start at login via an XDG autostart entry. The launch line adds
// `--tray` so the app starts hidden in the tray. Always points at the
// installed copy: a binary in e.g. Downloads never runs at login.
//
//   ~/.config/autostart/com.emlynix.whisker.desktop
//     Exec="~/.local/share/whisker/whisker" --tray
//
// The session reads it at the next login; nothing is started right away.
#include <unistd.h>

#include <cerrno>

#include "platform/linux/internal.hpp"
#include "platform/platform.hpp"

namespace platform::autostart {

namespace fs = std::filesystem;

namespace {

// Keys only the autostart entry has.
constexpr std::string_view AUTOSTART_KEYS = "NoDisplay=true\nX-GNOME-Autostart-enabled=true\n";

std::optional<fs::path> entry_path() {
    const auto config = config_dir();
    if (!config) {
        return std::nullopt;
    }
    return *config / "autostart" / (std::string(window::APP_ID) + ".desktop");
}

// The entry we write, only if the installed binary exists.
std::optional<std::string> entry() {
    const auto exe = install::installed_exe();
    std::error_code e;
    if (!exe || !fs::is_regular_file(*exe, e)) {
        return std::nullopt;
    }
    const auto text = install::desktop_entry(*exe, TRAY_ARG);
    if (!text) {
        return std::nullopt;
    }
    return *text + std::string(AUTOSTART_KEYS);
}

} // namespace

bool is_enabled() {
    const auto path = entry_path();
    const auto ours = entry();
    if (!path || !ours) {
        return false;
    }
    return sys::read_text(*path) == ours;
}

bool set(Autostart mode) {
    const auto path = entry_path();
    if (!path) {
        return false;
    }

    if (mode == Autostart::Off) {
        // Rust `remove_file`: gone already counts as removed.
        return ::unlink(path->c_str()) == 0 || errno == ENOENT;
    }

    const auto text = entry();
    if (!text) {
        return false;
    }
    if (const auto dir = sys::parent(*path)) {
        std::error_code e;
        fs::create_directories(*dir, e);
    }
    return !sys::write_file(*path, *text);
}

} // namespace platform::autostart
