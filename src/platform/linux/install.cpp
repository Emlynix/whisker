// Per-user install, no root needed (XDG data folder):
//
//   ~/.local/share/whisker/whisker                      the binary
//   ~/.local/share/whisker/whisker.png                  icon
//   ~/.local/share/applications/com.emlynix.whisker.desktop
//        app menu entry, with an "Uninstall" action
//   ~/.config/autostart/com.emlynix.whisker.desktop     autostart (optional)
#include <gtk/gtk.h>
#include <unistd.h>

#include <array>

#include "i18n.hpp"
#include "whisker.hpp"
#include "platform/linux/internal.hpp"
#include "platform/platform.hpp"
#include "store.hpp"

namespace platform::install {

namespace fs = std::filesystem;
using ::i18n::T;
using ::i18n::tr;

namespace {

constexpr std::string_view DIR_NAME = "whisker";
constexpr std::string_view EXE_NAME = "whisker";
// Staging copy next to the target, renamed into place when complete.
constexpr std::string_view STAGING_NAME = ".whisker.new";
constexpr std::string_view ICON_NAME = "whisker.png";
constexpr const char* ICON_FORMAT = "png";
// Owner rwx, others rx.
constexpr fs::perms EXE_MODE = static_cast<fs::perms>(0755);
// How long uninstall waits for a running instance to save and exit.
constexpr std::chrono::milliseconds QUIT_WAIT{5000};
// Written into the install folder: only such a folder is ever deleted
// (`~/.local/share/whisker` could belong to another program).
constexpr std::string_view MARKER = ".whisker-install";

std::optional<fs::path> icon_path() {
    const auto dir = install_dir();
    if (!dir) {
        return std::nullopt;
    }
    return *dir / ICON_NAME;
}

std::optional<fs::path> launcher_path() {
    const auto data = sys::data_dir();
    if (!data) {
        return std::nullopt;
    }
    return *data / "applications" / (std::string(window::APP_ID) + ".desktop");
}

fs::path canon(const fs::path& p) {
    std::error_code e;
    fs::path c = fs::canonical(p, e);
    if (e) {
        return p;
    }
    return c;
}

// `Exec` value: the program quoted per the Desktop Entry spec (`"`,
// `` ` ``, `$`, `\` escaped inside quotes, then `\` doubled and `%`
// doubled for the file format), then the optional argument.
// `None` for paths a desktop file can't hold (line breaks).
std::optional<std::string> exec_line(const fs::path& exe, std::optional<std::string_view> arg) {
    const std::string& path = exe.native();
    // Rust `to_str()`: the path must be UTF-8.
    if (!sys::valid_utf8(path)) {
        return std::nullopt;
    }
    for (char32_t c : utf8::chars(path)) {
        if (sys::is_control(c)) {
            return std::nullopt;
        }
    }
    std::string quoted = "\"";
    for (char c : path) {
        if (c == '"' || c == '`' || c == '$' || c == '\\') {
            quoted.push_back('\\');
        }
        quoted.push_back(c);
    }
    quoted.push_back('"');

    std::string line;
    for (char c : quoted) {
        if (c == '\\') {
            line += "\\\\";
        } else if (c == '%') {
            line += "%%";
        } else {
            line.push_back(c);
        }
    }
    if (arg) {
        line.push_back(' ');
        line.append(*arg);
    }
    return line;
}

// App menu entry with an Uninstall action.
std::optional<std::string> launcher(const fs::path& exe) {
    const auto main = desktop_entry(exe, std::nullopt);
    if (!main) {
        return std::nullopt;
    }
    const auto uninstall = exec_line(exe, UNINSTALL_ARG);
    if (!uninstall) {
        return std::nullopt;
    }
    std::string label(tr(T::Uninstall));
    for (char& c : label) {
        if (c == '\n' || c == '\r') {
            c = ' ';
        }
    }
    return *main + "Categories=Settings;HardwareSettings;\nActions=uninstall;\n\n[Desktop Action uninstall]\nName=" + label + "\nExec=" + *uninstall + "\n";
}

bool ours(const fs::path& dir) {
    std::error_code e;
    return fs::is_regular_file(dir / MARKER, e);
}

// Copies the binary into the staging folder, made executable.
std::error_code stage(const fs::path& cur, const fs::path& staging) {
    std::error_code e;
    fs::create_directories(staging, e);
    if (e) {
        return e;
    }
    if (const auto w = sys::write_file(staging / MARKER, "")) {
        return w;
    }
    const fs::path exe = staging / EXE_NAME;
    fs::copy_file(cur, exe, fs::copy_options::overwrite_existing, e);
    if (e) {
        return e;
    }
    fs::permissions(exe, EXE_MODE, fs::perm_options::replace, e);
    if (e) {
        return e;
    }
    if (GdkPixbuf* icon = window::app_icon()) {
        const fs::path p = staging / ICON_NAME;
        gdk_pixbuf_savev(icon, p.c_str(), ICON_FORMAT, nullptr, nullptr, nullptr);
        g_object_unref(icon);
    }
    return {};
}

// Modal Uninstall / Cancel question; also works before `window::run`.
bool confirm(std::string_view text) {
    if (!sys::gtk_main_thread() && !sys::init_gtk()) {
        return false;
    }
    const std::string message(text);
    GtkWidget* dialog = gtk_message_dialog_new(nullptr, GTK_DIALOG_MODAL, GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE, "%s", message.c_str());
    const std::string app_name(APP_NAME);
    const std::string cancel(tr(T::Cancel));
    const std::string uninstall(tr(T::Uninstall));
    gtk_window_set_title(GTK_WINDOW(dialog), app_name.c_str());
    gtk_dialog_add_button(GTK_DIALOG(dialog), cancel.c_str(), GTK_RESPONSE_CANCEL);
    gtk_dialog_add_button(GTK_DIALOG(dialog), uninstall.c_str(), GTK_RESPONSE_ACCEPT);
    const int answer = gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_window_close(GTK_WINDOW(dialog));
    return answer == GTK_RESPONSE_ACCEPT;
}

} // namespace

std::optional<fs::path> install_dir() {
    const auto data = sys::data_dir();
    if (!data) {
        return std::nullopt;
    }
    return *data / DIR_NAME;
}

std::optional<fs::path> installed_exe() {
    const auto dir = install_dir();
    if (!dir) {
        return std::nullopt;
    }
    return *dir / EXE_NAME;
}

bool is_installed_copy() {
    const auto cur = sys::exe_path();
    const auto target = installed_exe();
    if (!cur || !target) {
        return false;
    }
    return canon(*cur) == canon(*target);
}

std::optional<std::string> desktop_entry(const fs::path& exe, std::optional<std::string_view> arg) {
    const auto exec = exec_line(exe, arg);
    if (!exec) {
        return std::nullopt;
    }
    std::string icon;
    if (const auto p = icon_path(); p && sys::valid_utf8(p->native())) {
        icon = p->native();
    }
    const std::string name(APP_NAME);
    const std::string id(window::APP_ID);
    return "[Desktop Entry]\nType=Application\nName=" + name + "\nExec=" + *exec + "\nIcon=" + icon + "\nTerminal=false\nStartupWMClass=" + id + "\n";
}

std::expected<void, std::string> install(Autostart mode) {
    if (is_installed_copy()) {
        return std::unexpected("Already installed");
    }
    const auto target = install_dir();
    if (!target) {
        return std::unexpected("Home");
    }
    const auto up = sys::parent(*target);
    if (!up) {
        return std::unexpected("Home");
    }
    const fs::path staging = *up / STAGING_NAME;
    const auto cur = sys::exe_path();
    if (!cur) {
        return std::unexpected(sys::error_text(cur.error()));
    }

    // Stage the full copy first, so a failure never leaves half an install.
    std::error_code e;
    fs::remove_all(staging, e);
    if (const auto s = stage(*cur, staging)) {
        return std::unexpected("Copy failed: " + sys::error_text(s));
    }
    if (fs::exists(*target, e)) {
        if (!ours(*target)) {
            // Rust `Path::display`: lossy UTF-8.
            return std::unexpected(utf8::encode(utf8::chars(target->native())) + " belongs to another program");
        }
        fs::remove_all(*target, e);
        if (e) {
            return std::unexpected(sys::error_text(e));
        }
    }
    fs::rename(staging, *target, e);
    if (e) {
        return std::unexpected(sys::error_text(e));
    }

    const auto exe = installed_exe();
    if (!exe) {
        return std::unexpected("Home");
    }
    const auto path = launcher_path();
    const auto text = launcher(*exe);
    if (path && text) {
        if (const auto dir = sys::parent(*path)) {
            fs::create_directories(*dir, e);
        }
        if (const auto w = sys::write_file(*path, *text)) {
            return std::unexpected(sys::error_text(w));
        }
    }

    // Autostart must point at the installed copy, so set it from there.
    const std::string_view arg = mode == Autostart::On ? AUTOSTART_ON_ARG : AUTOSTART_OFF_ARG;
    const std::array<std::string_view, 2> args = {INSTALLED_ARG, arg};
    if (const auto s = sys::spawn_args(*exe, args, sys::Stdio::Inherit)) {
        return std::unexpected(sys::error_text(s));
    }
    return {};
}

bool uninstall(Origin origin) {
    if (!confirm(tr(T::UninstallConfirm))) {
        return false;
    }

    // Let a running instance save and exit before its files are removed.
    if (origin == Origin::External) {
        single::request_quit();
        single::wait_closed(QUIT_WAIT);
    }
    autostart::set(Autostart::Off);
    ::store::remove_data();

    if (const auto path = launcher_path()) {
        // Rust `remove_file`: never a folder.
        ::unlink(path->c_str());
    }
    // A running binary may be deleted on Linux; the process keeps its image.
    if (const auto dir = install_dir(); dir && ours(*dir)) {
        std::error_code e;
        fs::remove_all(*dir, e);
    }
    return true;
}

} // namespace platform::install

#ifdef WHISKER_TESTS
#include "test.hpp"

using namespace platform::install;

TEST_CASE("exec_line_quotes_per_spec") {
    const std::filesystem::path p = "/home/a b/whisker";
    CHECK(exec_line(p, "--tray") == std::optional<std::string>("\"/home/a b/whisker\" --tray"));
    // `$` escaped inside quotes, then the backslash doubled for the file.
    CHECK(exec_line("/x/$y%", std::nullopt) == std::optional<std::string>("\"/x/\\\\$y%%\""));
    CHECK(exec_line("/x\ny", std::nullopt) == std::nullopt);
}

#endif
