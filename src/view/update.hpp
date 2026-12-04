// New version: status bar notice, the update dialog, the About row and
// the Settings switch.
//
//  status bar:  ● Version 0.9.1 is available            ● Connected · 80 %
//  +--------------------------------------------------+
//  | Update available                                 |
//  | [logo] Whisker 0.9.1                 2026-11-20  |
//  |        Installed: 0.9.0                          |
//  | What's new                    Full release notes |
//  | +----------------------------------------------+ |
//  | | notes, plain text, at most NOTE_ROWS lines   | |
//  | +----------------------------------------------+ |
//  | Downloading and verifying… / error               |
//  | [Skip this version]             [Later] [Update] |
//  +--------------------------------------------------+
//
// Drawing functions (pub(super)) are in view/internal.hpp.
#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace view::update {

// Changelog lines shown; longer notes end in "…".
inline constexpr size_t NOTE_ROWS = 10;

// Result of the last check, shown in About.
enum class Probe {
    Idle,
    Checking,
    Current,
    Available,
    Failed,
};

// Where the dialog is in installing the offer.
enum class Step {
    Ready,
    Downloading,
    Failed,
};

// What "Update" does on this system.
enum class Install {
    // Download, verify, replace, restart.
    InPlace,
    // Open the release page.
    Page,
};

// A newer release as shown.
struct Offer {
    std::string version;
    std::string date;
    // Changelog wrapped to the dialog (`note_lines`).
    std::vector<std::string> notes;
    // The changelog is longer than shown: link the release page.
    bool cut;

    bool operator==(const Offer&) const = default;
};

struct UpdateView {
    // Daily check switched on (Settings). Rust `auto`.
    bool auto_;
    Probe probe;
    std::optional<Offer> offer;
    // Status bar notice: an offer the user has not skipped.
    bool notice;
    Step step;
    Install install;

    // Rust `UpdateView::new`.
    static UpdateView new_(bool auto_, Install install);

    bool operator==(const UpdateView&) const = default;
};

// Changelog wrapped at the dialog width, at most `NOTE_ROWS` lines, the
// last one ending in "…" when cut.
std::vector<std::string> note_lines(std::string_view notes);

// The changelog does not fit in `NOTE_ROWS` lines.
bool notes_cut(std::string_view notes);

} // namespace view::update
