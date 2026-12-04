// System queries: user folders (XDG), UI language, light/dark setting,
// clock, OS name, opening web links.
#include <fcntl.h>
#include <gtk/gtk.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <cstring>

#include "platform/internal.hpp"
#include "platform/linux/internal.hpp"
#include "platform/platform.hpp"

extern char** environ;

namespace platform {

namespace fs = std::filesystem;

namespace {

// Locale variables in the order gettext reads them.
constexpr std::array<const char*, 3> LOCALE_VARS = {"LC_ALL", "LC_MESSAGES", "LANG"};
// Locales that mean "no language chosen".
constexpr std::array<std::string_view, 2> NEUTRAL_LOCALES = {"C", "POSIX"};
constexpr const char* OS_RELEASE = "/etc/os-release";
constexpr const char* KERNEL_RELEASE = "/proc/sys/kernel/osrelease";
// Theme names of dark GTK themes end like this, e.g. `Adwaita-dark`.
constexpr std::string_view DARK_SUFFIX = "dark";
// Desktop opener used when GIO finds no handler.
constexpr std::string_view XDG_OPEN = "xdg-open";
// Where Rust `std::env::current_exe` reads the binary's path.
constexpr const char* SELF_EXE = "/proc/self/exe";
// First NUL-separated entry is `argv[0]` (Rust `std::env::args().take(1)`).
constexpr const char* SELF_CMDLINE = "/proc/self/cmdline";
// Mode of a file Rust `std::fs::write` creates (before the umask).
constexpr mode_t NEW_FILE_MODE = 0666;
// Mode of a private file (`write_private`).
constexpr mode_t OWNER_RW = 0600;
constexpr size_t READ_CHUNK = 64 * 1024;
// X11 property with the process id of a window's program.
constexpr const char* WM_PID = "_NET_WM_PID";
constexpr const char* CARDINAL = "CARDINAL";
// Bits of one item of a CARDINAL property.
constexpr gint PID_FORMAT = 32;
// Window-system name in the type of an X11 `GdkDisplay`.
constexpr std::string_view X11 = "X11";

// GTK initialised (any thread) / on this thread: Rust `gtk::rt`.
std::atomic<bool> gtk_initialized{false};
thread_local bool gtk_this_thread = false;

std::optional<fs::path> absolute(std::string s) {
    fs::path path(std::move(s));
    if (!path.is_absolute()) {
        return std::nullopt;
    }
    return path;
}

std::optional<fs::path> env_path(const char* var) {
    auto v = sys::env(var);
    if (!v) {
        return std::nullopt;
    }
    return absolute(std::move(*v));
}

// Rust `String::from_utf8_lossy` of OS bytes.
std::string lossy(std::string_view bytes) {
    return utf8::encode(utf8::chars(bytes));
}

// A real language, not empty, `C` or `POSIX` (also `C.UTF-8`).
bool is_language(std::string_view locale) {
    const std::string_view base = locale.substr(0, locale.find_first_of(".@"));
    if (base.empty()) {
        return false;
    }
    for (std::string_view n : NEUTRAL_LOCALES) {
        if (base == n) {
            return false;
        }
    }
    return true;
}

// `Adwaita-dark`, `Yaru-dark`, `Adwaita:dark` (GTK_THEME variant).
bool is_dark_theme(std::string_view name) {
    if (!sys::valid_utf8(name)) {
        return false;
    }
    // Rust `to_lowercase` is Unicode; so is `g_utf8_strdown`.
    gchar* low = g_utf8_strdown(name.data(), static_cast<gssize>(name.size()));
    const bool dark = sys::trim_end(low).ends_with(DARK_SUFFIX);
    g_free(low);
    return dark;
}

// `PRETTY_NAME="Ubuntu 26.04 LTS"` from os-release.
std::optional<std::string> pretty_name(std::string_view os_release) {
    std::optional<std::string_view> line;
    for (std::string_view l : sys::lines(os_release)) {
        line = util::strip_prefix(l, "PRETTY_NAME=");
        if (line) {
            break;
        }
    }
    if (!line) {
        return std::nullopt;
    }

    // `trim_matches(['"', '\''])`: every quote at either end.
    std::string_view name = sys::trim(*line);
    const auto quote = [](char c) { return c == '"' || c == '\''; };
    while (!name.empty() && quote(name.front())) {
        name.remove_prefix(1);
    }
    while (!name.empty() && quote(name.back())) {
        name.remove_suffix(1);
    }
    name = sys::trim(name);
    if (name.empty()) {
        return std::nullopt;
    }
    return std::string(name);
}

// Rust `ErrorKind::Interrupted` retried, like `read_to_end`.
ssize_t read_some(int fd, char* buf, size_t len) {
    while (true) {
        const ssize_t n = ::read(fd, buf, len);
        if (n >= 0 || errno != EINTR) {
            return n;
        }
    }
}

// Rust `write_all`: the whole buffer, `EINTR` retried.
std::error_code write_all(int fd, std::string_view bytes) {
    while (!bytes.empty()) {
        const ssize_t n = ::write(fd, bytes.data(), bytes.size());
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0) {
            return {errno, std::system_category()};
        }
        if (n == 0) {
            return std::make_error_code(std::errc::io_error);
        }
        bytes.remove_prefix(static_cast<size_t>(n));
    }
    return {};
}

// Creates or truncates `path` with `mode`, writes `bytes`, closes.
std::error_code write_mode(const fs::path& path, std::string_view bytes, mode_t mode) {
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
    if (fd < 0) {
        return {errno, std::system_category()};
    }
    const std::error_code e = write_all(fd, bytes);
    ::close(fd);
    return e;
}

} // namespace

// ---- backend helpers ---------------------------------------------------------

namespace sys {

std::optional<std::string> env(const char* var) {
    const char* v = std::getenv(var);
    if (v == nullptr || !valid_utf8(v)) {
        return std::nullopt;
    }
    return std::string(v);
}

std::optional<fs::path> home_dir() {
    if (auto p = env_path("HOME")) {
        return p;
    }
    return absolute(lossy(g_get_home_dir()));
}

std::optional<fs::path> data_dir() {
    if (auto p = env_path("XDG_DATA_HOME")) {
        return p;
    }
    const auto home = home_dir();
    if (!home) {
        return std::nullopt;
    }
    return *home / ".local" / "share";
}

std::optional<fs::path> runtime_dir() {
    if (auto p = env_path("XDG_RUNTIME_DIR")) {
        return p;
    }
    const auto home = home_dir();
    if (!home) {
        return std::nullopt;
    }
    return *home / ".cache";
}

bool init_gtk() {
    if (gtk_this_thread) {
        return true;
    }
    // Rust panics here: GTK belongs to one thread.
    if (gtk_initialized.load()) {
        util::unreachable();
    }

    // Only the program's name, as gtk-rs passes it.
    std::string name;
    if (const auto cmdline = read_file(SELF_CMDLINE)) {
        name = cmdline->substr(0, cmdline->find('\0'));
    }
    int argc = 1;
    char* args[] = {name.data(), nullptr};
    char** argv = args;
    if (!gtk_init_check(&argc, &argv)) {
        return false;
    }
    // See gtk-rs-core issue 186: the default context is acquired and kept.
    if (!g_main_context_acquire(g_main_context_default())) {
        return false;
    }
    gtk_initialized.store(true);
    gtk_this_thread = true;
    return true;
}

bool gtk_main_thread() {
    return gtk_this_thread;
}

std::optional<std::string> read_file(const fs::path& path) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return std::nullopt;
    }
    std::string out;
    std::string chunk(READ_CHUNK, '\0');
    while (true) {
        const ssize_t n = read_some(fd, chunk.data(), chunk.size());
        if (n < 0) {
            ::close(fd);
            return std::nullopt;
        }
        if (n == 0) {
            break;
        }
        out.append(chunk.data(), static_cast<size_t>(n));
    }
    ::close(fd);
    return out;
}

std::optional<std::string> read_text(const fs::path& path) {
    auto bytes = read_file(path);
    if (!bytes || !valid_utf8(*bytes)) {
        return std::nullopt;
    }
    return bytes;
}

std::error_code write_file(const fs::path& path, std::string_view bytes) {
    return write_mode(path, bytes, NEW_FILE_MODE);
}

std::string error_text(const std::error_code& e) {
    // message(), not strerror(): safe from any thread.
    return util::format("%s (os error %d)", e.message().c_str(), e.value());
}

std::expected<fs::path, std::error_code> exe_path() {
    std::error_code e;
    fs::path p = fs::read_symlink(SELF_EXE, e);
    if (e) {
        return std::unexpected(e);
    }
    return p;
}

std::error_code spawn_args(const fs::path& exe, std::span<const std::string_view> args, Stdio io) {
    std::vector<std::string> owned;
    owned.reserve(args.size() + 1);
    owned.push_back(exe.string());
    for (std::string_view a : args) {
        owned.emplace_back(a);
    }
    // Rust refuses arguments with a NUL byte.
    for (const std::string& a : owned) {
        if (a.find('\0') != std::string::npos) {
            return std::make_error_code(std::errc::invalid_argument);
        }
    }
    std::vector<char*> argv;
    for (std::string& a : owned) {
        argv.push_back(a.data());
    }
    argv.push_back(nullptr);

    // As Rust's `Command`: empty signal mask and default SIGPIPE in the child.
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    sigset_t none;
    sigemptyset(&none);
    sigset_t pipe;
    sigemptyset(&pipe);
    sigaddset(&pipe, SIGPIPE);
    posix_spawnattr_setsigmask(&attr, &none);
    posix_spawnattr_setsigdefault(&attr, &pipe);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    if (io == Stdio::Null) {
        for (int fd : {STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO}) {
            posix_spawn_file_actions_addopen(&actions, fd, "/dev/null", fd == STDIN_FILENO ? O_RDONLY : O_WRONLY, 0);
        }
    }

    pid_t pid = 0;
    const int r = posix_spawnp(&pid, argv[0], &actions, &attr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attr);
    if (r != 0) {
        return {r, std::system_category()};
    }
    return {};
}

std::optional<fs::path> parent(const fs::path& p) {
    if (p.empty() || !p.has_relative_path()) {
        return std::nullopt;
    }
    return p.parent_path();
}

std::string_view trim_end(std::string_view s) {
    // Walk forward, remember where the last non-space character ends.
    size_t end = 0;
    for (size_t i = 0; i < s.size();) {
        const char32_t c = utf8::next(s, i);
        if (!is_whitespace(c)) {
            end = i;
        }
    }
    return s.substr(0, end);
}

std::string_view trim(std::string_view s) {
    size_t start = 0;
    while (start < s.size()) {
        size_t i = start;
        if (!is_whitespace(utf8::next(s, i))) {
            break;
        }
        start = i;
    }
    return trim_end(s.substr(start));
}

std::vector<std::string_view> lines(std::string_view s) {
    std::vector<std::string_view> out;
    while (!s.empty()) {
        const size_t nl = s.find('\n');
        std::string_view line = s.substr(0, nl);
        if (line.ends_with('\r')) {
            line.remove_suffix(1);
        }
        out.push_back(line);
        if (nl == std::string_view::npos) {
            break;
        }
        s.remove_prefix(nl + 1);
    }
    return out;
}

bool valid_utf8(std::string_view s) {
    const auto at = [&](size_t k) { return static_cast<unsigned char>(s[k]); };
    const auto cont = [&](size_t k) { return k < s.size() && (at(k) & 0xC0) == 0x80; };
    for (size_t i = 0; i < s.size();) {
        const unsigned char b = at(i);
        if (b < 0x80) {
            i += 1;
            continue;
        }
        // Lead byte, length and the allowed range of the second byte
        // (no overlong forms, no surrogates, nothing past U+10FFFF).
        size_t len = 0;
        unsigned char lo = 0x80, hi = 0xBF;
        if (b >= 0xC2 && b <= 0xDF) {
            len = 2;
        } else if (b >= 0xE0 && b <= 0xEF) {
            len = 3;
            lo = b == 0xE0 ? 0xA0 : 0x80;
            hi = b == 0xED ? 0x9F : 0xBF;
        } else if (b >= 0xF0 && b <= 0xF4) {
            len = 4;
            lo = b == 0xF0 ? 0x90 : 0x80;
            hi = b == 0xF4 ? 0x8F : 0xBF;
        } else {
            return false;
        }
        if (i + 1 >= s.size() || at(i + 1) < lo || at(i + 1) > hi) {
            return false;
        }
        for (size_t k = 2; k < len; k++) {
            if (!cont(i + k)) {
                return false;
            }
        }
        i += len;
    }
    return true;
}

} // namespace sys

// ---- contract ------------------------------------------------------------------

std::optional<fs::path> config_dir() {
    if (auto p = env_path("XDG_CONFIG_HOME")) {
        return p;
    }
    const auto home = sys::home_dir();
    if (!home) {
        return std::nullopt;
    }
    return *home / ".config";
}

std::optional<std::string> user_locale() {
    std::vector<std::string> candidates;
    if (const auto l = sys::env("LANGUAGE")) {
        candidates.push_back(std::string(util::split(*l, ':').front()));
    }
    for (const char* v : LOCALE_VARS) {
        if (auto l = sys::env(v)) {
            candidates.push_back(std::move(*l));
        }
    }
    for (std::string& l : candidates) {
        if (is_language(l)) {
            return std::move(l);
        }
    }
    return std::nullopt;
}

bool dark_mode() {
    if (const auto dark = bus::portal_dark()) {
        return *dark;
    }
    if (const auto env_theme = sys::env("GTK_THEME")) {
        return is_dark_theme(*env_theme);
    }

    // GTK settings exist only after `gtk::init` on the UI thread.
    if (!sys::gtk_main_thread()) {
        return false;
    }
    GtkSettings* s = gtk_settings_get_default();
    if (s == nullptr) {
        return false;
    }
    gchar* name = nullptr;
    g_object_get(s, "gtk-theme-name", &name, nullptr);
    if (name == nullptr) {
        return false;
    }
    const bool dark = is_dark_theme(name);
    g_free(name);
    return dark;
}

bool open_url(std::string_view url) {
    if (!is_web_url(url)) {
        return false;
    }
    const std::string c(url);
    GError* err = nullptr;
    if (g_app_info_launch_default_for_uri(c.c_str(), nullptr, &err)) {
        return true;
    }
    g_clear_error(&err);

    // Fixed program, the URL as a single argument; no shell.
    const std::array<std::string_view, 1> args = {url};
    return !sys::spawn_args(fs::path(XDG_OPEN), args, sys::Stdio::Null);
}

std::optional<std::string> foreground_app() {
    // GDK belongs to the GTK thread (gtk-rs asserts it).
    if (!sys::gtk_main_thread()) {
        return std::nullopt;
    }
    GdkScreen* screen = gdk_screen_get_default();
    if (screen == nullptr) {
        return std::nullopt;
    }
    // A live screen; the call returns a new reference or NULL.
    G_GNUC_BEGIN_IGNORE_DEPRECATIONS
    GdkWindow* window = gdk_screen_get_active_window(screen);
    G_GNUC_END_IGNORE_DEPRECATIONS
    if (window == nullptr) {
        return std::nullopt;
    }

    // A format-32 property comes as C longs.
    constexpr size_t LONG = sizeof(long);
    GdkAtom actual = nullptr;
    gint format = 0;
    gint length = 0;
    guchar* data = nullptr;
    const gboolean found = gdk_property_get(window, gdk_atom_intern(WM_PID, FALSE), gdk_atom_intern(CARDINAL, FALSE), 0, LONG, FALSE, &actual,
                                            &format, &length, &data);
    g_object_unref(window);
    std::optional<long> pid;
    if (found && data != nullptr && length >= 0 && static_cast<size_t>(length) >= LONG) {
        long v = 0;
        std::memcpy(&v, data, LONG);
        pid = v;
    }
    g_free(data);

    // Any program may set the property: only a plain process id is used.
    if (!pid || format != PID_FORMAT || *pid <= 0) {
        return std::nullopt;
    }
    std::error_code e;
    const fs::path exe = fs::read_symlink(util::format("/proc/%ld/exe", *pid), e);
    if (e || !exe.has_filename()) {
        return std::nullopt;
    }
    return utf8::encode(utf8::chars(exe.filename().native()));
}

bool foreground_known() {
    // GDK may be asked only once GTK runs (it does not in unit tests).
    if (!sys::gtk_main_thread()) {
        return false;
    }
    GdkDisplay* d = gdk_display_get_default();
    return d != nullptr && std::string_view(G_OBJECT_TYPE_NAME(d)).find(X11) != std::string_view::npos;
}

std::string os_version() {
    std::string distro = "Linux";
    if (const auto t = sys::read_text(OS_RELEASE)) {
        if (auto n = pretty_name(*t)) {
            distro = std::move(*n);
        }
    }
    const std::string kernel_text = sys::read_text(KERNEL_RELEASE).value_or("");
    const std::string_view kernel = sys::trim(kernel_text);
    if (kernel.empty()) {
        return distro;
    }
    return distro + " (Linux " + std::string(kernel) + ")";
}

std::tuple<int64_t, int64_t, int64_t> today() {
    constexpr int64_t TM_YEAR_BASE = 1900;
    // `time(NULL)` only returns the clock; `localtime_r` writes into our
    // zeroed `tm` and is thread-safe.
    const time_t now = ::time(nullptr);
    struct tm tm {};
    ::localtime_r(&now, &tm);
    return {static_cast<int64_t>(tm.tm_year) + TM_YEAR_BASE, static_cast<int64_t>(tm.tm_mon) + 1, static_cast<int64_t>(tm.tm_mday)};
}

std::optional<fs::path> current_exe() {
    auto p = sys::exe_path();
    if (!p) {
        return std::nullopt;
    }
    return std::move(*p);
}

bool spawn(const fs::path& exe, std::string_view arg) {
    const std::array<std::string_view, 1> args = {arg};
    return !sys::spawn_args(exe, args, sys::Stdio::Inherit);
}

// Rust `store::write_private` (unix): `mode` applies only to a new file,
// so a leftover one is dropped first; then created 0600 in one step.
bool write_private(const fs::path& path, std::string_view text) {
    ::unlink(path.c_str());
    return !write_mode(path, text, OWNER_RW);
}

bool write_new(const fs::path& path, std::span<const uint8_t> bytes) {
    // O_EXCL fails when the file exists: nothing is ever overwritten.
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, NEW_FILE_MODE);
    if (fd < 0) {
        return false;
    }
    const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    bool ok = !write_all(fd, text);
    ok = ok && ::fsync(fd) == 0;
    return ::close(fd) == 0 && ok;
}

// Rust `std::env::args()`: argv is already the bytes the program got.
std::vector<std::string> args(int argc, char** argv) {
    std::vector<std::string> out;
    for (int i = 0; i < argc; i++) {
        out.emplace_back(argv[i]);
    }
    return out;
}

// Rust's runtime sets SIGPIPE to ignored before `main`; the backend relies
// on it (sockets, pipes to child processes). It also gives the main thread
// an alternate signal stack, which `crash` relies on to log a stack
// overflow (`SA_ONSTACK`).
void init_runtime() {
    ::signal(SIGPIPE, SIG_IGN);

    stack_t old{};
    if (::sigaltstack(nullptr, &old) != 0 || (old.ss_flags & SS_DISABLE) == 0) {
        return;
    }
    // Kept for the whole process.
    const size_t size = static_cast<size_t>(SIGSTKSZ);
    void* stack = std::malloc(size);
    if (stack == nullptr) {
        return;
    }
    const stack_t alt{.ss_sp = stack, .ss_flags = 0, .ss_size = size};
    ::sigaltstack(&alt, nullptr);
}

} // namespace platform

#ifdef WHISKER_TESTS
#include "test.hpp"

using namespace platform;

TEST_CASE("only_web_links_open") {
    CHECK(is_web_url("https://github.com/Emlynix/whisker"));
    CHECK(!is_web_url("file:///C:/Windows/System32/calc.exe"));
    CHECK(!is_web_url(R"(C:\Windows\notepad.exe)"));
    CHECK(!is_web_url("https://x.y/a b"));
}

TEST_CASE("neutral_locales_are_skipped") {
    CHECK(is_language("sk_SK.UTF-8"));
    CHECK(is_language("de"));
    CHECK(!is_language("C.UTF-8"));
    CHECK(!is_language("POSIX"));
    CHECK(!is_language(""));
}

TEST_CASE("dark_theme_names") {
    CHECK(is_dark_theme("Adwaita-dark"));
    CHECK(is_dark_theme("Adwaita:dark"));
    CHECK(!is_dark_theme("Yaru"));
}

TEST_CASE("os_release_pretty_name") {
    const std::string_view t = "NAME=\"Ubuntu\"\nPRETTY_NAME=\"Ubuntu 26.04 LTS\"\nID=ubuntu\n";
    CHECK(pretty_name(t) == std::optional<std::string>("Ubuntu 26.04 LTS"));
    CHECK(pretty_name("ID=arch\n") == std::nullopt);
}

TEST_CASE("today_is_a_date") {
    const auto [y, m, d] = today();
    CHECK((y >= 2024 && (m >= 1 && m <= 12) && (d >= 1 && d <= 31)));
}

#endif
