// Watches that the window still answers. A thread asks the UI thread
// once a second; five unanswered seconds go into the log as a hang,
// the answer after it as a recovery.
//
//   watch thread:  ask ─ 1 s ─ answered? ─ yes → ask again
//                                        └ no  → silent += 1; 5 → HANG
//
// Seconds are counted in wake-ups, not on the clock, so a computer
// that slept is no hang.
#include "app/watch.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <variant>

#include "log.hpp"
#include "platform/platform.hpp"

namespace app::watch {

namespace {

namespace window = ::platform::window;

constexpr std::chrono::seconds TICK{1};
// Unanswered ticks that make a hang.
constexpr uint32_t LIMIT = 5;

std::atomic<uint64_t> ANSWERED{0};
std::atomic<bool> STOP{false};

namespace note {
struct Hang {
    uint32_t _0;
    bool operator==(const Hang&) const = default;
};
struct Recovered {
    uint32_t _0;
    bool operator==(const Recovered&) const = default;
};
} // namespace note

using Note = std::variant<note::Hang, note::Recovered>;

// Unanswered ticks so far.
struct Watch {
    uint32_t silent = 0;

    // One tick: was the last question answered?
    std::optional<Note> tick(bool answered) {
        if (answered) {
            const uint32_t was = std::exchange(silent, 0);
            if (was >= LIMIT) {
                return note::Recovered{was};
            }
            return std::nullopt;
        }
        silent += 1;
        if (silent == LIMIT) {
            return note::Hang{LIMIT};
        }
        return std::nullopt;
    }
};

} // namespace

// Starts the watch thread; the window must exist.
void start() {
    std::thread([] {
        Watch watch;
        uint64_t asked = 0;

        while (!STOP.load(std::memory_order_relaxed)) {
            const bool answered = ANSWERED.load(std::memory_order_relaxed) == asked;
            const std::optional<Note> n = watch.tick(answered);
            if (n) {
                if (const auto* h = std::get_if<note::Hang>(&*n)) {
                    ::log_::hang("window not answering for " + std::to_string(h->_0) + " s");
                } else if (const auto* r = std::get_if<note::Recovered>(&*n)) {
                    ::log_::recovered("after " + std::to_string(r->_0) + " s");
                }
            }
            // One question at a time: a stuck window gets no queue of them.
            if (answered) {
                asked += 1;
                const uint64_t k = asked;
                window::post([k] { ANSWERED.store(k, std::memory_order_relaxed); });
            }
            std::this_thread::sleep_for(TICK);
        }
    }).detach();
}

// The event loop is over: silence from now on is no hang.
void stop() {
    STOP.store(true, std::memory_order_relaxed);
}

} // namespace app::watch

#ifdef WHISKER_TESTS
#include "test.hpp"

namespace app::watch {
namespace {

TEST_CASE("five_silent_seconds_are_one_hang") {
    Watch w;
    CHECK(w.tick(true) == std::nullopt);
    for (uint32_t i = 1; i < LIMIT; i++) {
        CHECK(w.tick(false) == std::nullopt);
    }
    CHECK(w.tick(false) == Note{note::Hang{LIMIT}});
    // Still stuck: said once.
    CHECK(w.tick(false) == std::nullopt);
    CHECK(w.tick(false) == std::nullopt);
    CHECK(w.tick(true) == Note{note::Recovered{LIMIT + 2}});
    CHECK(w.tick(true) == std::nullopt);
}

TEST_CASE("a_short_stall_is_nothing") {
    Watch w;
    CHECK(w.tick(false) == std::nullopt);
    CHECK(w.tick(false) == std::nullopt);
    CHECK(w.tick(true) == std::nullopt);
}

} // namespace
} // namespace app::watch
#endif
