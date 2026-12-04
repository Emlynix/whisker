// System queries: user folders, UI language, light/dark setting, clock.
#include "platform/platform.hpp"

#include "platform/windows/internal.hpp"

#include <shellapi.h>

#include <charconv>
#include <vector>

#include "platform/internal.hpp"
#include "util.hpp"

namespace platform {

namespace {

using win::Folder;
using win::known_folder;
using win::wide;

constexpr std::string_view PERSONALIZE_KEY = "Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";
constexpr std::string_view LIGHT_VALUE = "AppsUseLightTheme";
// LOCALE_NAME_MAX_LENGTH.
constexpr size_t LOCALE_CHARS = 85;
// Rust `current_exe` starts with this buffer and doubles it.
constexpr DWORD EXE_CHARS = 512;

} // namespace

// Roaming `%APPDATA%`, resolved by the shell.
std::optional<std::filesystem::path> config_dir() {
    return known_folder(Folder::RoamingAppData);
}

// Windows UI language as a locale name, e.g. `"sk-SK"`, `"zh-TW"`.
std::optional<std::string> user_locale() {
    wchar_t buf[LOCALE_CHARS] = {};
    // A LANGID with default sort order is its LCID.
    const LCID lcid = GetUserDefaultUILanguage();
    const int n = LCIDToLocaleName(lcid, buf, static_cast<int>(LOCALE_CHARS), 0);
    if (n <= 1) {
        return std::nullopt;
    }
    return win::narrow(std::wstring_view(buf, static_cast<size_t>(n) - 1));
}

// Apps use the dark theme (anything but `AppsUseLightTheme = 1`).
bool dark_mode() {
    const std::wstring key = wide(PERSONALIZE_KEY), name = wide(LIGHT_VALUE);
    DWORD value = 0;
    DWORD size = sizeof(DWORD);
    const LSTATUS r = RegGetValueW(HKEY_CURRENT_USER, key.c_str(), name.c_str(), RRF_RT_REG_DWORD, nullptr, &value, &size);
    return !(r == 0 && value == 1);
}

// File name of the program whose window is in focus, e.g. "game.exe".
// `None` when no window is, or its process may not be asked (a program
// run as administrator).
std::optional<std::string> foreground_app() {
    // Room for the program's full path, in UTF-16 units.
    constexpr DWORD PATH_CHARS = 1024;

    wchar_t path[PATH_CHARS] = {};
    DWORD len = PATH_CHARS;
    const HWND window = GetForegroundWindow();
    if (window == nullptr) {
        return std::nullopt;
    }
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (process == nullptr) {
        return std::nullopt;
    }
    const BOOL found = QueryFullProcessImageNameW(process, 0, path, &len);
    CloseHandle(process);
    if (found == 0) {
        return std::nullopt;
    }

    const std::filesystem::path full = win::to_path(win::narrow(std::wstring_view(path, std::min(len, PATH_CHARS))));
    if (!full.has_filename()) {
        return std::nullopt;
    }
    return win::display(full.filename());
}

// Windows always tells which window is in focus.
bool foreground_known() {
    return true;
}

// Opens an `http(s)` link in the default browser; other schemes are refused
// so a crafted string can never start a program.
bool open_url(std::string_view url) {
    // ShellExecute returns a value above 32 on success.
    constexpr intptr_t SHELL_OK = 32;

    if (!is_web_url(url)) {
        return false;
    }
    const std::wstring verb = wide("open"), file = wide(url);
    const HINSTANCE r = ShellExecuteW(nullptr, verb.c_str(), file.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    return reinterpret_cast<intptr_t>(r) > SHELL_OK;
}

// OS name and build for bug reports, e.g. `"Windows 11 26300"`. The
// registry's ProductName still says "Windows 10" on 11, so the build
// number decides.
std::string os_version() {
    constexpr std::string_view KEY = "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
    constexpr std::string_view BUILD = "CurrentBuild";
    // First build of Windows 11.
    constexpr uint32_t WIN11_BUILD = 22000;
    constexpr size_t CHARS = 32;

    const std::wstring key = wide(KEY), name = wide(BUILD);
    wchar_t buf[CHARS] = {};
    DWORD size = static_cast<DWORD>(CHARS * sizeof(wchar_t));
    const LSTATUS r = RegGetValueW(HKEY_LOCAL_MACHINE, key.c_str(), name.c_str(), RRF_RT_REG_SZ, nullptr, buf, &size);
    if (r != 0) {
        return "Windows";
    }
    const std::string build = win::narrow(std::wstring_view(buf, wcsnlen(buf, CHARS)));

    uint32_t b = 0;
    const auto [end, ec] = std::from_chars(build.data(), build.data() + build.size(), b);
    const bool parsed = ec == std::errc{} && end == build.data() + build.size() && !build.empty();
    const int major = parsed && b >= WIN11_BUILD ? 11 : 10;
    return util::format("Windows %d %s", major, build.c_str());
}

// Local date as `(year, month, day)`.
std::tuple<int64_t, int64_t, int64_t> today() {
    SYSTEMTIME t = {};
    GetLocalTime(&t);
    return {static_cast<int64_t>(t.wYear), static_cast<int64_t>(t.wMonth), static_cast<int64_t>(t.wDay)};
}

// Rust `std::env::current_exe()`: GetModuleFileNameW, the buffer doubled
// until the path fits.
std::optional<std::filesystem::path> current_exe() {
    std::vector<wchar_t> buf(EXE_CHARS);
    while (true) {
        const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (n == 0) {
            return std::nullopt;
        }
        if (n < buf.size()) {
            return std::filesystem::path(std::wstring(buf.data(), n));
        }
        buf.resize(buf.size() * 2);
    }
}

// Rust `Command::new(exe).arg(arg).spawn().is_ok()`.
bool spawn(const std::filesystem::path& exe, std::string_view arg) {
    const std::string_view args[] = {arg};
    return win::start_process(exe, win::command_line(exe, args), nullptr, 0);
}

// Rust `std::fs::write` (create or truncate): no per-user mode on Windows,
// the profile folder is the user's already.
bool write_private(const std::filesystem::path& path, std::string_view text) {
    const HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        return false;
    }

    // WriteFile takes at most a DWORD per call.
    bool ok = true;
    while (ok && !text.empty()) {
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(text.size(), MAXDWORD));
        DWORD written = 0;
        ok = WriteFile(f, text.data(), chunk, &written, nullptr) != 0 && written > 0;
        text.remove_prefix(written);
    }
    const bool closed = CloseHandle(f) != 0;
    return ok && closed;
}

bool write_new(const std::filesystem::path& path, std::span<const uint8_t> bytes) {
    // CREATE_NEW fails when the file exists: nothing is ever overwritten.
    const HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        return false;
    }

    // WriteFile takes at most a DWORD per call.
    bool ok = true;
    while (ok && !bytes.empty()) {
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(bytes.size(), MAXDWORD));
        DWORD written = 0;
        ok = WriteFile(f, bytes.data(), chunk, &written, nullptr) != 0 && written > 0;
        bytes = bytes.subspan(written);
    }
    ok = ok && FlushFileBuffers(f) != 0;
    const bool closed = CloseHandle(f) != 0;
    return ok && closed;
}

// Rust `std::env::args()`: the UTF-16 command line, split the way the CRT
// splits it; `argv` would be in the ANSI code page.
std::vector<std::string> args(int argc, char** argv) {
    std::vector<std::string> out;
    int n = 0;
    LPWSTR* wide_args = CommandLineToArgvW(GetCommandLineW(), &n);
    if (wide_args == nullptr) {
        // No UTF-16 line: the CRT's `argv` is better than nothing.
        for (int i = 0; i < argc; i++) {
            out.emplace_back(argv[i]);
        }
        return out;
    }
    for (int i = 0; i < n; i++) {
        out.push_back(win::narrow(wide_args[i]));
    }
    LocalFree(wide_args);
    return out;
}

// Nothing to set up: Windows has no SIGPIPE.
void init_runtime() {}

} // namespace platform

#ifdef WHISKER_TESTS
#include "test.hpp"

TEST_CASE("only_web_links_open") {
    using platform::is_web_url;
    CHECK(is_web_url("https://github.com/Emlynix/whisker"));
    CHECK(!is_web_url("file:///C:/Windows/System32/calc.exe"));
    CHECK(!is_web_url(R"(C:\Windows\notepad.exe)"));
    CHECK(!is_web_url("https://x.y/a b"));
}

TEST_CASE("os_version_names_windows_and_build") {
    const std::string v = platform::os_version();
    CHECK(v.starts_with("Windows 1"));
    const std::string_view b = std::string_view(v).substr(v.rfind(' ') + 1);
    uint32_t n = 0;
    const auto [end, ec] = std::from_chars(b.data(), b.data() + b.size(), n);
    CHECK((ec == std::errc{} && end == b.data() + b.size() && !b.empty()));
}
#endif
