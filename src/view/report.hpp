// "Help add your mouse" dialog: pick a connected mouse, read it, show the
// report; optional guided checks for experimental drivers.
//
//  +--------------------------------------------------------------+
//  | Help add your mouse                           Step 1 of 3    |
//  | Whisker reads what the mouse reports about itself …          |
//  | CONNECTED MICE                                               |
//  |  ▌ Acme Glide          1234:5678 · USB                       |
//  |    SSCYPL Receiver     248A:5B2F · USB · current             |
//  |                                  [Cancel] [Read details]     |
//  +--------------------------------------------------------------+
//   step 3: report text (scrolls) · [Close] [Check settings] [Copy] [Open GitHub issue]
//   check:  question, value · [Cancel checks] [Skip] [No] [Yes]
//
// Drawing functions (pub(super)) are in view/internal.hpp.
#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace view::report {

// The user's answer to a guided check.
enum class Answer {
    Yes,
    No,
    Skip,
    // Rate check: measuring finished.
    Done,
};

enum class Step {
    // Listing the connected mice.
    Finding,
    Pick,
    // Probe running on the mouse thread.
    Reading,
    Result,
    Check,
};

// Buttons a check offers.
enum class Ask {
    YesNo,
    // "Done" after measuring.
    Measure,
};

// One guided check as shown.
struct CheckView {
    // "Check 1 of 3 · DPI".
    std::string title;
    std::string question;
    // Live value, e.g. "Measured: 124 Hz"; may be empty.
    std::string value;
    Ask ask;

    bool operator==(const CheckView&) const = default;
};

// A connected mouse in the pick list.
struct PickRow {
    std::string title;
    std::string sub;

    bool operator==(const PickRow&) const = default;
};

struct ReportView {
    Step step;
    std::vector<PickRow> rows;
    size_t sel;
    // Report text, line by line (English).
    std::vector<std::string> lines;
    // First visible report line.
    size_t top;
    // Below the report, e.g. "Copied to clipboard".
    std::string note;
    // "Check settings" is offered (experimental driver, this mouse).
    bool can_check;
    std::optional<CheckView> check;

    bool operator==(const ReportView&) const = default;
};

// Pick list rows shown at once.
inline constexpr size_t PICK_ROWS = 6;
// Report lines shown at once; the rest scrolls.
inline constexpr size_t REPORT_ROWS = 17;

// The dialog contains the point (wheel scrolls the report).
bool report_at(float x, float y);

} // namespace view::report
