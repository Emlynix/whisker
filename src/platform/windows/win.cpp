// Small Win32 helpers shared by platform modules.
#include "platform/windows/internal.hpp"

#include <knownfolders.h>
#include <shlobj.h>

namespace platform::win {

namespace {

// Rust `encode_wide` / `from_utf16_lossy` sizes are `int` in the Win32 API.
constexpr size_t INT_LIMIT = 0x7FFF'FFFF;

} // namespace

// Known folder from the shell (not env vars, which any parent process can
// fake). Only absolute paths are returned.
std::optional<std::filesystem::path> known_folder(Folder f) {
    const KNOWNFOLDERID* id = nullptr;
    switch (f) {
    case Folder::LocalAppData:
        id = &FOLDERID_LocalAppData;
        break;
    case Folder::RoamingAppData:
        id = &FOLDERID_RoamingAppData;
        break;
    case Folder::StartPrograms:
        id = &FOLDERID_Programs;
        break;
    }
    PWSTR p = nullptr;
    const HRESULT hr = SHGetKnownFolderPath(*id, 0, nullptr, &p);
    if (hr != 0 || p == nullptr) {
        return std::nullopt;
    }

    const std::string s = narrow(std::wstring_view(p));
    CoTaskMemFree(p);

    std::filesystem::path path = to_path(s);
    if (!path.is_absolute()) {
        return std::nullopt;
    }
    return path;
}

// `C:\Windows\System32`, for running system tools by full path.
std::optional<std::filesystem::path> system_dir() {
    wchar_t buf[260] = {};
    const size_t n = GetSystemDirectoryW(buf, static_cast<UINT>(std::size(buf)));
    if (n == 0 || n >= std::size(buf)) {
        return std::nullopt;
    }
    return to_path(narrow(std::wstring_view(buf, n)));
}

// UTF-16 string for Win32 calls; `c_str()` is the NUL-terminated form.
std::wstring wide(std::string_view s) {
    if (s.empty() || s.size() > INT_LIMIT) {
        return {};
    }
    const int len = static_cast<int>(s.size());
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), len, nullptr, 0);
    if (n <= 0) {
        return {};
    }
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), len, out.data(), n);
    return out;
}

// Rust `String::from_utf16_lossy`: lone surrogates become U+FFFD.
std::string narrow(std::wstring_view s) {
    if (s.empty() || s.size() > INT_LIMIT) {
        return {};
    }
    const int len = static_cast<int>(s.size());
    const int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), len, nullptr, 0, nullptr, nullptr);
    if (n <= 0) {
        return {};
    }
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), len, out.data(), n, nullptr, nullptr);
    return out;
}

// Rust `path.display()`.
std::string display(const std::filesystem::path& p) {
    return narrow(p.native());
}

// A path from UTF-8 text.
std::filesystem::path to_path(std::string_view s) {
    return std::filesystem::path(wide(s));
}

// Creates a hidden message-only window with the given window procedure.
std::optional<HWND> message_window(std::string_view cls, WNDPROC proc) {
    const std::wstring name = wide(cls);
    const HMODULE module = GetModuleHandleW(nullptr);
    WNDCLASSW wc = {};
    wc.lpfnWndProc = proc;
    wc.hInstance = module;
    wc.lpszClassName = name.c_str();
    RegisterClassW(&wc);

    const HWND hwnd = CreateWindowExW(0, name.c_str(), name.c_str(), 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, module, nullptr);
    if (hwnd == nullptr) {
        return std::nullopt;
    }
    return hwnd;
}

// Runs a message loop on the current thread until WM_QUIT.
void pump_messages() {
    MSG msg = {};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        DispatchMessageW(&msg);
    }
}

// Rust `make_command_line` + `append_arg`: the program always quoted, each
// argument quoted when it holds a space or tab or is empty.
std::wstring command_line(const std::filesystem::path& exe, std::span<const std::string_view> args) {
    std::wstring cmd = L"\"" + exe.native() + L"\"";
    for (std::string_view a : args) {
        cmd.push_back(L' ');
        const bool quote = a.empty() || a.find_first_of(" \t") != std::string_view::npos;
        if (quote) {
            cmd.push_back(L'"');
        }

        size_t backslashes = 0;
        for (wchar_t x : wide(a)) {
            if (x == L'\\') {
                backslashes += 1;
            } else {
                // n+1 backslashes make 2n+1 before an inner quote.
                if (x == L'"') {
                    cmd.append(backslashes + 1, L'\\');
                }
                backslashes = 0;
            }
            cmd.push_back(x);
        }

        // n backslashes make 2n before the closing quote.
        if (quote) {
            cmd.append(backslashes, L'\\');
            cmd.push_back(L'"');
        }
    }
    return cmd;
}

// Rust `Command::spawn`: CreateProcessW, not waited for, handles closed.
bool start_process(const std::filesystem::path& exe, std::wstring line, const std::filesystem::path* dir, DWORD flags) {
    STARTUPINFOW si = {};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi = {};
    const wchar_t* cwd = dir != nullptr ? dir->c_str() : nullptr;
    const BOOL ok = CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, FALSE, flags | CREATE_UNICODE_ENVIRONMENT, nullptr, cwd, &si, &pi);
    if (ok == 0) {
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

} // namespace platform::win
