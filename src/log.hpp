// Diagnostic log on disk (`%APPDATA%\Whisker\log.txt`): what the app did
// and when, so a bug report shows where it stalled or crashed. It stays
// on this computer until the user copies it.
//
// Never written: serial numbers, file paths, Bluetooth names and
// addresses (people name devices after themselves), key presses, clicks.
//
//   --- start 2026-11-10 Whisker 0.9.0, Windows 11 26200
//       0.012 mice: 2 in 38 ms
//      12.400 act ChangeMouse
//      17.900 HANG window not answering for 5 s
//      23.100 RECOVERED after 10 s
//   --- exit
//
// Seconds since the start line. `CRASH`, `HANG` and `RECOVERED` are the
// marks `ended_badly` looks for on the next start.
//
// Rust `crate::log`: the namespace is `log_`, because `::log` is the
// `<cmath>` function.
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#if defined(__GNUC__)
#define WHISKER_PRINTF(f, a) __attribute__((format(printf, f, a)))
#else
#define WHISKER_PRINTF(f, a)
#endif

namespace log_ {

// How the previous run ended.
enum class Last {
    Fine,
    // It crashed, or was closed while the window did not answer.
    Crashed,
};

// Rust `log!("mice: {} in {} ms", n, ms)`: one line with the time. The
// format is `snprintf`'s: `log_::log("mice: %zu in %u ms", n, ms)`.
void log(const char* fmt, ...) WHISKER_PRINTF(1, 2);

// Opens the log in `dir` and starts a run with `header` (version, OS).
// Tells how the run before ended.
Last start(std::optional<std::filesystem::path> dir, std::string_view header);

// One line with the seconds since start.
void line(std::string_view text);

// The window stopped answering.
void hang(std::string_view text);

// The window answers again.
void recovered(std::string_view text);

// A crash, from a panic hook. Waits only briefly for a line another
// thread is writing: the note must not hang the dying process.
void crash(std::string_view text);

// A crash, from an exception filter or signal handler: `line` is written
// as it is (it must hold `CRASH_MARK` and end in a newline). No
// allocation, no waiting: false when the log was busy.
bool crash_raw(std::span<const uint8_t> line);

// A name a device reports, fit for the log: short, on one line.
std::string name(std::string_view s);

// Start of a `crash_raw` line: the time column left empty, then the mark.
inline constexpr std::string_view CRASH_MARK = "        ? CRASH ";

// A clean end of the run.
void exit();

// The log for a bug report: the last run and the current one, so the
// user hands out what the notice is about, not weeks of history.
std::string text();

} // namespace log_
