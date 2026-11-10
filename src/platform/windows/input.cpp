// Raw Input hook for usage statistics: every mouse report of every
// device, even while the window is unfocused, on its own thread.
#include "platform/platform.hpp"
#include "stats.hpp"

#include "platform/windows/internal.hpp"

#include <atomic>
#include <thread>
#include <vector>

#include "util.hpp"

namespace platform::input {

namespace {

using ::stats::MouseInput;

constexpr USHORT MOUSE_DESKTOP = 0x01;
constexpr USHORT USAGE_MOUSE = 0x02;
// Rust `MOUSE_MOVE_ABSOLUTE` is the <windows.h> macro of the same value (0x01).

constexpr USHORT BTN_LEFT = 0x0001;
constexpr USHORT BTN_RIGHT = 0x0004;
constexpr USHORT BTN_MIDDLE = 0x0010;
constexpr USHORT BTN_4 = 0x0040;
constexpr USHORT BTN_5 = 0x0100;
constexpr USHORT BTN_WHEEL = 0x0400;

using Handler = void (*)(const MouseInput&);

// Rust `OnceLock`: the first `start` wins.
std::atomic<Handler> HANDLER{nullptr};

std::optional<RAWINPUT> read_raw(LPARAM lp) {
    RAWINPUT raw = {};
    UINT size = sizeof(RAWINPUT);
    const UINT header = sizeof(RAWINPUTHEADER);
    const UINT n = GetRawInputData(reinterpret_cast<HRAWINPUT>(lp), RID_INPUT, &raw, &size, header);

    if (n == static_cast<UINT>(-1) || raw.header.dwType != RIM_TYPEMOUSE) {
        return std::nullopt;
    }
    return raw;
}

MouseInput decode(const RAWINPUT& raw) {
    const RAWMOUSE& m = raw.data.mouse;
    const USHORT flags = m.usButtonFlags;
    const bool relative = (m.usFlags & MOUSE_MOVE_ABSOLUTE) == 0;
    MouseInput in;
    in.dev = reinterpret_cast<size_t>(raw.header.hDevice);
    in.left = (flags & BTN_LEFT) != 0;
    in.right = (flags & BTN_RIGHT) != 0;
    in.middle = (flags & BTN_MIDDLE) != 0;
    in.side = (flags & (BTN_4 | BTN_5)) != 0;
    in.wheel = (flags & BTN_WHEEL) != 0;
    in.dx = relative ? m.lLastX : 0;
    in.dy = relative ? m.lLastY : 0;
    return in;
}

LRESULT CALLBACK wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_INPUT) {
        const auto input = read_raw(lp);
        const Handler on = HANDLER.load();
        if (input && on != nullptr) {
            on(decode(*input));
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void listen() {
    // Rust names the thread "rawinput".
    SetThreadDescription(GetCurrentThread(), L"rawinput");
    const auto hwnd = win::message_window("WhiskerRawInput", wndproc);
    if (!hwnd) {
        return;
    }

    // INPUTSINK: receive mouse input even when our window is not focused.
    RAWINPUTDEVICE dev = {};
    dev.usUsagePage = MOUSE_DESKTOP;
    dev.usUsage = USAGE_MOUSE;
    dev.dwFlags = RIDEV_INPUTSINK;
    dev.hwndTarget = *hwnd;
    RegisterRawInputDevices(&dev, 1, sizeof(RAWINPUTDEVICE));
    win::pump_messages();
}

// Rust `str::to_uppercase` on the ASCII device name.
wchar_t upper(wchar_t c) {
    return c >= L'a' && c <= L'z' ? static_cast<wchar_t>(c - L'a' + L'A') : c;
}

} // namespace

// Starts the listener thread; `on` runs on it for each mouse report.
void start(void (*on)(const MouseInput&)) {
    Handler none = nullptr;
    HANDLER.compare_exchange_strong(none, on);
    std::thread(listen).detach();
}

// Device name contains `VID_xxxx` of the vendor.
bool has_vendor(size_t dev, uint16_t vid) {
    const HANDLE h = reinterpret_cast<HANDLE>(dev);
    UINT len = 0;
    GetRawInputDeviceInfoW(h, RIDI_DEVICENAME, nullptr, &len);
    std::vector<wchar_t> buf(static_cast<size_t>(len) + 1, L'\0');
    const UINT n = GetRawInputDeviceInfoW(h, RIDI_DEVICENAME, buf.data(), &len);
    if (n == static_cast<UINT>(-1)) {
        return false;
    }

    std::wstring name(buf.begin(), buf.end());
    for (wchar_t& c : name) {
        c = upper(c);
    }
    return name.find(win::wide(util::format("VID_%04X", static_cast<unsigned>(vid)))) != std::wstring::npos;
}

} // namespace platform::input
