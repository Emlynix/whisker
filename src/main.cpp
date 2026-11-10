// Whisker: lightweight control app for gaming mice (first: White Shark Lionel).
// Sets DPI and polling rate, shows battery and usage statistics, lives
// in the notification area.
//
// Rust `#![windows_subsystem = "windows"]`: CMake builds a WIN32 program
// whose entry point is still `main`.
#include "main.hpp"

#ifndef WHISKER_TESTS

#include <algorithm>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#include "app.hpp"
#include "i18n.hpp"
#include "platform/platform.hpp"
#include "store.hpp"
#include "update.hpp"

int main(int argc, char** argv) {
    platform::init_runtime();
    const std::vector<std::string> args = platform::args(argc, argv);
    const auto has = [&](std::string_view a) { return std::ranges::any_of(args, [&](const std::string& x) { return x == a; }); };

    store::migrate_old_dir();
    const auto lang = store::load_config().lang;
    i18n::set_lang(lang ? *lang : i18n::system_lang());

    if (has(platform::UNINSTALL_ARG)) {
        platform::install::uninstall(platform::Origin::External);
        return 0;
    }

    // Fresh install or update: the previous process is still exiting.
    const bool handover = has(platform::INSTALLED_ARG) || has(platform::UPDATED_ARG);
    const platform::Claim claim = handover ? platform::Claim::WaitForExit : platform::Claim::Now;
    // Demo mode runs next to the installed app.
    if (!platform::demo() && platform::single::claim(claim) == platform::Instance::AlreadyRunning) {
        return 0;
    }
    update::cleanup();

    if (has(platform::AUTOSTART_ON_ARG)) {
        platform::autostart::set(platform::Autostart::On);
    }
    if (has(platform::AUTOSTART_OFF_ARG)) {
        platform::autostart::set(platform::Autostart::Off);
    }

    const app::StartMode mode = has(platform::TRAY_ARG) ? app::StartMode::Hidden : app::StartMode::Visible;
    app::run(mode);

    // As Rust: the process ends without waiting for its threads (mouse
    // service, scans, statistics hook) and without running destructors of
    // statics they may still use. Settings and statistics are saved by now.
    // _Exit, not quick_exit: MinGW's runtime has no quick_exit.
    std::_Exit(EXIT_SUCCESS);
}

#endif // WHISKER_TESTS
