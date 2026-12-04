// Per-user install, no admin rights needed:
//
//   %LOCALAPPDATA%\Programs\Whisker\Whisker.exe    the app
//   Start menu\Programs\Whisker.lnk                shortcut
//   HKCU\...\Uninstall\Whisker                     "Apps > Uninstall" entry
//                                                  -> Whisker.exe --uninstall
#include "i18n.hpp"
#include "whisker.hpp"
#include "platform/platform.hpp"
#include "store.hpp"

#include "platform/windows/internal.hpp"

#include <objbase.h>
#include <shobjidl.h>

#include <system_error>

#include "util.hpp"

namespace platform::install {

namespace {

using std::filesystem::path;
using win::Folder;
using win::known_folder;
using win::wide;

constexpr std::string_view EXE_NAME = "Whisker.exe";
constexpr std::string_view LINK_NAME = "Whisker.lnk";
constexpr std::string_view UNINSTALL_KEY = "Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Whisker";
constexpr std::string_view DISPLAY_NAME = "Whisker – mouse control";
// Rust `CREATE_NO_WINDOW` (0x0800_0000) is the <windows.h> macro of the same value.
// How long uninstall waits for a running instance to save and exit.
constexpr std::chrono::milliseconds QUIT_WAIT{5000};

std::optional<path> start_menu_link() {
    const auto dir = known_folder(Folder::StartPrograms);
    if (!dir) {
        return std::nullopt;
    }
    return *dir / win::to_path(LINK_NAME);
}

// Rust `io::Error` display: the system message and its code.
std::string os_error(DWORD code) {
    const std::string msg = std::system_category().message(static_cast<int>(code));
    return util::format("%s (os error %lu)", msg.c_str(), static_cast<unsigned long>(code));
}

std::string os_error(const std::error_code& ec) {
    return os_error(static_cast<DWORD>(ec.value()));
}

namespace shell_link {

// `.lnk` to `target` via IShellLinkW + IPersistFile.
bool create(const path& target, const path& link) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    win::Com<IShellLinkW> sl;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW, reinterpret_cast<void**>(sl.put())))) {
        return false;
    }
    if (FAILED(sl->SetPath(target.c_str()))) {
        return false;
    }
    if (FAILED(sl->SetIconLocation(target.c_str(), 0))) {
        return false;
    }
    if (FAILED(sl->SetDescription(wide("Whisker – mouse control").c_str()))) {
        return false;
    }

    win::Com<IPersistFile> pf;
    if (FAILED(sl->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(pf.put())))) {
        return false;
    }
    return SUCCEEDED(pf->Save(link.c_str(), TRUE));
}

} // namespace shell_link

void set_str(const std::wstring& key, std::string_view name, std::string_view value) {
    const std::wstring n = wide(name), v = wide(value);
    const DWORD bytes = static_cast<DWORD>((v.size() + 1) * 2);
    RegSetKeyValueW(HKEY_CURRENT_USER, key.c_str(), n.c_str(), REG_SZ, v.c_str(), bytes);
}

void set_dword(const std::wstring& key, std::string_view name, uint32_t value) {
    const std::wstring n = wide(name);
    RegSetKeyValueW(HKEY_CURRENT_USER, key.c_str(), n.c_str(), REG_DWORD, &value, 4);
}

void register_uninstall(const path& exe, const path& dir) {
    const std::wstring key = wide(UNINSTALL_KEY);
    const std::string exe_s = win::display(exe);
    std::error_code ec;
    const uintmax_t len = std::filesystem::file_size(exe, ec);
    const uint32_t size_kb = ec ? 0 : static_cast<uint32_t>(len / 1024);

    set_str(key, "DisplayName", DISPLAY_NAME);
    set_str(key, "DisplayIcon", exe_s + ",0");
    set_str(key, "DisplayVersion", WHISKER_VERSION);
    set_str(key, "Publisher", APP_NAME);
    set_str(key, "InstallLocation", win::display(dir));
    set_str(key, "UninstallString", "\"" + exe_s + "\" " + std::string(UNINSTALL_ARG));
    set_dword(key, "EstimatedSize", size_kb);
    set_dword(key, "NoModify", 1);
    set_dword(key, "NoRepair", 1);
}

bool confirm(std::string_view text) {
    const std::wstring t = wide(text), c = wide(APP_NAME);
    return MessageBoxW(nullptr, t.c_str(), c.c_str(), MB_YESNO | MB_ICONQUESTION) == IDYES;
}

// `cmd /C` line that waits ~2 s (ping), deletes `exe`, then removes `dir` if
// empty. `None` for relative paths or characters cmd would interpret
// (`%` expands variables, `"` ends quoting) — then nothing is deleted.
std::optional<std::string> cleanup_script(const path& sys, const path& exe, const path& dir) {
    const path* paths[] = {&sys, &exe, &dir};
    const auto unsafe_char = [](const path& p) { return win::display(p).find_first_of("%\"^!") != std::string::npos; };
    for (const path* p : paths) {
        if (!p->is_absolute() || unsafe_char(*p)) {
            return std::nullopt;
        }
    }

    const path ping = sys / win::to_path("ping.exe");
    const std::string inner = "\"" + win::display(ping) + "\" -n 3 127.0.0.1 >nul & del /f /q \"" + win::display(exe) + "\" & rmdir \"" +
                              win::display(dir) + "\"";
    // Outer quotes: cmd strips the first and last quote of a /C line.
    return "\"" + inner + "\"";
}

} // namespace

std::optional<path> install_dir() {
    const auto base = known_folder(Folder::LocalAppData);
    if (!base) {
        return std::nullopt;
    }
    return *base / win::to_path("Programs") / win::to_path(APP_NAME);
}

std::optional<path> installed_exe() {
    const auto dir = install_dir();
    if (!dir) {
        return std::nullopt;
    }
    return *dir / win::to_path(EXE_NAME);
}

// True when this process runs from the install folder.
bool is_installed_copy() {
    const auto cur = current_exe();
    const auto target = installed_exe();
    if (!cur || !target) {
        return false;
    }
    const auto canon = [](const path& p) {
        std::error_code ec;
        path c = std::filesystem::canonical(p, ec);
        return ec ? p : c;
    };
    return canon(*cur) == canon(*target);
}

// Copies the exe, adds Start menu + uninstall entries, optional autostart,
// then launches the installed copy. Caller must quit right after `Ok`.
std::expected<void, std::string> install(Autostart mode) {
    const auto dir = install_dir();
    if (!dir) {
        return std::unexpected(std::string("LocalAppData"));
    }
    const path exe = *dir / win::to_path(EXE_NAME);
    const auto cur = current_exe();
    if (!cur) {
        return std::unexpected(os_error(GetLastError()));
    }

    std::error_code ec;
    std::filesystem::create_directories(*dir, ec);
    if (ec) {
        return std::unexpected(os_error(ec));
    }
    std::filesystem::copy_file(*cur, exe, std::filesystem::copy_options::overwrite_existing, ec);
    if (ec) {
        return std::unexpected("Kopírovanie zlyhalo: " + os_error(ec));
    }

    if (const auto link = start_menu_link()) {
        shell_link::create(exe, *link);
    }
    register_uninstall(exe, *dir);

    // Autostart must point at the installed copy, so set it from there.
    const std::string_view arg = mode == Autostart::On ? AUTOSTART_ON_ARG : AUTOSTART_OFF_ARG;
    const std::string_view args[] = {INSTALLED_ARG, arg};
    if (!win::start_process(exe, win::command_line(exe, args), nullptr, 0)) {
        return std::unexpected(os_error(GetLastError()));
    }
    return {};
}

// Removes everything `install` created plus settings and statistics.
// Returns false when the user cancels.
bool uninstall(Origin origin) {
    if (!confirm(::i18n::tr(::i18n::T::UninstallConfirm))) {
        return false;
    }

    // Let a running instance save and exit before its files are removed.
    if (origin == Origin::External) {
        single::request_quit();
        single::wait_closed(QUIT_WAIT);
    }
    autostart::set(Autostart::Off);

    const std::wstring key = wide(UNINSTALL_KEY);
    RegDeleteTreeW(HKEY_CURRENT_USER, key.c_str());
    if (const auto link = start_menu_link()) {
        std::error_code ec;
        std::filesystem::remove(*link, ec);
    }
    ::store::remove_data();

    // The running exe can't delete itself: a detached shell deletes it and the
    // (then empty) folder after this process exits. Only our own exe is
    // deleted; `rmdir` without /s leaves the folder if anything else is in it.
    const auto sys = win::system_dir();
    const auto dir = install_dir();
    if (!sys || !dir) {
        return true;
    }
    const auto script = cleanup_script(*sys, *dir / win::to_path(EXE_NAME), *dir);
    if (!script) {
        return true;
    }
    // The script goes in raw: cmd.exe does not understand \" quote escaping.
    // /D: skip the user's cmd AutoRun hook.
    const path cmd = *sys / win::to_path("cmd.exe");
    const std::string_view args[] = {"/D", "/C"};
    win::start_process(cmd, win::command_line(cmd, args) + L" " + wide(*script), &*sys, CREATE_NO_WINDOW);
    return true;
}

} // namespace platform::install

#ifdef WHISKER_TESTS
#include "test.hpp"

namespace platform::install {
namespace {

TEST_CASE("cleanup_script_uses_full_paths_and_outer_quotes") {
    const auto s = util::must(cleanup_script(path(R"(C:\Windows\System32)"), path(R"(C:\Users\a\AppData\Local\Programs\Whisker\Whisker.exe)"),
                                             path(R"(C:\Users\a\AppData\Local\Programs\Whisker)")));
    CHECK_EQ(
        s,
        R"(""C:\Windows\System32\ping.exe" -n 3 127.0.0.1 >nul & del /f /q "C:\Users\a\AppData\Local\Programs\Whisker\Whisker.exe" & rmdir "C:\Users\a\AppData\Local\Programs\Whisker"")");
}

TEST_CASE("cleanup_script_rejects_cmd_metacharacters") {
    const path sys(R"(C:\Windows\System32)");
    CHECK(!cleanup_script(sys, path(R"(C:\Users\%x%\L.exe)"), path(R"(C:\Users\%x%)")).has_value());
    CHECK(!cleanup_script(sys, path(R"(C:\a"b\L.exe)"), path(R"(C:\a"b)")).has_value());
    CHECK(!cleanup_script(sys, path(R"(Programs\Whisker\L.exe)"), path(R"(Programs\Whisker)")).has_value());
}

} // namespace
} // namespace platform::install
#endif
