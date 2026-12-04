// Whisker: lightweight control app for gaming mice (first: White Shark Lionel).
// Sets DPI and polling rate, shows battery and usage statistics, lives
// in the notification area.
//
// The whole app is this library; an executable only calls `run`. That
// lets another edition be built around the same code.
#include "whisker.hpp"

#include <algorithm>
#include <string>
#include <vector>

#include "app.hpp"
#include "edition.hpp"
#include "i18n.hpp"
#include "log.hpp"
#include "platform/platform.hpp"
#include "store.hpp"
#include "update.hpp"
#include "util.hpp"

namespace whisker {

namespace {

using platform::Autostart;
using platform::Claim;
using platform::Instance;
namespace autostart = platform::autostart;
namespace install = platform::install;
namespace single = platform::single;

// First line of a run in the log, e.g.
// `2026-11-10 Whisker 0.9.0, Windows 11 26200, installed`.
std::string log_header() {
    const auto [y, m, d] = platform::today();
    const char* copy = install::is_installed_copy() ? "installed" : "portable";
    return util::format("%lld-%02lld-%02lld %.*s %s, %s, %s", static_cast<long long>(y), static_cast<long long>(m), static_cast<long long>(d),
                        static_cast<int>(APP_NAME.size()), APP_NAME.data(), WHISKER_VERSION, platform::os_version().c_str(), copy);
}

// Crashes of the process go into the log. Rust also hooks panics; C++
// has none: a failed `util::must` aborts, which the platform handler
// below records like any other crash.
void crash_notes() {
    platform::crash::install();
}

} // namespace

// Runs the app with an edition attached to it (`edition`): the body
// of another executable's `main`.
void run_edition(std::unique_ptr<edition::Edition> edition, int argc, char** argv) {
    edition::attach(std::move(edition));
    run(argc, argv);
}

// Runs the app until it quits: the body of an executable's `main`.
void run(int argc, char** argv) {
    const std::vector<std::string> args = platform::args(argc, argv);
    const auto has = [&](std::string_view a) { return std::ranges::any_of(args, [&](const std::string& x) { return x == a; }); };

    store::migrate_old_dir();
    const auto lang = store::load_config().lang;
    i18n::set_lang(lang ? *lang : i18n::system_lang());

    if (has(platform::UNINSTALL_ARG)) {
        install::uninstall(platform::Origin::External);
        return;
    }

    // Fresh install or update: the previous process is still exiting.
    const bool handover = has(platform::INSTALLED_ARG) || has(platform::UPDATED_ARG);
    const Claim claim = handover ? Claim::WaitForExit : Claim::Now;
    // Demo mode runs next to the installed app.
    if (!platform::demo() && single::claim(claim) == Instance::AlreadyRunning) {
        return;
    }
    update::cleanup();

    const log_::Last last = log_::start(store::data_dir(), log_header());
    crash_notes();

    if (has(platform::AUTOSTART_ON_ARG)) {
        autostart::set(Autostart::On);
    }
    if (has(platform::AUTOSTART_OFF_ARG)) {
        autostart::set(Autostart::Off);
    }

    const app::StartMode mode = has(platform::TRAY_ARG) ? app::StartMode::Hidden : app::StartMode::Visible;
    app::run(mode, last);
    log_::exit();
}

} // namespace whisker
