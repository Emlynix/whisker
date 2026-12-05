// Platform shell: one Win32 window painted by `gfx`, the message loop,
// DPI scaling, mouse input and the tray icon. Mouse input goes through
// `shell::Pointer`, whose `Act`s are handed to `Hooks`.
// Knows nothing about the mouse or the app's state.
//
// Core headers before <windows.h>: its macros (MB_RIGHT, MOD_SHIFT, ...)
// would rewrite their constants.
#include "platform/platform.hpp"
#include "shell.hpp"
#include "tray.hpp"
#include "whisker.hpp"

#include "platform/windows/internal.hpp"

#include <dwmapi.h>

#include <atomic>
#include <cstring>
#include <mutex>
#include <vector>

#include "util.hpp"

namespace platform::window {

namespace {

using ::gfx::Color;
using ::shell::Hooks;
using ::shell::KeyEvent;
using ::shell::Mods;
using ::shell::Phase;
using ::shell::Pointer;
using win::wide;
using Gfx = ::platform::gfx::Gfx;

constexpr std::string_view CLASS = "WhiskerWindow";
constexpr UINT WM_WAKE = WM_APP + 1;
// Rust `WM_MOUSELEAVE` (0x02A3) is the <windows.h> macro of the same value.
constexpr float BASE_DPI = 96.0f;
constexpr DWORD DWMWA_USE_IMMERSIVE_DARK_MODE_ = 20;
// Exe icon resource id set by `whisker.rc`.
constexpr WORD ICON_RESOURCE = 1;
constexpr DWORD STYLE = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;

struct Shell {
    Gfx gfx;
    Hooks hooks;
    Pointer pointer;
    float scale = 1.0f;
    bool tracking = false;
};

// Rust `thread_local! RefCell<Option<Shell>>`: `BORROWED` stands for the
// RefCell flag, so a re-entrant message (sent while a hook runs) finds no
// shell instead of a second mutable reference.
thread_local std::optional<Shell> SHELL;
thread_local bool BORROWED = false;

std::atomic<HWND> HWND_MAIN{nullptr};
std::mutex QUEUE_LOCK;
std::vector<util::Job> QUEUE;
std::atomic<UINT> TASKBAR_CREATED{0};

HWND hwnd() {
    return HWND_MAIN.load(std::memory_order_relaxed);
}

// Rust `with_shell`: runs `f` on the shell unless there is none or it is
// borrowed already. Returns `f`'s value (`bool` ran-or-not for void).
template <class F>
auto with_shell(F f) {
    using R = std::invoke_result_t<F&, Shell&>;
    struct Borrow {
        Borrow() {
            BORROWED = true;
        }
        ~Borrow() {
            BORROWED = false;
        }
    };

    if constexpr (std::is_void_v<R>) {
        if (BORROWED || !SHELL) {
            return false;
        }
        const Borrow b;
        f(*SHELL);
        return true;
    } else {
        if (BORROWED || !SHELL) {
            return std::optional<R>();
        }
        const Borrow b;
        return std::optional<R>(f(*SHELL));
    }
}

// One 32-bit DWM window attribute; false if Windows refuses it.
bool dwm_set(DWORD attr, uint32_t v) {
    return DwmSetWindowAttribute(hwnd(), attr, &v, sizeof(uint32_t)) == S_OK;
}

// `0xRRGGBB` -> COLORREF `0x00BBGGRR`.
uint32_t colorref(Color c) {
    const uint32_t v = c._0;
    return ((v & 0xFF) << 16) | (v & 0xFF00) | ((v >> 16) & 0xFF);
}

// Sizes the window to `w` x `h` DIPs, centered on the work area. There
// is no frame to add: the client area is the whole window (`WM_NCCALCSIZE`).
void place(HWND h, float w, float hgt, UINT dpi) {
    const float s = static_cast<float>(dpi) / BASE_DPI;
    const RECT r = {0, 0, util::to_int<LONG>(w * s), util::to_int<LONG>(hgt * s)};
    RECT work = {};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);

    const int ww = r.right - r.left, wh = r.bottom - r.top;
    const int x = work.left + ((work.right - work.left) - ww) / 2;
    const int y = work.top + ((work.bottom - work.top) - wh) / 2;
    SetWindowPos(h, nullptr, x, y, ww, wh, SWP_NOZORDER | SWP_NOACTIVATE);
}

// Returns unused pages to the OS so the tray-only app stays small.
void trim_memory() {
    SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
}

// Frees the drawing objects once the window is gone. They must not wait for
// the thread-local destructor at process exit: Direct2D then destroys its
// software rasterizer after the thread pool it schedules on has been shut
// down, and the resulting exception kills an otherwise clean exit.
void free_shell() {
    if (BORROWED || !SHELL) {
        return;
    }
    Shell shell = std::move(*SHELL);
    SHELL.reset();
    shell.gfx.release();
}

// `WM_NCHITTEST`: the empty part of the app's title bar is the caption
// (Windows then moves the window itself), the rest is client area.
LRESULT hit_test(HWND h, LPARAM lp) {
    POINT pt = {static_cast<int16_t>(lp & 0xFFFF), static_cast<int16_t>((lp >> 16) & 0xFFFF)};
    ScreenToClient(h, &pt);
    const bool caption =
        with_shell([&](Shell& s) { return s.pointer.caption_at(static_cast<float>(pt.x) / s.scale, static_cast<float>(pt.y) / s.scale); })
            .value_or(false);
    return caption ? HTCAPTION : HTCLIENT;
}

std::pair<float, float> mouse_pos(const Shell& s, LPARAM lp) {
    const float x = static_cast<float>(static_cast<int16_t>(lp & 0xFFFF));
    const float y = static_cast<float>(static_cast<int16_t>((lp >> 16) & 0xFFFF));
    return {x / s.scale, y / s.scale};
}

void paint(HWND h) {
    PAINTSTRUCT ps = {};
    BeginPaint(h, &ps);
    RECT rc = {};
    GetClientRect(h, &rc);

    with_shell([&](Shell& s) {
        if (!s.gfx.begin(static_cast<uint32_t>(rc.right), static_cast<uint32_t>(rc.bottom))) {
            return;
        }
        std::vector<view::Hit> hits = s.hooks.draw(s.gfx, s.pointer.hot());
        s.pointer.set_hits(std::move(hits));
        s.gfx.end();
    });
    EndPaint(h, &ps);
}

// Hook call prepared inside `with_shell`, made after the borrow ends.
struct DragCall {
    void (*f)(view::Act, size_t, Phase);
    view::Act act;
    size_t v;
};

void on_move(HWND h, LPARAM lp) {
    std::optional<DragCall> call;
    with_shell([&](Shell& s) {
        if (!s.tracking) {
            TRACKMOUSEEVENT t = {sizeof(TRACKMOUSEEVENT), TME_LEAVE, h, 0};
            TrackMouseEvent(&t);
            s.tracking = true;
        }

        const auto [x, y] = mouse_pos(s, lp);
        const ::shell::Moved m = s.pointer.moved(x, y);
        if (const auto* d = std::get_if<::shell::moved::Drag>(&m)) {
            call = DragCall{s.hooks.drag, d->_0, d->_1};
        } else if (std::holds_alternative<::shell::moved::Redraw>(m)) {
            invalidate();
        }
    });
    if (call) {
        call->f(std::move(call->act), call->v, Phase::Move);
    }
}

// Wheel notches (120 units each, at least one) at the pointer, which
// the message gives in screen coordinates.
void on_wheel(HWND h, WPARAM wp, LPARAM lp) {
    constexpr int32_t NOTCH = 120;
    const int32_t delta = static_cast<int16_t>((wp >> 16) & 0xFFFF);
    const int32_t sign = (delta > 0) - (delta < 0);
    const int32_t notches = (delta < 0 ? -delta : delta) < NOTCH ? sign : delta / NOTCH;
    POINT p = {static_cast<int16_t>(lp & 0xFFFF), static_cast<int16_t>((lp >> 16) & 0xFFFF)};
    ScreenToClient(h, &p);
    struct Call {
        void (*f)(float, float, int32_t);
        float x;
        float y;
    };
    const auto call = with_shell([&](Shell& s) { return Call{s.hooks.wheel, static_cast<float>(p.x) / s.scale, static_cast<float>(p.y) / s.scale}; });
    if (!call) {
        return;
    }
    call->f(call->x, call->y, notches);
}

void on_down(HWND h, LPARAM lp) {
    std::optional<DragCall> call;
    with_shell([&](Shell& s) {
        const auto [x, y] = mouse_pos(s, lp);
        auto d = s.pointer.down(x, y);
        if (!d) {
            return;
        }
        SetCapture(h);
        call = DragCall{s.hooks.drag, std::move(d->first), d->second};
    });
    if (call) {
        call->f(std::move(call->act), call->v, Phase::Move);
    }
}

void on_up(LPARAM lp) {
    std::optional<DragCall> drag_call;
    std::optional<std::pair<void (*)(view::Act), view::Act>> click;
    with_shell([&](Shell& s) {
        const auto [x, y] = mouse_pos(s, lp);
        const ::shell::Released r = s.pointer.up(x, y);
        if (const auto* d = std::get_if<::shell::released::Drag>(&r)) {
            ReleaseCapture();
            drag_call = DragCall{s.hooks.drag, d->_0, d->_1};
        } else if (const auto* c = std::get_if<::shell::released::Click>(&r)) {
            click.emplace(s.hooks.act, c->_0);
        }
    });
    if (drag_call) {
        drag_call->f(std::move(drag_call->act), drag_call->v, Phase::Done);
    }
    if (click) {
        click->first(std::move(click->second));
    }
}

void on_key(UINT msg, WPARAM wp, LPARAM lp, bool& used) {
    constexpr LPARAM EXTENDED_BIT = LPARAM{1} << 24;
    constexpr LPARAM REPEAT_BIT = LPARAM{1} << 30;
    const bool down = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN;
    KeyEvent ev;
    ev.vk = static_cast<uint16_t>(wp);
    ev.down = down;
    ev.extended = (lp & EXTENDED_BIT) != 0;
    ev.repeat = down && (lp & REPEAT_BIT) != 0;
    const auto f = with_shell([](Shell& s) { return s.hooks.key; });
    used = f && (*f)(ev);
}

LRESULT CALLBACK wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    const UINT taskbar = TASKBAR_CREATED.load(std::memory_order_relaxed);
    switch (msg) {
    case WM_PAINT:
        paint(h);
        break;
    case WM_ERASEBKGND:
        return 1;
    case WM_MOUSEMOVE:
        on_move(h, lp);
        break;
    case WM_MOUSEWHEEL:
        on_wheel(h, wp, lp);
        break;
    // No system title bar or frame: the app draws the whole window.
    // The style keeps WS_CAPTION, so the taskbar, Win+arrows and the
    // minimize animation still treat it as a normal window.
    case WM_NCCALCSIZE:
        if (wp != 0) {
            return 0;
        }
        return DefWindowProcW(h, msg, wp, lp);
    case WM_NCHITTEST:
        return hit_test(h, lp);
    case WM_LBUTTONDOWN:
        on_down(h, lp);
        break;
    case WM_LBUTTONUP:
        on_up(lp);
        break;
    case WM_MOUSELEAVE:
        with_shell([](Shell& s) {
            s.tracking = false;
            s.pointer.leave();
        });
        invalidate();
        break;
    case WM_SETCURSOR: {
        if (static_cast<UINT>(lp & 0xFFFF) != HTCLIENT) {
            return DefWindowProcW(h, msg, wp, lp);
        }
        const bool hot = with_shell([](Shell& s) { return s.pointer.busy(); }).value_or(false);
        SetCursor(LoadCursorW(nullptr, hot ? IDC_HAND : IDC_ARROW));
        return 1;
    }
    case WM_SIZE: {
        const uint32_t w = static_cast<uint32_t>(lp & 0xFFFF), hgt = static_cast<uint32_t>((lp >> 16) & 0xFFFF);
        with_shell([&](Shell& s) { s.gfx.resize(w, hgt); });
        break;
    }
    case WM_DPICHANGED: {
        const uint32_t dpi = static_cast<uint32_t>((wp >> 16) & 0xFFFF);
        with_shell([&](Shell& s) {
            s.scale = static_cast<float>(dpi) / BASE_DPI;
            s.gfx.set_dpi(dpi);
        });
        const RECT& r = *reinterpret_cast<const RECT*>(lp);
        SetWindowPos(h, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
        break;
    }
    case WM_TIMER:
        if (const auto f = with_shell([](Shell& s) { return s.hooks.timer; })) {
            (*f)(wp);
        }
        break;
    case WM_WAKE: {
        std::vector<util::Job> jobs;
        {
            const std::lock_guard lock(QUEUE_LOCK);
            jobs = std::exchange(QUEUE, {});
        }
        for (auto& job : jobs) {
            job();
        }
        break;
    }
    case tray::WM_TRAY: {
        const auto a = tray::on_message(h, lp);
        const auto f = with_shell([](Shell& s) { return s.hooks.tray; });
        if (a && f) {
            (*f)(*a);
        }
        break;
    }
    case WM_CLOSE:
        // Closing only hides; the app stays in the tray with drawing memory freed.
        ShowWindow(h, SW_HIDE);
        with_shell([](Shell& s) { s.gfx.release(); });
        trim_memory();
        if (const auto f = with_shell([](Shell& s) { return s.hooks.hidden; })) {
            (*f)();
        }
        break;
    case WM_KEYDOWN:
    case WM_KEYUP:
    case WM_SYSKEYDOWN:
    case WM_SYSKEYUP: {
        bool used = false;
        on_key(msg, wp, lp, used);
        if (!used) {
            return DefWindowProcW(h, msg, wp, lp);
        }
        break;
    }
    case WM_ACTIVATE:
        if (static_cast<UINT>(wp & 0xFFFF) != WA_INACTIVE) {
            return DefWindowProcW(h, msg, wp, lp);
        }
        if (const auto f = with_shell([](Shell& s) { return s.hooks.focus_lost; })) {
            (*f)();
        }
        break;
    case WM_SETTINGCHANGE:
        if (const auto f = with_shell([](Shell& s) { return s.hooks.settings; })) {
            (*f)();
        }
        break;
    case WM_DESTROY:
        tray::remove(h);
        PostQuitMessage(0);
        break;
    default:
        if (msg == taskbar && msg != 0) {
            tray::add(h, APP_NAME);
            break;
        }
        return DefWindowProcW(h, msg, wp, lp);
    }
    return 0;
}

} // namespace

// Runs `f` on the UI thread (callable from any thread).
void post(util::Job f) {
    {
        const std::lock_guard lock(QUEUE_LOCK);
        QUEUE.push_back(std::move(f));
    }
    PostMessageW(hwnd(), WM_WAKE, 0, 0);
}

void invalidate() {
    InvalidateRect(hwnd(), nullptr, FALSE);
}

void show() {
    ShowWindow(hwnd(), IsIconic(hwnd()) != 0 ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(hwnd());
}

// The window is the foreground one.
bool is_active() {
    return GetForegroundWindow() == hwnd();
}

// Minimizes to the taskbar.
void minimize() {
    ShowWindow(hwnd(), SW_MINIMIZE);
}

// The app's close button: the same as the system's.
void close() {
    PostMessageW(hwnd(), WM_CLOSE, 0, 0);
}

void quit() {
    // Drawing objects go first, while the window they draw to still exists.
    free_shell();
    DestroyWindow(hwnd());
}

void set_timer(size_t id, uint32_t ms) {
    SetTimer(hwnd(), id, ms, nullptr);
}

void kill_timer(size_t id) {
    KillTimer(hwnd(), id);
}

// Title bar in the theme's colours. Windows 11 takes caption, text and
// border colours; Windows 10 refuses them and keeps the dark/light bar.
void set_title_colors(TitleColors c) {
    constexpr DWORD DWMWA_BORDER_COLOR_ = 34;
    constexpr DWORD DWMWA_CAPTION_COLOR_ = 35;
    constexpr DWORD DWMWA_TEXT_COLOR_ = 36;

    // Dark mode also picks light caption buttons, so set it everywhere.
    dwm_set(DWMWA_USE_IMMERSIVE_DARK_MODE_, c.shade == Shade::Dark ? 1u : 0u);
    if (!dwm_set(DWMWA_CAPTION_COLOR_, colorref(c.bg))) {
        return;
    }
    dwm_set(DWMWA_TEXT_COLOR_, colorref(c.text));
    dwm_set(DWMWA_BORDER_COLOR_, colorref(c.border));
}

Mods modifiers() {
    const auto down = [](int vk) { return GetKeyState(vk) < 0; };
    Mods m;
    m.ctrl = down(VK_CONTROL);
    m.shift = down(VK_SHIFT);
    m.alt = down(VK_MENU);
    m.win = down(VK_LWIN) || down(VK_RWIN);
    return m;
}

// Puts `text` on the clipboard as Unicode text; the window owns it.
bool set_clipboard(std::string_view text) {
    const std::wstring data = wide(text);
    const size_t units = data.size() + 1;
    const size_t bytes = units * sizeof(wchar_t);
    // No owner window: EmptyClipboard would leave the clipboard ownerless
    // and SetClipboardData would fail after the user's content is gone.
    if (hwnd() == nullptr) {
        return false;
    }

    // Prepare the text first, so a failed allocation never empties the
    // user's clipboard.
    const HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (mem == nullptr) {
        return false;
    }
    auto* dst = static_cast<wchar_t*>(GlobalLock(mem));
    if (dst == nullptr) {
        GlobalFree(mem);
        return false;
    }
    std::memcpy(dst, data.c_str(), bytes);
    GlobalUnlock(mem);

    if (OpenClipboard(hwnd()) == 0) {
        GlobalFree(mem);
        return false;
    }
    EmptyClipboard();
    // On success the clipboard owns the memory; free it only on failure.
    const bool ok = SetClipboardData(CF_UNICODETEXT, mem) != nullptr;
    if (!ok) {
        GlobalFree(mem);
    }
    CloseClipboard();
    return ok;
}

// Unicode text on the clipboard, at most `limit` UTF-16 units of it.
std::optional<std::string> clipboard_text(size_t limit) {
    if (OpenClipboard(hwnd()) == 0) {
        return std::nullopt;
    }
    const HANDLE mem = GetClipboardData(CF_UNICODETEXT);
    const auto* src = mem == nullptr ? nullptr : static_cast<const wchar_t*>(GlobalLock(mem));
    if (src == nullptr) {
        CloseClipboard();
        return std::nullopt;
    }

    // The block's size bounds the read: the text may lack its NUL.
    const size_t units = std::min(GlobalSize(mem) / sizeof(wchar_t), limit);
    const std::wstring_view all(src, units);
    const size_t end = std::min(all.find(wchar_t{0}), units);
    std::string text = win::narrow(all.substr(0, end));
    GlobalUnlock(mem);
    CloseClipboard();
    return text;
}

void set_tray(::tray::Level level, std::string_view tip) {
    tray::update(hwnd(), level, tip);
}

void set_tray_profiles(std::span<const std::string> names, size_t active) {
    tray::set_profiles(names, active);
}

// Shows a file dialog once the current message is handled, so the
// caller's state is free while the dialog runs its own message loop.
void ask_file(::shell::FileAsk ask, std::string_view title, std::string_view name, std::string_view ext,
              util::MoveFn<void(std::optional<std::filesystem::path>)> done) {
    post([ask, title = std::string(title), name = std::string(name), ext = std::string(ext), done = std::move(done)]() mutable {
        done(dialog::ask(hwnd(), ask, title, name, ext));
    });
}

// System notification from the tray icon; a click on it opens the window.
void notify(std::string_view title, std::string_view text) {
    tray::notify(hwnd(), title, text);
}

// Creates the (hidden) main window of `w` x `h` DIPs and the tray icon.
bool create(std::string_view title, float w, float h, Hooks hooks) {
    const std::wstring cls = wide(CLASS), caption = wide(title);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const HMODULE module = GetModuleHandleW(nullptr);
    WNDCLASSW wc = {};
    wc.lpfnWndProc = wndproc;
    wc.hInstance = module;
    wc.hIcon = LoadIconW(module, MAKEINTRESOURCEW(ICON_RESOURCE));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = cls.c_str();
    RegisterClassW(&wc);

    const HWND hw = CreateWindowExW(0, cls.c_str(), caption.c_str(), STYLE, CW_USEDEFAULT, CW_USEDEFAULT, 0, 0, nullptr, nullptr, module, nullptr);
    if (hw == nullptr) {
        return false;
    }
    HWND_MAIN.store(hw, std::memory_order_relaxed);
    TASKBAR_CREATED.store(RegisterWindowMessageW(L"TaskbarCreated"), std::memory_order_relaxed);

    const UINT dpi = GetDpiForWindow(hw);
    auto gfx = Gfx::new_(hw);
    if (!gfx) {
        return false;
    }
    gfx->set_dpi(dpi);
    const float scale = static_cast<float>(dpi) / BASE_DPI;
    SHELL.emplace(Shell{std::move(*gfx), hooks, Pointer{}, scale, false});

    // Sharp corners are part of the design; Windows 11 rounds by default.
    constexpr DWORD DWMWA_WINDOW_CORNER_PREFERENCE_ = 33;
    constexpr uint32_t DWMWCP_DONOTROUND_ = 1;
    DwmSetWindowAttribute(hw, DWMWA_WINDOW_CORNER_PREFERENCE_, &DWMWCP_DONOTROUND_, sizeof(uint32_t));
    place(hw, w, h, dpi);
    tray::add(hw, APP_NAME);
    return true;
}

void run() {
    win::pump_messages();
    free_shell();
}

} // namespace platform::window

#ifdef WHISKER_TESTS
#include "test.hpp"

#include <chrono>
#include <cstdlib>
#include <thread>

// The bug this covers only shows in a process that really exits: the
// drawing objects sat in a thread-local, so Direct2D destroyed its
// software rasterizer during process teardown, when the thread pool it
// schedules on is already gone (0xc000000d from ntdll, an Application
// Error in the event log). The test therefore runs `child_paints_and_exits`
// in a second process and reads that process' exit code.
//
// Both are ignored here: they create a real window and a tray icon.
// Run them with `--no-skip --test-case=exit_after_a_frame*`.

namespace platform::window {
namespace {

// Set only in the child, which paints a frame and then exits.
constexpr std::string_view CHILD_VAR = "WHISKER_EXIT_CHILD";
constexpr std::string_view CHILD_ARG = "--test-case=child_paints_and_exits";
// The child found no window to draw in, so there was nothing to check.
constexpr int SKIPPED = 7;
constexpr std::chrono::seconds CHILD_LIMIT{30};
constexpr std::chrono::milliseconds CHILD_POLL{100};

Hooks stubs() {
    Hooks h;
    h.draw = [](Gfx&, std::optional<view::Act>) { return std::vector<view::Hit>{}; };
    h.act = [](view::Act) {};
    h.drag = [](view::Act, size_t, Phase) {};
    h.wheel = [](float, float, int32_t) {};
    h.timer = [](size_t) {};
    h.tray = [](::tray::TrayAction) {};
    h.hidden = [] {};
    h.settings = [] {};
    h.key = [](KeyEvent) { return false; };
    h.focus_lost = [] {};
    return h;
}

// `post` from many threads while the UI thread drains the queue as on
// `WM_WAKE`: every job runs once, on the draining thread, and a job may
// post again. No window: the wake-ups go nowhere, the drain is called.
TEST_CASE("posted_jobs_run_once_on_the_ui_thread") {
    constexpr int PRODUCERS = 4;
    constexpr int JOBS = 2000;
    const DWORD ui = GetCurrentThreadId();
    std::atomic<int> ran{0};
    std::atomic<int> elsewhere{0};
    std::atomic<int> producing{PRODUCERS};
    const auto job = [&ran, &elsewhere, ui] {
        if (GetCurrentThreadId() != ui) {
            elsewhere.fetch_add(1);
        }
        ran.fetch_add(1);
    };

    std::vector<std::thread> producers;
    for (int p = 0; p < PRODUCERS; p++) {
        producers.emplace_back([&producing, job] {
            for (int j = 0; j < JOBS; j++) {
                post(job);
            }
            producing.fetch_sub(1);
        });
    }
    // A job that posts one more: the queue is not locked while jobs run.
    post([job] { post(job); });
    while (producing.load() > 0) {
        wndproc(nullptr, WM_WAKE, 0, 0);
    }
    for (std::thread& t : producers) {
        t.join();
    }
    wndproc(nullptr, WM_WAKE, 0, 0);
    wndproc(nullptr, WM_WAKE, 0, 0);

    CHECK_EQ(ran.load(), PRODUCERS * JOBS + 1);
    CHECK_EQ(elsewhere.load(), 0);
}

// A window that drew one frame, which is what makes Direct2D build the
// software render target the bug needs, then quits like the app does.
TEST_CASE("child_paints_and_exits" * doctest::skip()) {
    if (std::getenv(std::string(CHILD_VAR).c_str()) == nullptr) {
        return;
    }
    if (!create("Whisker test", 240.0f, 160.0f, stubs())) {
        std::exit(SKIPPED);
    }
    with_shell([](Shell& s) {
        s.gfx.begin(240, 160);
        s.gfx.end();
    });
    quit();
    run();
    // Ends the process from this thread, as the app's main does, so the
    // teardown that used to destroy the drawing objects is the one under test.
    std::exit(0);
}

TEST_CASE("exit_after_a_frame_releases_the_drawing" * doctest::skip()) {
    const auto exe = current_exe();
    CHECK(exe.has_value());
    if (!exe) {
        return;
    }
    // The child inherits the variable; the parent drops it right after.
    const std::wstring var = wide(CHILD_VAR);
    SetEnvironmentVariableW(var.c_str(), L"1");
    const std::string_view args[] = {"--no-skip", CHILD_ARG};
    std::wstring line = win::command_line(*exe, args);
    STARTUPINFOW si = {};
    si.cb = sizeof(STARTUPINFOW);
    PROCESS_INFORMATION pi = {};
    const BOOL spawned = CreateProcessW(exe->c_str(), line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi);
    SetEnvironmentVariableW(var.c_str(), nullptr);
    CHECK(spawned != 0);
    if (spawned == 0) {
        return;
    }
    CloseHandle(pi.hThread);

    // The child ends itself; a crash or a WER dialog would leave it alive,
    // so the wait is bounded.
    const auto started = std::chrono::steady_clock::now();
    while (WaitForSingleObject(pi.hProcess, 0) == WAIT_TIMEOUT) {
        if (std::chrono::steady_clock::now() - started > CHILD_LIMIT) {
            TerminateProcess(pi.hProcess, 1);
            break;
        }
        std::this_thread::sleep_for(CHILD_POLL);
    }
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    // Not 0 or SKIPPED: the drawing objects were still held when the process ended.
    CHECK((code == 0 || code == static_cast<DWORD>(SKIPPED)));
}

} // namespace
} // namespace platform::window
#endif
