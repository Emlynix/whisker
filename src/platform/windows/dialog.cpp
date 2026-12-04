// The system's "Open" and "Save as" dialogs (`comdlg32`).
// Core headers before <windows.h>: its macros would rewrite their constants.
#include "platform/platform.hpp"
#include "shell.hpp"
#include "whisker.hpp"

#include "platform/windows/internal.hpp"

#include <commdlg.h>

#include <algorithm>
#include <array>

namespace platform::dialog {

namespace {

using win::wide;

// Room for the chosen path, in UTF-16 units (long paths included).
constexpr size_t PATH_CHARS = 1024;

} // namespace

// Asks for a file with the extension `ext`; `name` is the proposed file
// name. Blocks until the dialog closes; `None` if it was cancelled.
std::optional<std::filesystem::path> ask(HWND owner, ::shell::FileAsk ask, std::string_view title, std::string_view name,
                                         std::string_view ext) {
    std::array<wchar_t, PATH_CHARS> file{};
    const std::wstring proposed = wide(name);
    std::copy_n(proposed.begin(), std::min(proposed.size(), PATH_CHARS - 1), file.begin());

    // "Whisker (*.ext)\0*.ext\0\0": one filter, closed by a second NUL.
    std::string spec;
    spec.append(APP_NAME).append(" (*.").append(ext).append(")");
    spec.push_back('\0');
    spec.append("*.").append(ext);
    spec.push_back('\0');
    const std::wstring filter = wide(spec);
    const std::wstring title_w = wide(title), ext_w = wide(ext);

    OPENFILENAMEW o = {};
    o.lStructSize = sizeof(OPENFILENAMEW);
    o.hwndOwner = owner;
    o.lpstrFilter = filter.c_str();
    o.lpstrFile = file.data();
    o.nMaxFile = static_cast<DWORD>(PATH_CHARS);
    o.lpstrTitle = title_w.c_str();
    o.lpstrDefExt = ext_w.c_str();
    // The process keeps its working directory whatever folder is browsed.
    o.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_HIDEREADONLY;

    // Every pointer in `o` outlives the call; `file` has `nMaxFile` units.
    BOOL chosen = FALSE;
    switch (ask) {
    case ::shell::FileAsk::Open:
        o.Flags |= OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
        chosen = GetOpenFileNameW(&o);
        break;
    case ::shell::FileAsk::Save:
        o.Flags |= OFN_OVERWRITEPROMPT;
        chosen = GetSaveFileNameW(&o);
        break;
    }
    if (chosen == 0) {
        return std::nullopt;
    }
    const size_t len = static_cast<size_t>(std::find(file.begin(), file.end(), L'\0') - file.begin());
    return win::to_path(win::narrow(std::wstring_view(file.data(), len)));
}

} // namespace platform::dialog
