// evdev hook for usage statistics: every event of every mouse, even
// while the window is unfocused, on its own thread. Needs read access to
// `/dev/input/event*` (the `input` group); without it no values arrive.
//
// A mouse is an event node with relative X/Y and a left button
// (`capabilities/rel`, `capabilities/key` in sysfs). Events up to
// `SYN_REPORT` form one `MouseInput`; the device id is the node number.
// New nodes are picked up by a rescan every few seconds.
#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <pthread.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstring>
#include <ranges>
#include <thread>
#include <unordered_map>

#include "platform/linux/internal.hpp"
#include "platform/platform.hpp"
#include "stats.hpp"

namespace platform::input {

namespace {

using ::stats::MouseInput;

constexpr std::string_view CLASS_DIR = "/sys/class/input";
constexpr std::string_view DEV_DIR = "/dev/input";
constexpr std::string_view NODE_PREFIX = "event";
constexpr std::chrono::seconds RESCAN{5};
constexpr int POLL_MS = 1000;
// `input-event-codes.h`.
constexpr uint16_t EV_SYN_ = 0x00;
constexpr uint16_t EV_KEY_ = 0x01;
constexpr uint16_t EV_REL_ = 0x02;
constexpr uint16_t SYN_REPORT_ = 0;
constexpr uint16_t REL_X_ = 0x00;
constexpr uint16_t REL_Y_ = 0x01;
constexpr uint16_t REL_WHEEL_ = 0x08;
constexpr uint16_t BTN_LEFT_ = 0x110;
// Letter key codes run from KEY_Q (16) to KEY_M (50).
constexpr uint16_t KEY_Q_ = 16;
constexpr uint16_t KEY_M_ = 50;
constexpr uint16_t BTN_RIGHT_ = 0x111;
constexpr uint16_t BTN_MIDDLE_ = 0x112;
constexpr uint16_t BTN_SIDE_ = 0x113;
constexpr uint16_t BTN_EXTRA_ = 0x114;
constexpr uint16_t BTN_FORWARD_ = 0x115;
constexpr uint16_t BTN_BACK_ = 0x116;
// Key event value of a press (0 = release, 2 = auto-repeat).
constexpr int32_t PRESSED = 1;
constexpr size_t WORD_BITS = 64;
// Events read per `read` call.
constexpr size_t BATCH = 64;
constexpr const char* THREAD_NAME = "evdev";

// Rust `OnceLock<fn(&MouseInput)>`: set once.
std::atomic<void (*)(const MouseInput&)> HANDLER{nullptr};

bool set_handler(void (*on)(const MouseInput&)) {
    void (*none)(const MouseInput&) = nullptr;
    return HANDLER.compare_exchange_strong(none, on);
}

// Rust `i32::saturating_add`.
int32_t saturating_add(int32_t a, int32_t b) {
    int32_t r = 0;
    if (!__builtin_add_overflow(a, b, &r)) {
        return r;
    }
    return b > 0 ? std::numeric_limits<int32_t>::max() : std::numeric_limits<int32_t>::min();
}

std::string node_dir(size_t node) {
    return std::string(CLASS_DIR) + "/" + std::string(NODE_PREFIX) + std::to_string(node) + "/device";
}

// Bit `n` of a sysfs capability mask: hex words, most significant first.
bool has_bit(std::string_view mask, uint16_t bit) {
    const size_t n = bit;
    std::vector<std::string_view> words;
    for (size_t i = 0; i < mask.size();) {
        size_t k = i;
        if (sys::is_whitespace(utf8::next(mask, k))) {
            i = k;
            continue;
        }
        // One word up to the next white space.
        size_t end = i;
        while (end < mask.size()) {
            size_t j = end;
            if (sys::is_whitespace(utf8::next(mask, j))) {
                break;
            }
            end = j;
        }
        words.push_back(mask.substr(i, end - i));
        i = end;
    }
    const size_t from_right = n / WORD_BITS;
    if (from_right >= words.size()) {
        return false;
    }
    const auto w = sys::parse_uint<uint64_t>(words[words.size() - 1 - from_right], 16);
    return w && ((*w >> (n % WORD_BITS)) & 1) == 1;
}

// Relative X/Y and a left button: a mouse, not a touchpad or keyboard.
// A node that also has letter keys (keyboard with a TrackPoint) is
// skipped, so no keystroke ever reaches the process.
bool is_mouse(size_t node) {
    const auto cap = [&](std::string_view kind) { return sys::read_text(node_dir(node) + "/capabilities/" + std::string(kind)).value_or(""); };
    const std::string rel = cap("rel");
    const std::string keys = cap("key");
    bool letters = false;
    for (uint16_t k = KEY_Q_; k <= KEY_M_; k++) {
        letters = letters || has_bit(keys, k);
    }
    return has_bit(rel, REL_X_) && has_bit(rel, REL_Y_) && has_bit(keys, BTN_LEFT_) && !letters;
}

// Numbers of the mouse event nodes present now.
std::vector<size_t> mouse_nodes() {
    std::vector<size_t> out;
    DIR* d = ::opendir(std::string(CLASS_DIR).c_str());
    if (d == nullptr) {
        return out;
    }
    while (const dirent* e = ::readdir(d)) {
        const std::string_view name = e->d_name;
        if (!sys::valid_utf8(name)) {
            continue;
        }
        const auto digits = util::strip_prefix(name, NODE_PREFIX);
        if (!digits) {
            continue;
        }
        const auto n = sys::parse_uint<size_t>(*digits, 10);
        if (n && is_mouse(*n)) {
            out.push_back(*n);
        }
    }
    ::closedir(d);
    return out;
}

int open(size_t node) {
    const std::string path = std::string(DEV_DIR) + "/" + std::string(NODE_PREFIX) + std::to_string(node);
    return ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
}

MouseInput blank(size_t dev) {
    return MouseInput{.dev = dev, .left = false, .right = false, .middle = false, .side = false, .wheel = false, .dx = 0, .dy = 0};
}

void emit(const MouseInput& m) {
    if (auto on = HANDLER.load()) {
        on(m);
    }
}

// One open mouse and the report being assembled.
struct Device {
    int fd = -1;
    MouseInput pending;
    // Events arrived since the last `SYN_REPORT`.
    bool dirty = false;

    Device(int f, MouseInput p) : fd(f), pending(p) {}
    Device(Device&& o) noexcept : fd(std::exchange(o.fd, -1)), pending(o.pending), dirty(o.dirty) {}
    Device(const Device&) = delete;
    Device& operator=(const Device&) = delete;
    ~Device() {
        if (fd >= 0) {
            ::close(fd);
        }
    }

    void apply(const input_event& e) {
        MouseInput& m = pending;
        const bool down = e.value == PRESSED;
        const auto is = [&](uint16_t type, uint16_t code) { return e.type == type && e.code == code; };

        if (is(EV_SYN_, SYN_REPORT_)) {
            if (dirty) {
                emit(m);
            }
            m = blank(m.dev);
            dirty = false;
            return;
        }
        if (is(EV_KEY_, BTN_LEFT_)) {
            m.left |= down;
        } else if (is(EV_KEY_, BTN_RIGHT_)) {
            m.right |= down;
        } else if (is(EV_KEY_, BTN_MIDDLE_)) {
            m.middle |= down;
        } else if (is(EV_KEY_, BTN_SIDE_) || is(EV_KEY_, BTN_EXTRA_) || is(EV_KEY_, BTN_FORWARD_) || is(EV_KEY_, BTN_BACK_)) {
            m.side |= down;
        } else if (is(EV_REL_, REL_X_)) {
            m.dx = saturating_add(m.dx, e.value);
        } else if (is(EV_REL_, REL_Y_)) {
            m.dy = saturating_add(m.dy, e.value);
        } else if (is(EV_REL_, REL_WHEEL_)) {
            m.wheel |= e.value != 0;
        } else {
            return;
        }
        dirty = true;
    }

    // Reads what is queued; false when the device is gone.
    bool drain() {
        constexpr size_t size = sizeof(input_event);
        std::vector<uint8_t> buf(size * BATCH);
        while (true) {
            const ssize_t n = ::read(fd, buf.data(), buf.size());
            // Rust `File::read` does not retry: only `WouldBlock` keeps the device.
            if (n < 0) {
                return errno == EAGAIN || errno == EWOULDBLOCK;
            }
            if (n == 0) {
                return false;
            }
            // Whole `input_event` structs only (`chunks_exact`); copied out
            // of the byte buffer for alignment.
            for (size_t at = 0; at + size <= static_cast<size_t>(n); at += size) {
                input_event e;
                std::memcpy(&e, buf.data() + at, size);
                apply(e);
            }
        }
    }
};

void listen() {
    std::unordered_map<size_t, Device> devices;
    std::optional<std::chrono::steady_clock::time_point> last_scan;
    while (true) {
        if (!last_scan || std::chrono::steady_clock::now() - *last_scan >= RESCAN) {
            last_scan = std::chrono::steady_clock::now();
            for (size_t n : mouse_nodes()) {
                if (devices.contains(n)) {
                    continue;
                }
                const int fd = open(n);
                if (fd >= 0) {
                    devices.emplace(n, Device(fd, blank(n)));
                }
            }
        }
        if (devices.empty()) {
            std::this_thread::sleep_for(RESCAN);
            continue;
        }

        std::vector<size_t> nodes;
        std::vector<pollfd> fds;
        for (const auto& [n, d] : devices) {
            nodes.push_back(n);
            fds.push_back(pollfd{.fd = d.fd, .events = POLLIN, .revents = 0});
        }
        const int ready = ::poll(fds.data(), static_cast<nfds_t>(fds.size()), POLL_MS);
        if (ready <= 0) {
            continue;
        }
        for (size_t i = 0; i < nodes.size(); i++) {
            const pollfd& p = fds[i];
            if (p.revents == 0) {
                continue;
            }
            const auto it = devices.find(nodes[i]);
            const bool alive = (p.revents & (POLLERR | POLLHUP | POLLNVAL)) == 0 && it != devices.end() && it->second.drain();
            if (!alive) {
                devices.erase(nodes[i]);
            }
        }
    }
}

} // namespace

void start(void (*on)(const ::stats::MouseInput&)) {
    set_handler(on);
    std::thread t([] {
        pthread_setname_np(pthread_self(), THREAD_NAME);
        listen();
    });
    t.detach();
}

bool has_vendor(size_t dev, uint16_t vid) {
    const auto v = sys::read_text(node_dir(dev) + "/id/vendor");
    if (!v) {
        return false;
    }
    return sys::parse_uint<uint16_t>(sys::trim(*v), 16) == vid;
}

} // namespace platform::input

#ifdef WHISKER_TESTS
#include <mutex>
#include <tuple>

#include "test.hpp"

using namespace platform::input;

TEST_CASE("capability_bits") {
    // rel "103" = REL_X | REL_Y | REL_WHEEL; key: BTN_LEFT is bit 272,
    // in the 5th word from the right (272 / 64 = 4).
    CHECK((has_bit("103", REL_X_) && has_bit("103", REL_Y_) && has_bit("103", REL_WHEEL_)));
    CHECK(!has_bit("103", 2));
    const std::string_view key = "70000 0 0 0 0";
    CHECK((has_bit(key, BTN_LEFT_) && has_bit(key, BTN_MIDDLE_)));
    CHECK(!has_bit("0", BTN_LEFT_));
}

namespace {

std::mutex seen_lock;
std::vector<std::tuple<bool, int32_t, int32_t>> SEEN;

} // namespace

TEST_CASE("events_merge_into_one_report") {
    set_handler([](const ::stats::MouseInput& m) {
        std::lock_guard g(seen_lock);
        SEEN.emplace_back(m.left, m.dx, m.dy);
    });
    const int fd = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return;
    }
    Device d(fd, blank(7));
    const auto ev = [](uint16_t type, uint16_t code, int32_t value) {
        input_event e{};
        e.type = type;
        e.code = code;
        e.value = value;
        return e;
    };
    for (const input_event& e : {ev(EV_REL_, REL_X_, 3), ev(EV_REL_, REL_Y_, -2), ev(EV_KEY_, BTN_LEFT_, PRESSED), ev(EV_SYN_, SYN_REPORT_, 0), ev(EV_SYN_, SYN_REPORT_, 0)}) {
        d.apply(e);
    }
    // Only the first SYN_REPORT had events.
    std::lock_guard g(seen_lock);
    CHECK((SEEN.size() == 1 && SEEN[0] == std::tuple(true, 3, -2)));
}

#endif
