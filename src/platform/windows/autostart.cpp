// Start with Windows via `HKCU\...\Run`. Launch line adds `--tray` so the
// app starts hidden in the notification area. Always points at the
// installed copy: a portable exe in e.g. Downloads never runs at login.
#include "platform/platform.hpp"

#include <system_error>
#include <vector>

#include "whisker.hpp"
#include "platform/windows/internal.hpp"
#include "util.hpp"

namespace platform::autostart {

namespace {

using win::wide;

constexpr std::string_view RUN_KEY = "Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr std::string_view VALUE_NAME = APP_NAME;
constexpr size_t MAX_LINE = 1024;

// `"C:\...\Programs\Whisker\Whisker.exe" --tray`, only if that exe exists.
std::optional<std::string> launch_line() {
    const auto exe = install::installed_exe();
    std::error_code ec;
    if (!exe || !std::filesystem::is_regular_file(*exe, ec)) {
        return std::nullopt;
    }
    return "\"" + win::display(*exe) + "\" " + std::string(TRAY_ARG);
}

std::optional<std::string> stored_line() {
    const std::wstring key = wide(RUN_KEY), name = wide(VALUE_NAME);
    std::vector<wchar_t> buf(MAX_LINE, L'\0');
    DWORD size = static_cast<DWORD>(buf.size() * sizeof(wchar_t));
    const LSTATUS r = RegGetValueW(HKEY_CURRENT_USER, key.c_str(), name.c_str(), RRF_RT_REG_SZ, nullptr, buf.data(), &size);
    if (r != ERROR_SUCCESS) {
        return std::nullopt;
    }
    return win::narrow(std::wstring_view(buf.data(), wcsnlen(buf.data(), buf.size())));
}

// Rust `str::eq_ignore_ascii_case`.
bool same_ascii_case(std::string_view a, std::string_view b) {
    return util::ascii_lower(a) == util::ascii_lower(b);
}

} // namespace

// True only when the Run entry points at our installed copy.
bool is_enabled() {
    const auto stored = stored_line();
    const auto ours = launch_line();
    if (!stored || !ours) {
        return false;
    }
    return same_ascii_case(*stored, *ours);
}

// `On` fails when the app is not installed.
bool set(Autostart mode) {
    const std::wstring key = wide(RUN_KEY), name = wide(VALUE_NAME);

    if (mode == Autostart::Off) {
        const LSTATUS r = RegDeleteKeyValueW(HKEY_CURRENT_USER, key.c_str(), name.c_str());
        return r == ERROR_SUCCESS;
    }

    const auto line = launch_line();
    if (!line) {
        return false;
    }
    const std::wstring data = wide(*line);
    const DWORD bytes = static_cast<DWORD>((data.size() + 1) * sizeof(wchar_t));
    const LSTATUS r = RegSetKeyValueW(HKEY_CURRENT_USER, key.c_str(), name.c_str(), REG_SZ, data.c_str(), bytes);
    return r == ERROR_SUCCESS;
}

} // namespace platform::autostart
