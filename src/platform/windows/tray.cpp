// Notification-area icon via `Shell_NotifyIconW`, showing the battery
// glyph of `::tray`.
#include "i18n.hpp"
#include "tray.hpp"

#include "platform/windows/internal.hpp"

#include <shellapi.h>

#include <string>
#include <vector>

namespace platform::tray {

namespace {

using ::i18n::T;
using ::i18n::tr;
using ::tray::ICON_SIZE;
using ::tray::Level;
using ::tray::TrayAction;
using win::wide;

constexpr UINT ICON_ID = 1;
constexpr UINT_PTR MENU_OPEN = 1;
constexpr UINT_PTR MENU_QUIT = 2;
constexpr UINT_PTR MENU_ABOUT = 3;
// Id of the first profile in the menu; the others follow.
constexpr UINT_PTR MENU_PROFILE = 100;

thread_local HICON ICON = nullptr;
thread_local Level LEVEL = ::tray::level::Offline{};
// Profile names for the menu and the active one's index.
thread_local std::pair<std::vector<std::string>, size_t> PROFILES;

NOTIFYICONDATAW data(HWND hwnd) {
    NOTIFYICONDATAW d = {};
    d.cbSize = sizeof(NOTIFYICONDATAW);
    d.hWnd = hwnd;
    d.uID = ICON_ID;
    return d;
}

// Copies `tip` into a fixed UTF-16 field, cut to fit, NUL-terminated.
template <size_t N>
void copy_tip(wchar_t (&dst)[N], std::string_view tip) {
    const std::wstring w = wide(tip);
    const size_t len = std::min(w.size(), N - 1);
    std::copy_n(w.data(), len, dst);
    dst[len] = 0;
}

void replace_icon(HICON icon) {
    const HICON old = std::exchange(ICON, icon);
    if (old != nullptr) {
        DestroyIcon(old);
    }
}

// A name as menu text: `&` would underline the next letter.
std::string plain_label(std::string_view name) {
    std::string out;
    for (const char c : name) {
        if (c == '&') {
            out += "&&";
            continue;
        }
        out += c;
    }
    return out;
}

// Appends "Profile ▸" with the profiles, the active one marked. Returns
// how many it lists.
size_t profile_menu(HMENU m) {
    const auto [names, active] = PROFILES;
    if (names.empty()) {
        return 0;
    }
    const std::wstring title = wide(tr(T::Profile));
    const HMENU sub = CreatePopupMenu();
    for (size_t i = 0; i < names.size(); i++) {
        const std::wstring label = wide(plain_label(names[i]));
        AppendMenuW(sub, MF_STRING, MENU_PROFILE + i, label.c_str());
    }
    const UINT first = static_cast<UINT>(MENU_PROFILE), last = static_cast<UINT>(MENU_PROFILE + names.size() - 1);
    CheckMenuRadioItem(sub, first, last, static_cast<UINT>(MENU_PROFILE + active), MF_BYCOMMAND);
    // The parent menu owns the list: destroyed with it.
    AppendMenuW(m, MF_POPUP, reinterpret_cast<UINT_PTR>(sub), title.c_str());
    return names.size();
}

// A single click only passes by (the tooltip tells the battery); as
// with other tray icons, the window takes a double click.
bool opens(UINT event) {
    return event == WM_LBUTTONDBLCLK || event == NIN_BALLOONUSERCLICK;
}

std::optional<TrayAction> menu(HWND hwnd) {
    const std::wstring open = wide(tr(T::TrayOpen)), about = wide(tr(T::About)), quit = wide(tr(T::TrayQuit));
    const HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, MENU_OPEN, open.c_str());
    AppendMenuW(m, MF_STRING, MENU_ABOUT, about.c_str());
    const size_t count = profile_menu(m);
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, MENU_QUIT, quit.c_str());

    POINT pt = {0, 0};
    GetCursorPos(&pt);
    // Required so the menu closes when clicking elsewhere.
    SetForegroundWindow(hwnd);
    const BOOL cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, nullptr);
    PostMessageW(hwnd, WM_NULL, 0, 0);
    DestroyMenu(m);

    const UINT_PTR id = static_cast<UINT_PTR>(cmd);
    switch (id) {
    case MENU_OPEN:
        return ::tray::tray_action::Open{};
    case MENU_ABOUT:
        return ::tray::tray_action::About{};
    case MENU_QUIT:
        return ::tray::tray_action::Quit{};
    default:
        break;
    }
    if (id >= MENU_PROFILE && id < MENU_PROFILE + count) {
        return ::tray::tray_action::Profile{id - MENU_PROFILE};
    }
    return std::nullopt;
}

// Turns the battery glyph into an icon.
HICON draw(const Level& level) {
    const std::vector<uint32_t> px = ::tray::glyph(level);
    const int size = static_cast<int>(ICON_SIZE);

    // 32-bit BGRA color bitmap; alpha drives transparency, the mask is unused.
    const HBITMAP color = CreateBitmap(size, size, 1, 32, px.data());
    const std::vector<uint8_t> mask_bits(ICON_SIZE * ICON_SIZE / 8, 0);
    const HBITMAP mask = CreateBitmap(size, size, 1, 1, mask_bits.data());
    ICONINFO info = {};
    info.fIcon = TRUE;
    info.xHotspot = 0;
    info.yHotspot = 0;
    info.hbmMask = mask;
    info.hbmColor = color;
    const HICON icon = CreateIconIndirect(&info);
    DeleteObject(color);
    DeleteObject(mask);
    return icon;
}

} // namespace

// The menu's profile list; none hides it.
void set_profiles(std::span<const std::string> names, size_t active) {
    PROFILES = {std::vector<std::string>(names.begin(), names.end()), active};
}

// Adds the icon; call again after Explorer restarts.
void add(HWND hwnd, std::string_view tip) {
    const HICON icon = draw(LEVEL);
    NOTIFYICONDATAW d = data(hwnd);
    d.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE;
    d.uCallbackMessage = WM_TRAY;
    d.hIcon = icon;
    copy_tip(d.szTip, tip);
    Shell_NotifyIconW(NIM_ADD, &d);
    replace_icon(icon);
}

void update(HWND hwnd, Level level, std::string_view tip) {
    LEVEL = level;
    const HICON icon = draw(level);
    NOTIFYICONDATAW d = data(hwnd);
    d.uFlags = NIF_ICON | NIF_TIP;
    d.hIcon = icon;
    copy_tip(d.szTip, tip);
    Shell_NotifyIconW(NIM_MODIFY, &d);
    replace_icon(icon);
}

// Balloon (a toast on Windows 10/11) next to the icon; a click on it
// comes back as `TrayAction::Open`.
void notify(HWND hwnd, std::string_view title, std::string_view text) {
    NOTIFYICONDATAW d = data(hwnd);
    d.uFlags = NIF_INFO;
    d.dwInfoFlags = NIIF_INFO;
    copy_tip(d.szInfoTitle, title);
    copy_tip(d.szInfo, text);
    Shell_NotifyIconW(NIM_MODIFY, &d);
}

void remove(HWND hwnd) {
    NOTIFYICONDATAW d = data(hwnd);
    Shell_NotifyIconW(NIM_DELETE, &d);
    replace_icon(nullptr);
}

// Handles `WM_TRAY`: a double click or a click on our notification
// opens, right click shows the menu.
std::optional<TrayAction> on_message(HWND hwnd, LPARAM lparam) {
    const UINT event = static_cast<UINT>(lparam & 0xFFFF);
    if (opens(event)) {
        return ::tray::tray_action::Open{};
    }
    if (event == WM_RBUTTONUP) {
        return menu(hwnd);
    }
    return std::nullopt;
}

} // namespace platform::tray

#ifdef WHISKER_TESTS
#include "test.hpp"

namespace platform::tray {
namespace {

TEST_CASE("a_profile_name_is_no_menu_mnemonic") {
    CHECK_EQ(plain_label("R&D"), "R&&D");
    CHECK_EQ(plain_label("FPS"), "FPS");
}

TEST_CASE("the_window_opens_on_a_double_click_only") {
    CHECK(opens(WM_LBUTTONDBLCLK));
    CHECK(opens(NIN_BALLOONUSERCLICK));
    // Issue #6: a single click opened it by accident.
    CHECK(!opens(WM_LBUTTONUP));
    CHECK(!opens(WM_LBUTTONDOWN));
}

} // namespace
} // namespace platform::tray
#endif
