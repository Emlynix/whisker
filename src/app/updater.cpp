// Controller side of updates: when to check, what to show, install.
//
//   timer / About ──> thread: update::check() ──post──> on_checked
//        offer: status bar notice, one notification per version
//   Update ──> thread: download + verify + install ──post──> on_installed
//        Ok: quit (the new exe waits for this one)   Err: dialog with release page
#include "app/updater.hpp"

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "app/internal.hpp"
#include "edition.hpp"
#include "i18n.hpp"
#include "log.hpp"
#include "platform/platform.hpp"
#include "stats.hpp"
#include "store.hpp"
#include "update.hpp"
#include "view.hpp"

namespace app {

using i18n::fill;
using i18n::T;
using i18n::tr;
using ::update::Fail;
using ::update::Release;
using view::Dialog;
using view::Install;
using view::Offer;
using view::Probe;
using view::UpdateStep;
namespace window = platform::window;
using updater::Trigger;

namespace updater {

// What "Update" does here.
Install install_kind() {
    switch (platform::UPDATE_KIND) {
    case platform::UpdateKind::InPlace:
        return Install::InPlace;
    case platform::UpdateKind::ReleasePage:
        return Install::Page;
    }
    return Install::Page;
}

namespace {

// A daily check is due: switched on and a day since the last one (or
// the clock went back).
bool check_due(const store::AppConfig& cfg, uint64_t now) {
    return cfg.update_check && (now < cfg.update_checked || now - cfg.update_checked >= DAY_SECS);
}

} // namespace

} // namespace updater

// Timer and start: checks once a day while switched on.
void Controller::auto_check() {
    if (updater::check_due(cfg, ::stats::unix_now())) {
        start_check(Trigger::Auto);
    }
}

void Controller::start_check(Trigger t) {
    if (updates.checking || removed) {
        return;
    }
    // An edition updates from its own channel or not at all: the
    // open one would install the open build over it.
    std::optional<::update::Source> source;
    if (!::edition::attached()) {
        source = ::update::Source::open();
    } else if (const std::optional<::edition::Channel> channel = ::edition::channel()) {
        source = ::update::Source::of(*channel);
    }
    if (!source) {
        return;
    }
    updates.checking = true;
    if (t == Trigger::Manual) {
        view.update.probe = Probe::Checking;
    }
    std::thread([t, source = std::move(*source)] {
        std::expected<::update::Check, Fail> r = ::update::check(source);
        post([t, r](Controller& c) { c.on_checked(t, r); });
    }).detach();
}

void Controller::on_checked(Trigger t, std::expected<::update::Check, Fail> r) {
    updates.checking = false;
    // A failed check is retried at the next poll; an answer waits a day.
    if (r.has_value() && !removed) {
        cfg.update_checked = ::stats::unix_now();
        store::save_config(cfg);
    }
    std::string outcome = "failed";
    if (r.has_value()) {
        if (const auto* newer = std::get_if<::update::check_::Newer>(&*r)) {
            outcome = newer->_0.version.to_string() + " available";
        } else if (std::holds_alternative<::update::check_::Current>(*r)) {
            outcome = "up to date";
        } else {
            outcome = "no information";
        }
    }
    ::log_::log("update check: %s", outcome.c_str());
    Probe probe = Probe::Failed;
    if (r.has_value()) {
        if (auto* newer = std::get_if<::update::check_::Newer>(&*r)) {
            offer_update(std::move(newer->_0), t);
            probe = Probe::Available;
        } else if (std::holds_alternative<::update::check_::Current>(*r)) {
            probe = Probe::Current;
        }
    }
    // Background failures stay quiet.
    if (t == Trigger::Manual || probe != Probe::Failed) {
        view.update.probe = probe;
    }
    window::invalidate();
}

// Status bar notice unless skipped; a notification once per version.
void Controller::offer_update(Release rel, Trigger t) {
    std::string version = rel.version.to_string();
    const bool skipped = cfg.update_skip == version;
    Offer found{
        .version = version,
        .date = rel.date,
        .notes = ::view::note_lines(rel.notes),
        .cut = ::view::notes_cut(rel.notes),
    };
    if (view.update.offer != found && !updates.downloading) {
        view.update.step = UpdateStep::Ready;
    }
    view.update.offer = std::move(found);
    view.update.notice = !skipped;
    updates.release = std::move(rel);

    const bool announced = cfg.update_notified == version;
    if (t == Trigger::Manual || skipped || announced || removed) {
        return;
    }
    window::notify(tr(T::UpdateTitle), fill(tr(T::UpdateAvailable), {version}));
    cfg.update_notified = std::move(version);
    store::save_config(cfg);
}

void Controller::show_update() {
    if (view.update.offer) {
        view.dialog = Dialog::Update;
    }
}

// Downloads and installs off the UI thread; Linux opens the page.
void Controller::install_update() {
    if (updater::install_kind() == Install::Page) {
        const std::optional<::edition::Channel> channel = ::edition::channel();
        platform::open_url(channel ? channel->page : SITE_URL);
        return;
    }
    if (!updates.release || updates.downloading || removed) {
        return;
    }
    Release rel = *updates.release;
    updates.downloading = true;
    view.update.step = UpdateStep::Downloading;
    std::thread([rel = std::move(rel)] {
        std::expected<void, Fail> r =
            ::update::download(rel).and_then([&](const std::vector<uint8_t>& bytes) { return ::update::install(rel, bytes); });
        post([r](Controller& c) { c.on_installed(r); });
    }).detach();
}

// The new exe is in place and started: hand over. Else the error
// and the release page.
void Controller::on_installed(std::expected<void, Fail> r) {
    updates.downloading = false;
    if (r.has_value()) {
        stats.save();
        window::quit();
        return;
    }
    view.update.step = UpdateStep::Failed;
    if (!view.dialog) {
        view.dialog = Dialog::Update;
    }
    window::invalidate();
}

void Controller::skip_update() {
    if (!view.update.offer) {
        return;
    }
    cfg.update_skip = view.update.offer->version;
    store::save_config(cfg);
    view.update.notice = false;
    view.dialog = std::nullopt;
}

void Controller::toggle_update_auto() {
    cfg.update_check = !cfg.update_check;
    view.update.auto_ = cfg.update_check;
    store::save_config(cfg);
    auto_check();
}

} // namespace app

#ifdef WHISKER_TESTS
#include "test.hpp"

TEST_CASE("checks_once_a_day_while_on") {
    using app::DAY_SECS;
    using app::updater::check_due;
    store::AppConfig cfg{};
    const uint64_t now = 1'800'000'000;
    CHECK(check_due(cfg, now));
    cfg.update_checked = now - DAY_SECS + 1;
    CHECK(!check_due(cfg, now));
    cfg.update_checked = now - DAY_SECS;
    CHECK(check_due(cfg, now));
    // Clock set back: check again rather than wait.
    cfg.update_checked = now + 10;
    CHECK(check_due(cfg, now));
    cfg.update_check = false;
    CHECK(!check_due(cfg, now - DAY_SECS * 2));
}
#endif
