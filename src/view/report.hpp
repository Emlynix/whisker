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
//   step 3: report text (scrolls), "Check settings" link above it
//           [Close]                       [Copy] [Open GitHub issue] [Send]
//   log:    the diagnostic log in the same view · [Close]  [Copy] [Send]
//   check:  question, value · [Cancel checks] [Skip] [No] [Yes]
//
// Drawing functions (pub(super)) are in view/internal.hpp.
#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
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

// What the dialog shows.
// Rust `#[derive(Default)]`: `Mouse` (the first value, as `Kind{}`).
enum class Kind {
    // "Help add your mouse": pick, read, report.
    Mouse,
    // The diagnostic log after a crash or hang: the text only.
    Log,
};

// Where sending the text stands.
// Rust `#[derive(Default)]`: `Ready` (the first value, as `Sending{}`).
enum class Sending {
    // "Send" is offered.
    Ready,
    Busy,
    // Sent: not offered again for the same text.
    Done,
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
    Kind kind;
    Step step;
    std::vector<PickRow> rows;
    size_t sel;
    // Report text, line by line (English).
    std::vector<std::string> lines;
    // First visible report line.
    size_t top;
    // Below the report, e.g. "Copied to clipboard".
    std::string note;
    // The note tells of a failure.
    bool note_bad;
    Sending sending;
    // Id of the report once sent; stays while the dialog is open.
    std::optional<std::string> sent;
    // "Check settings" is offered (experimental driver, this mouse).
    bool can_check;
    std::optional<CheckView> check;

    bool operator==(const ReportView&) const = default;
};

// Pick list rows shown at once.
inline constexpr size_t PICK_ROWS = 6;
// Report lines shown at once; the rest scrolls.
inline constexpr size_t REPORT_ROWS = 17;

// `text` as the dialog shows it: every line whole, long ones wrapped.
// What is sent must be readable to its end; nothing scrolls sideways.
std::vector<std::string> report_lines(std::string_view text);

// The dialog contains the point (wheel scrolls the report).
bool report_at(float x, float y);

} // namespace view::report
