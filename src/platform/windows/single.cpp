// One running instance. A second launch signals the first one to show
// its window, then exits. The uninstaller signals it to quit.
#include "platform/platform.hpp"

#include <thread>

#include "platform/windows/internal.hpp"

namespace platform::single {

namespace {

using win::wide;
using Clock = std::chrono::steady_clock;

constexpr std::string_view MUTEX_NAME = "Local\\Whisker.SingleInstance";
constexpr std::string_view SHOW_EVENT = "Local\\Whisker.Show";
constexpr std::string_view QUIT_EVENT = "Local\\Whisker.Quit";
constexpr std::chrono::milliseconds RETRY_GAP{100};
constexpr std::chrono::milliseconds WAIT_LIMIT{5000};

bool try_mutex() {
    const std::wstring name = wide(MUTEX_NAME);
    const HANDLE h = CreateMutexW(nullptr, FALSE, name.c_str());
    if (GetLastError() != ERROR_ALREADY_EXISTS) {
        // Handle intentionally kept: the mutex lives as long as the process.
        return true;
    }
    CloseHandle(h);
    return false;
}

void signal(std::string_view event) {
    const std::wstring ev = wide(event);
    const HANDLE h = OpenEventW(EVENT_MODIFY_STATE, FALSE, ev.c_str());
    if (h == nullptr) {
        return;
    }
    SetEvent(h);
    CloseHandle(h);
}

void on_event(std::string_view name, std::function<void()> f) {
    const std::wstring ev = wide(name);
    const HANDLE h = CreateEventW(nullptr, FALSE, FALSE, ev.c_str());
    if (h == nullptr) {
        return;
    }

    std::thread([h, f = std::move(f)] {
        while (WaitForSingleObject(h, INFINITE) == WAIT_OBJECT_0) {
            f();
        }
    }).detach();
}

} // namespace

// Claims the instance; on `AlreadyRunning` the first instance was told to show.
Instance claim(Claim mode) {
    const auto start = Clock::now();
    while (true) {
        if (try_mutex()) {
            return Instance::First;
        }
        if (mode == Claim::Now || Clock::now() - start > WAIT_LIMIT) {
            break;
        }
        std::this_thread::sleep_for(RETRY_GAP);
    }

    signal(SHOW_EVENT);
    return Instance::AlreadyRunning;
}

// Asks a running instance to exit (used by the uninstaller).
void request_quit() {
    signal(QUIT_EVENT);
}

// Waits until no instance holds the mutex, at most `limit`.
void wait_closed(std::chrono::milliseconds limit) {
    const std::wstring name = wide(MUTEX_NAME);
    const auto start = Clock::now();
    while (Clock::now() - start < limit) {
        const HANDLE h = OpenMutexW(SYNCHRONIZE, FALSE, name.c_str());
        if (h == nullptr) {
            return;
        }
        CloseHandle(h);
        std::this_thread::sleep_for(RETRY_GAP);
    }
}

// Calls `on_show` / `on_quit` when another process asks for it.
void listen(std::function<void()> on_show, std::function<void()> on_quit) {
    on_event(SHOW_EVENT, std::move(on_show));
    on_event(QUIT_EVENT, std::move(on_quit));
}

} // namespace platform::single

#ifdef WHISKER_TESTS
#include <atomic>

#include "test.hpp"
#include "util.hpp"

namespace platform::single {
namespace {

// Each signal from another process reaches the callback on the listener
// thread. The event name is the test's own: a running Whisker must not
// be told to show.
TEST_CASE("each_signal_reaches_the_listener") {
    constexpr int ROUNDS = 20;
    constexpr std::chrono::milliseconds LIMIT{5000};
    constexpr std::chrono::milliseconds POLL{1};
    // Static: the detached listener outlives the test.
    static std::atomic<int> calls{0};
    const std::string name = util::format("Local\\Whisker.Test.%lu", GetCurrentProcessId());
    on_event(name, [] { calls.fetch_add(1); });

    for (int i = 1; i <= ROUNDS; i++) {
        signal(name);
        const auto start = Clock::now();
        while (calls.load() < i && Clock::now() - start < LIMIT) {
            std::this_thread::sleep_for(POLL);
        }
        CHECK_EQ(calls.load(), i);
    }
}

} // namespace
} // namespace platform::single
#endif
