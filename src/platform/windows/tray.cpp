// Notification-area icon via `Shell_NotifyIconW`, showing the battery
// glyph of `::tray`.
#include "i18n.hpp"
#include "tray.hpp"

#include "platform/windows/internal.hpp"

#include <shellapi.h>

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

thread_local HICON ICON = nullptr;
thread_local Level LEVEL = ::tray::level::Offline{};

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

std::optional<TrayAction> menu(HWND hwnd) {
    const std::wstring open = wide(tr(T::TrayOpen)), about = wide(tr(T::About)), quit = wide(tr(T::TrayQuit));
    const HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, MENU_OPEN, open.c_str());
    AppendMenuW(m, MF_STRING, MENU_ABOUT, about.c_str());
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, MENU_QUIT, quit.c_str());

    POINT pt = {0, 0};
    GetCursorPos(&pt);
    // Required so the menu closes when clicking elsewhere.
    SetForegroundWindow(hwnd);
    const BOOL cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, nullptr);
    PostMessageW(hwnd, WM_NULL, 0, 0);
    DestroyMenu(m);

    switch (static_cast<UINT_PTR>(cmd)) {
    case MENU_OPEN:
        return TrayAction::Open;
    case MENU_ABOUT:
        return TrayAction::About;
    case MENU_QUIT:
        return TrayAction::Quit;
    default:
        return std::nullopt;
    }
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

// Handles `WM_TRAY`: left click or a click on our notification opens,
// right click shows the menu.
std::optional<TrayAction> on_message(HWND hwnd, LPARAM lparam) {
    switch (static_cast<UINT>(lparam & 0xFFFF)) {
    case WM_LBUTTONUP:
    case NIN_BALLOONUSERCLICK:
        return TrayAction::Open;
    case WM_RBUTTONUP:
        return menu(hwnd);
    default:
        return std::nullopt;
    }
}

} // namespace platform::tray
