// Private helpers of the Windows backend (Rust `platform/windows/win.rs`
// and the `pub` items of private sibling modules such as `tray`). Only
// `src/platform/windows/*.cpp` include this header.
#pragma once

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "tray.hpp"

namespace shell {
enum class FileAsk;
}

namespace platform {

// ---- win (win.cpp) ----------------------------------------------------------

namespace win {

enum class Folder {
    LocalAppData,
    RoamingAppData,
    // Start menu `Programs` folder of the user.
    StartPrograms,
};

// Known folder from the shell (not env vars, which any parent process can
// fake). Only absolute paths are returned.
std::optional<std::filesystem::path> known_folder(Folder f);

// `C:\Windows\System32`, for running system tools by full path.
std::optional<std::filesystem::path> system_dir();

// UTF-16 string for Win32 calls; `c_str()` is the NUL-terminated form
// (Rust `wide` appends the 0 to the Vec).
std::wstring wide(std::string_view s);

// Rust `String::from_utf16_lossy`: lone surrogates become U+FFFD.
std::string narrow(std::wstring_view s);

// Rust `path.display()`.
std::string display(const std::filesystem::path& p);

// A path from UTF-8 text (std::filesystem would read `char` as the ANSI
// code page).
std::filesystem::path to_path(std::string_view s);

// Creates a hidden message-only window with the given window procedure.
std::optional<HWND> message_window(std::string_view cls, WNDPROC proc);

// Runs a message loop on the current thread until WM_QUIT.
void pump_messages();

// Rust `Command::new(exe).args(args)` command line: the program always
// quoted, each argument quoted only when it holds a space or tab or is
// empty (backslashes before a quote doubled, quotes escaped).
std::wstring command_line(const std::filesystem::path& exe, std::span<const std::string_view> args);

// Rust `Command::spawn` with the line from `command_line` (plus raw
// text): CreateProcessW, not waited for, handles closed.
bool start_process(const std::filesystem::path& exe, std::wstring line, const std::filesystem::path* dir, DWORD flags);

// RAII owner of one COM interface pointer: `Release` on drop.
template <class T>
class Com {
public:
    Com() = default;
    explicit Com(T* p) : p_(p) {}
    Com(const Com& o) : p_(o.p_) {
        if (p_ != nullptr) {
            p_->AddRef();
        }
    }
    Com(Com&& o) noexcept : p_(o.p_) {
        o.p_ = nullptr;
    }
    Com& operator=(Com o) noexcept {
        T* old = p_;
        p_ = o.p_;
        o.p_ = old;
        return *this;
    }
    ~Com() {
        reset();
    }

    void reset() {
        if (p_ != nullptr) {
            p_->Release();
            p_ = nullptr;
        }
    }

    T* get() const {
        return p_;
    }
    T* operator->() const {
        return p_;
    }
    explicit operator bool() const {
        return p_ != nullptr;
    }

    // Out parameter of a creating call; drops the old pointer first.
    T** put() {
        reset();
        return &p_;
    }

private:
    T* p_ = nullptr;
};

} // namespace win

// ---- tray (tray.cpp) --------------------------------------------------------

namespace tray {

// Message the shell sends to our window for icon clicks.
inline constexpr UINT WM_TRAY = WM_APP + 2;

// The menu's profile list; none hides it.
void set_profiles(std::span<const std::string> names, size_t active);

// Adds the icon; call again after Explorer restarts.
void add(HWND hwnd, std::string_view tip);

void update(HWND hwnd, ::tray::Level level, std::string_view tip);

// Balloon (a toast on Windows 10/11) next to the icon; a click on it
// comes back as `TrayAction::Open`.
void notify(HWND hwnd, std::string_view title, std::string_view text);

void remove(HWND hwnd);

// Handles `WM_TRAY`: a double click or a click on our notification
// opens, right click shows the menu.
std::optional<::tray::TrayAction> on_message(HWND hwnd, LPARAM lparam);

} // namespace tray

// ---- dialog (dialog.cpp) ----------------------------------------------------

// The system's "Open" and "Save as" dialogs (`comdlg32`).
namespace dialog {

// Asks for a file with the extension `ext`; `name` is the proposed file
// name. Blocks until the dialog closes; `None` if it was cancelled.
std::optional<std::filesystem::path> ask(HWND owner, ::shell::FileAsk ask, std::string_view title, std::string_view name,
                                         std::string_view ext);

} // namespace dialog

} // namespace platform
