// Controller side of updates: when to check, what to show, install.
//
//   timer / About ──> thread: update::check() ──post──> on_checked
//        offer: status bar notice, one notification per version
//   Update ──> thread: download + verify + install ──post──> on_installed
//        Ok: quit (the new exe waits for this one)   Err: dialog with release page
//
// Rust pub(super) items; the `impl Controller` methods of updater.rs are
// declared on `Controller` in app/internal.hpp. app*.cpp only.
#pragma once

#include <cstdint>
#include <optional>

#include "update.hpp"
#include "view/update.hpp"

namespace app::updater {

// How often the timer asks whether a daily check is due.
inline constexpr uint32_t POLL_MS = 3'600'000;

// Who started a check.
enum class Trigger {
    // Daily background check: silent unless something is new.
    Auto,
    // About › Check for updates: every result is shown.
    Manual,
};

// Update state the view does not hold.
struct Updates {
    // Newest release found, with its download.
    std::optional<::update::Release> release;
    bool checking = false;
    bool downloading = false;
};

// What "Update" does here.
view::update::Install install_kind();

} // namespace app::updater
