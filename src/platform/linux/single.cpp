// One running instance. An exclusive lock on a file in the per-user
// runtime folder marks the running instance (the OS drops it when the
// process ends, also on a crash). A second launch tells the first to
// show its window, the uninstaller tells it to quit, both over a Unix
// socket next to the lock (the folder is private to the user).
//
//   $XDG_RUNTIME_DIR/whisker.lock   flock held by the running instance
//   $XDG_RUNTIME_DIR/whisker.sock   one byte per request: SHOW / QUIT
#include <fcntl.h>
#include <pthread.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstring>
#include <thread>

#include "platform/linux/internal.hpp"
#include "platform/platform.hpp"

namespace platform::single {

namespace fs = std::filesystem;

namespace {

constexpr std::string_view LOCK_NAME = "whisker.lock";
constexpr std::string_view SOCKET_NAME = "whisker.sock";
constexpr uint8_t SHOW = 's';
constexpr uint8_t QUIT = 'q';
constexpr std::chrono::milliseconds RETRY_GAP{100};
constexpr std::chrono::seconds WAIT_LIMIT{5};
constexpr time_t READ_LIMIT_SECS = 1;
// Mode of a new lock file (Rust `File::options().create(true)`).
constexpr mode_t LOCK_MODE = 0666;
// Rust's `UnixListener::bind` backlog on Linux: the system maximum.
constexpr int BACKLOG = -1;
constexpr const char* THREAD_NAME = "single";

// Held for the life of the process (Rust `OnceLock<File>`).
std::atomic<int> LOCK{-1};

// Open file descriptor, closed on drop.
struct Fd {
    int fd = -1;

    explicit Fd(int f) : fd(f) {}
    Fd(Fd&& o) noexcept : fd(std::exchange(o.fd, -1)) {}
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    ~Fd() {
        if (fd >= 0) {
            ::close(fd);
        }
    }

    int release() {
        return std::exchange(fd, -1);
    }
};

std::optional<fs::path> lock_path() {
    const auto dir = sys::runtime_dir();
    if (!dir) {
        return std::nullopt;
    }
    return *dir / LOCK_NAME;
}

std::optional<fs::path> socket_path() {
    const auto dir = sys::runtime_dir();
    if (!dir) {
        return std::nullopt;
    }
    return *dir / SOCKET_NAME;
}

// Rust `SocketAddr::from_pathname`: refused when the path does not fit.
std::optional<sockaddr_un> address(const fs::path& path) {
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    const std::string& p = path.native();
    if (p.find('\0') != std::string::npos || p.size() >= sizeof a.sun_path) {
        return std::nullopt;
    }
    std::memcpy(a.sun_path, p.data(), p.size());
    return a;
}

// Opens the lock file and takes the exclusive lock if free.
std::optional<Fd> try_lock() {
    const auto path = lock_path();
    if (!path) {
        return std::nullopt;
    }
    if (const auto dir = sys::parent(*path)) {
        std::error_code e;
        fs::create_directories(*dir, e);
    }
    Fd f(::open(path->c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, LOCK_MODE));
    if (f.fd < 0) {
        return std::nullopt;
    }
    // Rust `File::try_lock`.
    if (::flock(f.fd, LOCK_EX | LOCK_NB) != 0) {
        return std::nullopt;
    }
    return f;
}

void signal(uint8_t request) {
    const auto path = socket_path();
    if (!path) {
        return;
    }
    const auto a = address(*path);
    if (!a) {
        return;
    }
    const Fd s(::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0));
    if (s.fd < 0) {
        return;
    }
    if (::connect(s.fd, reinterpret_cast<const sockaddr*>(&*a), sizeof *a) != 0) {
        return;
    }
    // MSG_NOSIGNAL: Rust ignores SIGPIPE, a closed peer must not kill us.
    while (::send(s.fd, &request, 1, MSG_NOSIGNAL) < 0 && errno == EINTR) {
    }
}

// Rust `read_exact` of one byte: `EINTR` retried, timeout or EOF fails.
bool read_byte(int fd, uint8_t& b) {
    while (true) {
        const ssize_t n = ::read(fd, &b, 1);
        if (n == 1) {
            return true;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        return false;
    }
}

} // namespace

Instance claim(Claim mode) {
    const auto start = std::chrono::steady_clock::now();
    while (true) {
        if (auto f = try_lock()) {
            int none = -1;
            // A second claim keeps the first lock (`OnceLock::set` fails).
            if (LOCK.compare_exchange_strong(none, f->fd)) {
                f->release();
            }
            return Instance::First;
        }
        if (mode == Claim::Now || std::chrono::steady_clock::now() - start > WAIT_LIMIT) {
            break;
        }
        std::this_thread::sleep_for(RETRY_GAP);
    }

    signal(SHOW);
    return Instance::AlreadyRunning;
}

void request_quit() {
    signal(QUIT);
}

void wait_closed(std::chrono::milliseconds limit) {
    const auto start = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - start < limit) {
        // Taken and dropped at once: nobody else holds it.
        if (try_lock()) {
            return;
        }
        std::this_thread::sleep_for(RETRY_GAP);
    }
}

void listen(std::function<void()> on_show, std::function<void()> on_quit) {
    const auto path = socket_path();
    if (!path) {
        return;
    }
    // We hold the lock: a socket file left behind is stale.
    ::unlink(path->c_str());
    const auto a = address(*path);
    if (!a) {
        return;
    }
    Fd listener(::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0));
    if (listener.fd < 0) {
        return;
    }
    if (::bind(listener.fd, reinterpret_cast<const sockaddr*>(&*a), sizeof *a) != 0 || ::listen(listener.fd, BACKLOG) != 0) {
        return;
    }

    std::thread t([fd = listener.release(), on_show = std::move(on_show), on_quit = std::move(on_quit)] {
        pthread_setname_np(pthread_self(), THREAD_NAME);
        while (true) {
            const Fd s(::accept4(fd, nullptr, nullptr, SOCK_CLOEXEC));
            // Rust's `accept` retries an interrupted call by itself.
            if (s.fd < 0 && errno == EINTR) {
                continue;
            }
            // A lasting error (no file descriptors left) must not spin a core.
            if (s.fd < 0) {
                std::this_thread::sleep_for(RETRY_GAP);
                continue;
            }
            // A client that never writes must not block the next one.
            const timeval limit{.tv_sec = READ_LIMIT_SECS, .tv_usec = 0};
            ::setsockopt(s.fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit);
            uint8_t b = 0;
            if (!read_byte(s.fd, b)) {
                continue;
            }
            if (b == SHOW && on_show) {
                on_show();
            } else if (b == QUIT && on_quit) {
                on_quit();
            }
        }
    });
    t.detach();
}

} // namespace platform::single

#ifdef WHISKER_TESTS
#include <sys/stat.h>

#include <vector>

#include "test.hpp"

using namespace platform::single;

TEST_CASE("every_request_reaches_the_listener") {
    // A private runtime folder: never the real instance's socket.
    constexpr const char* VAR = "XDG_RUNTIME_DIR";
    const std::optional<std::string> old = platform::sys::env(VAR);
    const fs::path dir = fs::temp_directory_path() / util::format("whisker-single-%d", static_cast<int>(::getpid()));
    fs::create_directories(dir);
    ::setenv(VAR, dir.c_str(), 1);

    // Counted on the listener thread, read here.
    static std::atomic<size_t> shows{0};
    static std::atomic<size_t> quits{0};
    listen([] { shows++; }, [] { quits++; });

    constexpr size_t THREADS = 6;
    constexpr size_t EACH = 40;
    std::vector<std::thread> clients;
    for (size_t t = 0; t < THREADS; t++) {
        clients.emplace_back([t] {
            for (size_t i = 0; i < EACH; i++) {
                if (t == 0 && i == 0) {
                    // A client that connects and never writes stalls one turn only.
                    const auto a = address(*socket_path());
                    const Fd s(::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0));
                    ::connect(s.fd, reinterpret_cast<const sockaddr*>(&*a), sizeof *a);
                    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
                    continue;
                }
                signal(t % 2 == 0 ? SHOW : QUIT);
            }
        });
    }
    for (std::thread& c : clients) {
        c.join();
    }
    const size_t want_shows = (THREADS / 2) * EACH - 1;
    const size_t want_quits = (THREADS / 2) * EACH;
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while ((shows.load() < want_shows || quits.load() < want_quits) && std::chrono::steady_clock::now() < limit) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK_EQ(shows.load(), want_shows);
    CHECK_EQ(quits.load(), want_quits);

    if (old) {
        ::setenv(VAR, old->c_str(), 1);
    } else {
        ::unsetenv(VAR);
    }
    std::error_code e;
    fs::remove_all(dir, e);
}

#endif
