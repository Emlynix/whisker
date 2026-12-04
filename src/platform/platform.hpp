// Platform layer: everything that talks to the OS. The core (app, view,
// store, protocol, devices, drivers, mouse, keys, i18n) uses only the
// API below; each backend implements it with the same plain structs and
// functions, selected by `_WIN32` / `__linux__` at build time.
//
//   app / view / mouse / drivers / stats / store          portable core
//        |  gfx::Gfx, hid::Channel, window::post, …
//   platform  (this header: contract types + declarations)
//        |
//   windows (Win32, D2D)  |  linux (GTK 3, Cairo)
//
// Contract
//
// Root functions:
// - `config_dir() -> Option<PathBuf>`: per-user settings base folder
//   (`%APPDATA%`, `~/.config`).
// - `dark_mode() -> bool`: the OS asks apps for a dark theme.
// - `user_locale() -> Option<String>`: UI language as a locale name,
//   e.g. `"sk-SK"`; `i18n` maps it to a `Lang`.
// - `today() -> (i64, i64, i64)`: local date as (year, month, day).
// - `os_version() -> String`: OS name and version for bug reports, e.g.
//   `"Windows 11 26300"`, `"Ubuntu 26.04 LTS (Linux 6.6.87)"`.
// - `open_url(url) -> bool`: opens an `http(s)` link in the default
//   browser; any other scheme is refused (`is_web_url`).
//
// `window` — one app window on the UI thread, plus the tray icon:
// - `create(title, w, h, Hooks) -> bool`: hidden window of `w` x `h` DIPs
//   and tray icon; input goes through `shell::Pointer` into `Hooks`. The
//   window has no system title bar: the app draws its own, and a press
//   where `Pointer::caption_at` says so moves the window.
// - `run()`: event loop until `quit`.
// - `post(f)`: run `f` on the UI thread; callable from any thread (wake).
// - `invalidate()`, `show()`, `quit()`: repaint, raise, close for good.
// - `is_active() -> bool`: the window is the one the user works in
//   (animations stop otherwise).
// - `minimize()`, `close()`: the app's own window buttons; `close` hides
//   the window (`Hooks::hidden`), the app stays in the tray.
// - `set_timer(id, ms)`, `kill_timer(id)`: repeating timer to `Hooks::timer`.
// - `set_title_colors(TitleColors)`: what the OS still draws around the
//   window, in the theme's colours. Windows 11: the border; Windows 10:
//   dark/light (`shade`). Linux: the dark/light variant of GTK.
// - `modifiers() -> shell::Mods`: modifier keys held now.
// - `set_clipboard(text) -> bool`: replaces the clipboard with plain text
//   (the window owns it on Windows).
// - `set_tray(tray::Level, tip)`: battery glyph (`tray::glyph`) and tooltip.
//   Tray clicks arrive as `Hooks::tray` (double click = open, menu = open/about/quit).
// - `set_tray_profiles(names, active)`: the menu's "Profile" list, the
//   active one marked; a pick arrives as `TrayAction::Profile`. No names,
//   no list.
// - `ask_file(shell::FileAsk, title, name, ext, done)`: the system's
//   "Open" or "Save as" dialog for files `*.ext`, `name` proposed. It
//   opens after the current event is handled; `done` gets the chosen
//   path, or `None` if it was cancelled, on the UI thread.
// - `notify(title, text)`: system notification from the tray icon; a click
//   on it arrives as `TrayAction::Open`. Windows: tray balloon (`NIF_INFO`,
//   shown as a toast). Linux: `org.freedesktop.Notifications`.
//
// `gfx::Gfx` — drawing in DIPs, given to `Hooks::draw` per frame:
// `clear(c)`, `fill(r, radius, c)`, `stroke(r, radius, width, c)` (inside
// `r`), `circle(cx, cy, radius, c)`, `ring(cx, cy, radius, width, c)`,
// `line(x0, y0, x1, y1, width, c)`, `polyline(pts, width, c)` (round
// joins), `fill_path(segs, c)`, `stroke_path(segs, width, c)` (`gfx::Seg`:
// move / line / cubic curve / close; round caps and joins),
// `text(s, r, size, weight, align, c)`: system UI font at a `gfx::Size` of
// the type ramp, in its `Face` (Windows: Segoe UI Variable Text / Display,
// Segoe UI where missing; Linux: Pango's UI font), with the size's letter
// spacing; a one-line text wider than `r` ends in "…".
//
// `hid` — HID collections, descriptors read without sending anything:
// - `interfaces(vid) -> Vec<hid_link::Interface>`: collections of a vendor.
// - `mice() -> Vec<hid_link::Interface>`: generic desktop / mouse collections.
// - `layout(path) -> Option<hid_link::ReportLayout>`: transport, USB
//   interface number, report sizes and ids of a collection, for bug
//   reports; never opened for I/O. Windows: `HidP_*` caps as `summary`
//   lines, no raw descriptor. Linux: the hidraw node's raw report
//   descriptor (ids parsed by `hid_link::report_ids`), shared by all
//   collections of the device.
// - `Channel` (`Send`): `open(path) -> Option<Channel>`,
//   `write(report, timeout) -> bool` (output report, byte 0 = id),
//   `read(len, timeout) -> Option<Vec<u8>>` (next input report),
//   `read_until(len, timeout, accept) -> Option<T>`,
//   `set_feature(report) -> bool`, `get_feature(buf) -> bool` (`buf[0]` = id).
// - `access(vid) -> Access`: whether the user may open the vendor's
//   devices. Linux: `Denied` when a hidraw node exists but none is
//   readable and writable (no udev rule). Windows: `Granted`.
// - `grant_command(dir) -> Option<String>`: Linux writes the bundled
//   udev rule into `dir` and returns the shell command installing it;
//   `None` elsewhere.
//
// `bluetooth` — `battery(addr) -> Option<u8>` and `name(addr) ->
// Option<String>` of a BLE device by its 12-hex-digit address.
//
// `input` — statistics hook: `start(fn(&stats::MouseInput))` calls back
// on its own thread for every mouse report, also while unfocused;
// `has_vendor(dev, vid) -> bool` for the device id of a report.
//
// `crash` — `install()`: from now on a crash of the process (Windows:
// unhandled exception, Linux: fatal signal) leaves a `log::crash_raw`
// line before the OS ends it as usual.
//
// `autostart` — start hidden at login (`TRAY_ARG`), installed copy only:
// `is_enabled() -> bool`, `set(Autostart) -> bool`.
//
// `install` — per-user install without admin rights:
// `install_dir() -> Option<PathBuf>`, `is_installed_copy() -> bool`,
// `install(Autostart) -> Result<(), String>` (copies, registers, launches
// the copy with `INSTALLED_ARG`), `uninstall(Origin) -> bool` (asks first).
//
// `single` — one running instance: `claim(Claim) -> Instance` (a second
// launch makes the first show its window), `request_quit()`,
// `wait_closed(limit)`, `listen(on_show, on_quit)`.
//
// `net` — `get(&Fetch) -> Result<Reply, NetError>`: one HTTPS GET to port
// 443 (blocking), certificate checked by the OS, no redirects followed, no
// cookies or credentials sent; body cut off past `limit` (`TooLarge`),
// whole request bounded by `timeout`. Windows: WinHTTP. Linux:
// `/usr/bin/curl` with fixed arguments.
//
// `post(&Fetch, body) -> Result<Reply, NetError>`: the same as a POST
// with `body` as `text/plain; charset=utf-8`.
//
// `UPDATE_KIND: UpdateKind` — how a downloaded update is installed:
// Windows swaps the exe in place, Linux opens the release page.
//
// Names of other modules are always written from the global namespace
// (`::gfx::Color`, `::tray::Level`): inside `platform`, `gfx::` would
// find `platform::gfx`.
#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include "gfx.hpp"
#include "tray.hpp"

namespace hid_link {
struct Interface;
struct ReportLayout;
} // namespace hid_link

namespace shell {
struct Hooks;
struct Mods;
enum class FileAsk;
} // namespace shell

namespace stats {
struct MouseInput;
} // namespace stats

// Native handles in backend-only signatures, declared the way the system
// headers do (`HWND` with STRICT; Cairo's `cairo_t`), so no OS header is
// needed here.
#ifdef _WIN32
struct HWND__;
#endif
#ifdef __linux__
typedef struct _cairo cairo_t;
#endif

namespace platform {

// Start hidden in the tray (autostart launch line).
inline constexpr std::string_view TRAY_ARG = "--tray";
inline constexpr std::string_view UNINSTALL_ARG = "--uninstall";
// Passed to the freshly installed copy so it waits for the old process to exit.
inline constexpr std::string_view INSTALLED_ARG = "--installed";
inline constexpr std::string_view AUTOSTART_ON_ARG = "--autostart-on";
inline constexpr std::string_view AUTOSTART_OFF_ARG = "--autostart-off";
// Passed to the updated exe so it waits for the old process to exit.
inline constexpr std::string_view UPDATED_ARG = "--updated";

enum class Shade {
    Dark,
    Light,
};

// Title bar look for `window::set_title_colors`, from the active theme.
struct TitleColors {
    ::gfx::Color bg;
    ::gfx::Color text;
    ::gfx::Color border;
    // Fallback where custom colours are not supported.
    Shade shade;
};

// `hid::access`: may the user open a vendor's HID devices.
enum class Access {
    Granted,
    // Devices present, opening refused (Linux without the udev rule).
    Denied,
};

enum class Autostart {
    On,
    Off,
};

enum class Instance {
    First,
    AlreadyRunning,
};

enum class Claim {
    // Hand over to a running instance.
    Now,
    // Previous process is exiting (after install); wait for it.
    WaitForExit,
};

enum class Origin {
    // Started from the OS app list (`--uninstall`); another instance may run.
    External,
    // Clicked inside the running app, which quits right after.
    InApp,
};

// One HTTPS GET for `net::get`. The views must outlive the call.
struct Fetch {
    std::string_view host;
    // Path and query, starts with `/`.
    std::string_view path;
    // User-Agent header.
    std::string_view agent;
    // Most body bytes accepted.
    size_t limit = 0;
    std::chrono::milliseconds timeout{0};
};

// What the body of a POST is, for its `Content-Type`.
enum class Content {
    Text,
    Json,
};

// `impl Content`.
namespace content {
// The header line, e.g. `Content-Type: application/json; charset=utf-8`.
constexpr std::string_view header(Content self) {
    switch (self) {
    case Content::Text:
        return "Content-Type: text/plain; charset=utf-8";
    case Content::Json:
        return "Content-Type: application/json; charset=utf-8";
    }
    return "Content-Type: text/plain; charset=utf-8";
}
} // namespace content

struct Reply {
    uint16_t status = 0;
    // `Location` header of a redirect.
    std::optional<std::string> location;
    std::vector<uint8_t> body;
};

enum class NetError {
    // No connection, TLS error, timeout.
    Failed,
    // Body larger than `Fetch::limit`.
    TooLarge,
};

enum class UpdateKind {
    // Download, verify, replace the exe, restart.
    InPlace,
    // Open the release page in the browser.
    ReleasePage,
};

#ifdef _WIN32
inline constexpr UpdateKind UPDATE_KIND = UpdateKind::InPlace;
#endif
#ifdef __linux__
inline constexpr UpdateKind UPDATE_KIND = UpdateKind::ReleasePage;
#endif

// ---- root (backend `sys`) ---------------------------------------------------

// Per-user settings base folder: roaming `%APPDATA%`; Linux
// `$XDG_CONFIG_HOME` or `~/.config`; `store` adds the app folder.
std::optional<std::filesystem::path> config_dir();

// The OS asks apps for a dark theme. Windows: anything but
// `AppsUseLightTheme = 1`. Linux: the freedesktop portal's
// `color-scheme`, else a dark GTK theme name.
bool dark_mode();

// UI language as a locale name, e.g. `"sk-SK"`, `"zh-TW"`; Linux the
// first of `LANGUAGE`, `LC_ALL`, `LC_MESSAGES`, `LANG`, e.g. `"sk_SK.UTF-8"`.
std::optional<std::string> user_locale();

// Local date as `(year, month, day)`.
std::tuple<int64_t, int64_t, int64_t> today();

// OS name and version for bug reports, e.g. `"Windows 11 26300"`,
// `"Ubuntu 26.04 LTS (Linux 6.6.87)"`.
std::string os_version();

// Opens an `http(s)` link in the default browser; other schemes are refused
// so a crafted string can never start a program.
bool open_url(std::string_view url);

// Rust `std::env::current_exe()`: path of the running executable.
std::optional<std::filesystem::path> current_exe();

// Rust `Command::new(exe).arg(arg).spawn().is_ok()`: starts `exe` with one
// argument and does not wait for it.
bool spawn(const std::filesystem::path& exe, std::string_view arg);

// Rust `store::write_private`: writes `text` to a file only the user may
// read. Unix: a leftover file is removed, then the new one is created with
// mode 0600 in one step (`OpenOptions::mode`). Windows: `std::fs::write`.
bool write_private(const std::filesystem::path& path, std::string_view text);

// Rust `OpenOptions::new().write(true).create_new(true)` + `write_all` +
// `sync_all`: writes `bytes` to a file that must not exist yet and waits
// until they are on disk. False when the file exists or anything fails.
bool write_new(const std::filesystem::path& path, std::span<const uint8_t> bytes);

// Rust `std::env::args()`: the command line as UTF-8. Windows reads the
// UTF-16 command line (`argv` is in the ANSI code page); Linux takes `argv`.
std::vector<std::string> args(int argc, char** argv);

// Start-up the Rust runtime did before `main`: Unix ignores SIGPIPE, so a
// write to a closed pipe or socket fails with EPIPE instead of killing the
// process. Windows: nothing to do.
void init_runtime();

// `foreground_app() -> Option<String>`: file name of the program whose
// window is in focus, e.g. "game.exe"; `None` when it cannot be told.
// Windows: `None` when no window is, or its process may not be asked (a
// program run as administrator). Linux: asked through GDK, which knows
// the active window under X11 only; `None` under Wayland, or when the
// window names no process (e.g. "firefox").
std::optional<std::string> foreground_app();

// `foreground_known() -> bool`: whether this system tells it at all
// (Windows: yes; Linux: under X11, not under Wayland).
bool foreground_known();

// Debug builds: `WHISKER_DEMO` keeps the app off all hardware and other
// instances, so screenshots are repeatable: no HID, no input hook, no
// single-instance claim.
inline bool demo() {
#ifndef NDEBUG
    return std::getenv("WHISKER_DEMO") != nullptr;
#else
    return false;
#endif
}

// ---- window -----------------------------------------------------------------

namespace window {

// Creates the (hidden) main window of `w` x `h` DIPs and the tray icon.
bool create(std::string_view title, float w, float h, ::shell::Hooks hooks);

// Event loop until `quit`.
void run();

// Runs `f` on the UI thread (callable from any thread).
void post(std::move_only_function<void()> f);

void invalidate();

void show();

// The window is the foreground one.
bool is_active();

// Minimizes to the taskbar.
void minimize();

// The app's close button: the same as the system's.
void close();

// Closes the window for good (Linux: removes the tray item) and ends `run`.
void quit();

// Repeating timer to `Hooks::timer`; the same `id` replaces the old one.
void set_timer(size_t id, uint32_t ms);

void kill_timer(size_t id);

// What the OS still draws around the window, in the theme's colours.
// Windows 11: the border; Windows 10: dark/light (`shade`). Linux: the
// dark/light variant of GTK.
void set_title_colors(TitleColors c);

// Modifier keys held now (Linux: Super counts as the Windows key).
::shell::Mods modifiers();

// Puts `text` on the clipboard as Unicode text; the window owns it on
// Windows, Linux stores it so it survives the app.
bool set_clipboard(std::string_view text);

// Unicode text on the clipboard, at most `limit` characters of it
// (Windows: UTF-16 units).
std::optional<std::string> clipboard_text(size_t limit);

void set_tray(::tray::Level level, std::string_view tip);

// The tray menu's profile list, the active one marked; none hides it.
void set_tray_profiles(std::span<const std::string> names, size_t active);

// Shows a file dialog once the current message is handled, so the
// caller's state is free while the dialog runs its own message loop.
// `done` gets the chosen path, or `None` if it was cancelled, on the UI
// thread.
void ask_file(::shell::FileAsk ask, std::string_view title, std::string_view name, std::string_view ext,
              std::move_only_function<void(std::optional<std::filesystem::path>)> done);

// System notification from the tray icon; a click on it opens the window.
void notify(std::string_view title, std::string_view text);

} // namespace window

// ---- gfx --------------------------------------------------------------------

namespace gfx {

// Drawing surface in DIPs. Backends define `Impl` (Direct2D render target,
// brushes, text formats / Cairo and Pango contexts). Movable, not copyable.
class Gfx {
public:
    struct Impl;

    explicit Gfx(std::unique_ptr<Impl> impl);
    Gfx(Gfx&&) noexcept;
    Gfx& operator=(Gfx&&) noexcept;
    Gfx(const Gfx&) = delete;
    Gfx& operator=(const Gfx&) = delete;
    ~Gfx();

#ifdef _WIN32
    // Windows only: surface for the window `hwnd`.
    static std::optional<Gfx> new_(HWND__* hwnd);

    // Windows only.
    void set_dpi(uint32_t dpi);

    // Windows only.
    void resize(uint32_t w, uint32_t h);

    // Windows only: starts a frame for a client area of `w` x `h` physical pixels.
    bool begin(uint32_t w, uint32_t h);
#endif
#ifdef __linux__
    // Linux only.
    static Gfx new_();

    // Linux only: starts a frame on the context GTK prepared for `draw`.
    void begin(cairo_t* cr, float w, float h);
#endif

    // A `Gfx` without a window: frames go to memory (`begin_offscreen`).
    static std::optional<Gfx> offscreen();

    // Starts a frame of `w` x `h` physical pixels on a clear ground;
    // `scale` physical pixels make one DIP.
    bool begin_offscreen(uint32_t w, uint32_t h, float scale);

    // Ends the frame: its pixels as B, G, R, A bytes with the alpha
    // multiplied in, rows from the top. Valid until the next frame.
    std::optional<std::span<const uint8_t>> end_offscreen();

    // Ends the frame. Windows: a lost device drops the target so the next
    // frame rebuilds it.
    void end();

    // Windows: frees the render target while the window is hidden; rebuilt
    // on next paint. Linux: nothing to free.
    void release();

    void clear(::gfx::Color c) const;

    void fill(::gfx::Rect r, float radius, ::gfx::Color c) const;

    // Outline inside `r`.
    void stroke(::gfx::Rect r, float radius, float width, ::gfx::Color c) const;

    void circle(float cx, float cy, float radius, ::gfx::Color c) const;

    void ring(float cx, float cy, float radius, float width, ::gfx::Color c) const;

    void line(float x0, float y0, float x1, float y1, float width, ::gfx::Color c) const;

    // Connected line with round joins (icons, chart).
    void polyline(std::span<const std::pair<float, float>> pts, float width, ::gfx::Color c) const;

    void fill_path(std::span<const ::gfx::Seg> segs, ::gfx::Color c) const;

    // Round caps and joins.
    void stroke_path(std::span<const ::gfx::Seg> segs, float width, ::gfx::Color c) const;

    void text(std::string_view s, ::gfx::Rect r, ::gfx::Size size, ::gfx::Weight weight, ::gfx::Align align, ::gfx::Color c);

    // Backend access to its own state.
    Impl& impl() const {
        return *impl_;
    }

private:
    std::unique_ptr<Impl> impl_;
};

} // namespace gfx

// ---- hid --------------------------------------------------------------------

namespace hid {

// Report sizes, ids and caps of one collection; never opened for I/O.
// Windows: `HidP_*` caps as `summary` lines, no raw descriptor. Linux:
// from sysfs only, the raw descriptor shared by all collections of one
// node (the longest of each kind); `summary` stays empty.
std::optional<::hid_link::ReportLayout> layout(std::string_view path);

// Collections of devices with vendor id `vid` (descriptors only, nothing sent).
std::vector<::hid_link::Interface> interfaces(uint16_t vid);

// Mouse collections (generic desktop / mouse) of every vendor, USB and
// Bluetooth only: a laptop's I²C touchpad is no mouse to configure.
std::vector<::hid_link::Interface> mice();

// Open read/write handle to one collection (Windows: overlapped I/O so
// reads can time out; Linux: hidraw node). `Send`: may move to another
// thread, used from one thread at a time. Movable, not copyable; closes on
// destruction.
class Channel {
public:
    struct Impl;

    explicit Channel(std::unique_ptr<Impl> impl);
    Channel(Channel&&) noexcept;
    Channel& operator=(Channel&&) noexcept;
    Channel(const Channel&) = delete;
    Channel& operator=(const Channel&) = delete;
    ~Channel();

    static std::optional<Channel> open(std::string_view path);

    // Sends an output report (first byte = report id; Linux: 0 =
    // unnumbered, the kernel drops a 0 id byte).
    bool write(std::span<const uint8_t> report, std::chrono::milliseconds timeout) const;

    // Next input report, or `None` after `timeout`.
    std::optional<std::vector<uint8_t>> read(size_t len, std::chrono::milliseconds timeout) const;

    // Reads input reports until `accept` returns a value or the time runs out.
    // `accept(std::span<const uint8_t>) -> std::optional<T>`.
    template <class F>
    auto read_until(size_t len, std::chrono::milliseconds timeout, F accept) const
        -> std::invoke_result_t<F&, std::span<const uint8_t>> {
        using Clock = std::chrono::steady_clock;
        const auto start = Clock::now();
        while (true) {
            const auto elapsed = Clock::now() - start;
            if (elapsed > timeout) {
                return std::nullopt;
            }
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(timeout - elapsed);

            const auto r = read(len, left);
            if (!r) {
                return std::nullopt;
            }
            if (auto v = accept(std::span<const uint8_t>(*r))) {
                return v;
            }
        }
    }

    // Linux `HIDIOCSFEATURE`: `report[0]` is the id (0 = unnumbered).
    bool set_feature(std::span<const uint8_t> report) const;

    // Feature report into `buf`; `buf[0]` must hold the report id.
    bool get_feature(std::span<uint8_t> buf) const;

    // Backend access to its own state.
    Impl& impl() const {
        return *impl_;
    }

private:
    std::unique_ptr<Impl> impl_;
};

// Whether this user may open the hidraw nodes of vendor `vid` (Linux,
// checked with `access(2)`, nothing opened). Windows: no per-device
// permission to grant, always `Granted`.
Access access(uint16_t vid);

// Linux: writes the bundled rule into `dir` and returns the command that
// installs it; `None` when the file can't be written. Windows: nothing to
// install (devices open without a rule), always `None`.
std::optional<std::string> grant_command(const std::filesystem::path& dir);

} // namespace hid

// ---- bluetooth --------------------------------------------------------------

namespace bluetooth {

// Battery % the OS (Windows / BlueZ) last read from the device with this address.
std::optional<uint8_t> battery(std::string_view address);

// Name of the device as the user sees it (Bluetooth settings / BlueZ
// alias), e.g. "AET-MS480BBT2".
std::optional<std::string> name(std::string_view address);

} // namespace bluetooth

// ---- input ------------------------------------------------------------------

namespace input {

// Starts the listener thread; `on` runs on it for each mouse report.
void start(void (*on)(const ::stats::MouseInput&));

// The device `dev` of a report belongs to vendor `vid` (Windows: device
// name contains `VID_xxxx`; Linux: the event node's device).
bool has_vendor(size_t dev, uint16_t vid);

} // namespace input

// ---- crash ------------------------------------------------------------------

namespace crash {

// From now on a crash of the process (Windows: unhandled exception,
// Linux: fatal signal) leaves a `log::crash_raw` line before the OS
// ends it as usual.
void install();

} // namespace crash

// ---- autostart --------------------------------------------------------------

namespace autostart {

// True only when the entry (Windows: Run key) points at our installed copy.
bool is_enabled();

// `On` fails when the app is not installed.
bool set(Autostart mode);

} // namespace autostart

// ---- install ----------------------------------------------------------------

namespace install {

std::optional<std::filesystem::path> install_dir();

std::optional<std::filesystem::path> installed_exe();

// True when this process runs from the installed copy.
bool is_installed_copy();

// Copies the binary (Windows: exe, Start menu + uninstall entries; Linux:
// to `~/.local/share/whisker`, the menu entry), optional autostart, then
// launches the installed copy. Caller must quit right after success.
std::expected<void, std::string> install(Autostart mode);

// Removes everything `install` created plus settings and statistics.
// Returns false when the user cancels.
bool uninstall(Origin origin);

} // namespace install

// ---- single -----------------------------------------------------------------

namespace single {

// Claims the instance; on `AlreadyRunning` the first instance was told to show.
Instance claim(Claim mode);

// Asks a running instance to exit (used by the uninstaller).
void request_quit();

// Waits until no instance holds the mutex / lock, at most `limit`.
void wait_closed(std::chrono::milliseconds limit);

// Calls `on_show` / `on_quit` when another process asks for it (from a
// listener thread).
void listen(std::function<void()> on_show, std::function<void()> on_quit);

} // namespace single

// ---- net --------------------------------------------------------------------

namespace net {

std::expected<Reply, NetError> get(const Fetch& req);

// The same as `get`, as a POST with `body` as `text/plain; charset=utf-8`.
std::expected<Reply, NetError> post(const Fetch& req, std::span<const uint8_t> body);

// POST of a body of the given kind.
std::expected<Reply, NetError> post_as(const Fetch& req, std::span<const uint8_t> body, Content content);

} // namespace net

// ---- sign -------------------------------------------------------------------

namespace sign {

// True when `sig` (r || s) signs `digest` (SHA-256) for `key` (x || y).
// Linux: always false, no in-place install, nothing verified yet.
bool verify_p256(const std::array<uint8_t, 64>& key, const std::array<uint8_t, 32>& digest, const std::array<uint8_t, 64>& sig);

} // namespace sign

} // namespace platform
