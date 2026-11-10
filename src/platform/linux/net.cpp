// HTTPS GET via `/usr/bin/curl` with fixed arguments, no shell: HTTPS
// only, no redirects followed, `~/.curlrc` ignored (`-q`), system
// certificate store. The status and `Location` come after the body.
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <string>

#include "platform/linux/internal.hpp"
#include "platform/platform.hpp"

extern char** environ;

namespace platform::net {

namespace {

constexpr const char* CURL = "/usr/bin/curl";
// Appended to stdout after the body: status code, redirect target.
constexpr const char* TRAILER = "\n%{http_code}\n%{redirect_url}";
// Room for the trailer past the body limit.
constexpr size_t TRAILER_MAX = 16 * 1024;
// curl exit code: `--max-filesize` exceeded.
constexpr int CURL_TOO_LARGE = 63;
constexpr size_t READ_CHUNK = 64 * 1024;

// `body \n 302 \n https://…` -> reply; status 000 (no response) is `None`.
std::optional<Reply> split_trailer(std::vector<uint8_t> out) {
    const auto last_nl = [&]() -> std::optional<size_t> {
        const auto it = std::find(out.rbegin(), out.rend(), uint8_t{'\n'});
        if (it == out.rend()) {
            return std::nullopt;
        }
        return static_cast<size_t>(out.rend() - it - 1);
    };
    const auto text = [&](size_t from) { return std::string(out.begin() + static_cast<ptrdiff_t>(from), out.end()); };

    const auto nl = last_nl();
    if (!nl) {
        return std::nullopt;
    }
    std::optional<std::string> location = text(*nl + 1);
    if (!sys::valid_utf8(*location) || location->empty()) {
        location = std::nullopt;
    }
    out.resize(*nl);

    const auto nl2 = last_nl();
    if (!nl2) {
        return std::nullopt;
    }
    const std::string code = text(*nl2 + 1);
    const auto status = util::filter(sys::parse_uint<uint16_t>(code, 10), [](uint16_t s) { return s > 0; });
    if (!status) {
        return std::nullopt;
    }
    out.resize(*nl2);
    return Reply{.status = *status, .location = std::move(location), .body = std::move(out)};
}

// Running curl: its pid and the read end of its stdout.
struct Child {
    pid_t pid = 0;
    int out = -1;
};

// Rust `Command::new(CURL).args(args)` with stdin and stderr null, stdout piped.
std::optional<Child> start(std::span<const std::string> args) {
    int pipe[2];
    if (::pipe2(pipe, O_CLOEXEC) != 0) {
        return std::nullopt;
    }
    std::vector<char*> argv;
    argv.push_back(const_cast<char*>(CURL));
    for (const std::string& a : args) {
        argv.push_back(const_cast<char*>(a.c_str()));
    }
    argv.push_back(nullptr);

    // As Rust's `Command`: empty signal mask and default SIGPIPE in the child.
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    sigset_t none;
    sigemptyset(&none);
    sigset_t sigpipe;
    sigemptyset(&sigpipe);
    sigaddset(&sigpipe, SIGPIPE);
    posix_spawnattr_setsigmask(&attr, &none);
    posix_spawnattr_setsigdefault(&attr, &sigpipe);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&actions, pipe[1], STDOUT_FILENO);
    posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);

    pid_t pid = 0;
    const int r = posix_spawn(&pid, CURL, &actions, &attr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attr);
    ::close(pipe[1]);
    if (r != 0) {
        ::close(pipe[0]);
        return std::nullopt;
    }
    return Child{pid, pipe[0]};
}

// Rust `child.wait()`: the exit status, `EINTR` retried.
std::optional<int> wait(pid_t pid) {
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            return std::nullopt;
        }
    }
    return status;
}

// Rust `s.take(cap).read_to_end(&mut out)`: false on a read error.
bool read_capped(int fd, uint64_t cap, std::vector<uint8_t>& out) {
    std::vector<uint8_t> chunk(READ_CHUNK);
    while (out.size() < cap) {
        const size_t want = static_cast<size_t>(std::min<uint64_t>(chunk.size(), cap - out.size()));
        const ssize_t n = ::read(fd, chunk.data(), want);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0) {
            return false;
        }
        if (n == 0) {
            return true;
        }
        out.insert(out.end(), chunk.begin(), chunk.begin() + n);
    }
    return true;
}

} // namespace

std::expected<Reply, NetError> get(const Fetch& req) {
    const std::string url = "https://" + std::string(req.host) + std::string(req.path);
    const std::string secs = std::to_string(std::max<int64_t>(req.timeout.count() / 1000, 1));
    const std::string limit = std::to_string(req.limit);
    // `-q` must come first to skip ~/.curlrc.
    const std::array<std::string, 16> args = {
        "-q", "--silent", "--globoff", "--proto", "=https", "--max-redirs", "0", "--max-time", secs, "--max-filesize", limit,
        "--user-agent", std::string(req.agent), "--write-out", TRAILER, url,
    };
    // Rust refuses arguments with a NUL byte.
    for (const std::string& a : args) {
        if (a.find('\0') != std::string::npos) {
            return std::unexpected(NetError::Failed);
        }
    }
    const auto child = start(args);
    if (!child) {
        return std::unexpected(NetError::Failed);
    }

    // Bounded read: a body without a length could otherwise grow forever.
    std::vector<uint8_t> out;
    const uint64_t cap = static_cast<uint64_t>(req.limit) + TRAILER_MAX;
    const bool read = read_capped(child->out, cap + 1, out);
    ::close(child->out);
    if (out.size() > cap) {
        ::kill(child->pid, SIGKILL);
        wait(child->pid);
        return std::unexpected(NetError::TooLarge);
    }
    const auto status = wait(child->pid);
    if (!status) {
        return std::unexpected(NetError::Failed);
    }
    if (WIFEXITED(*status) && WEXITSTATUS(*status) == CURL_TOO_LARGE) {
        return std::unexpected(NetError::TooLarge);
    }
    if (!read || !WIFEXITED(*status) || WEXITSTATUS(*status) != 0) {
        return std::unexpected(NetError::Failed);
    }

    auto reply = split_trailer(std::move(out));
    if (!reply) {
        return std::unexpected(NetError::Failed);
    }
    if (reply->body.size() > req.limit) {
        return std::unexpected(NetError::TooLarge);
    }
    return std::move(*reply);
}

} // namespace platform::net

#ifdef WHISKER_TESTS
#include "test.hpp"

using namespace platform::net;

namespace {

std::vector<uint8_t> bytes(std::string_view s) {
    return std::vector<uint8_t>(s.begin(), s.end());
}

} // namespace

TEST(trailer_splits_off_the_body) {
    auto r = util::must(split_trailer(bytes("{\"a\":\n1}\n200\n")));
    CHECK(r.status == 200 && r.location == std::nullopt && r.body == bytes("{\"a\":\n1}"));
    r = util::must(split_trailer(bytes("\n302\nhttps://x/y")));
    CHECK(r.status == 302 && r.location == std::optional<std::string>("https://x/y"));
    CHECK(!split_trailer(bytes("\n000\n")));
    CHECK(!split_trailer(bytes("x")));
}

#endif
