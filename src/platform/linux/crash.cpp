// Crash notes: a fatal signal is written into the log before the
// process dies, e.g. `CRASH signal SIGSEGV`.
#include <signal.h>

#include <array>
#include <cstdint>
#include <span>
#include <string_view>
#include <utility>

#include "log.hpp"
#include "platform/platform.hpp"

namespace platform::crash {

namespace {

// Fatal signals and their log lines (`log::CRASH_MARK` + name). Fixed
// bytes: a signal handler must not allocate.
constexpr std::array<std::pair<int, std::string_view>, 5> SIGNALS = {{
    {SIGSEGV, "        ? CRASH signal SIGSEGV\n"},
    {SIGBUS, "        ? CRASH signal SIGBUS\n"},
    {SIGILL, "        ? CRASH signal SIGILL\n"},
    {SIGFPE, "        ? CRASH signal SIGFPE\n"},
    {SIGABRT, "        ? CRASH signal SIGABRT\n"},
}};

extern "C" void on_signal(int sig) {
    for (const auto& [s, line] : SIGNALS) {
        if (s != sig) {
            continue;
        }
        ::log_::crash_raw(std::span(reinterpret_cast<const uint8_t*>(line.data()), line.size()));
        break;
    }
    // Returning repeats the fault (or lets abort() go on) with the
    // default action restored.
}

} // namespace

void install() {
    for (const auto& [sig, line] : SIGNALS) {
        // A zeroed sigaction is valid; the handler only writes.
        struct sigaction act{};
        act.sa_handler = on_signal;
        // One shot: the default action then ends the process as usual.
        // On the alternate stack, so a stack overflow is logged too.
        act.sa_flags = SA_RESETHAND | SA_ONSTACK;
        ::sigaction(sig, &act, nullptr);
    }
}

} // namespace platform::crash

#ifdef WHISKER_TESTS
#include "test.hpp"

using namespace platform::crash;

TEST_CASE("lines_carry_the_crash_mark") {
    for (const auto& [sig, line] : SIGNALS) {
        CHECK(line.starts_with(::log_::CRASH_MARK));
        CHECK(line.ends_with("\n"));
    }
}

#endif
