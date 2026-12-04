// HTTPS GET and POST via `/usr/bin/curl` with fixed arguments, no shell: HTTPS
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
// POST: the body comes on stdin; its `Content-Type` header follows.
constexpr std::array<std::string_view, 3> POST_ARGS = {"--data-binary", "@-", "--header"};

// A POST body and its kind.
struct Body {
    std::span<const uint8_t> bytes;
    Content content;
};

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

// Running curl: its pid, the read end of its stdout and the write end
// of its stdin (-1 when stdin is null).
struct Child {
    pid_t pid = 0;
    int out = -1;
    int in = -1;
};

// Where curl's stdin comes from.
enum class Input {
    Null,
    Piped,
};

// Rust `Command::new(CURL).args(args)` with stderr null, stdout piped and
// stdin null or piped.
std::optional<Child> start(std::span<const std::string> args, Input input) {
    int pipe[2];
    if (::pipe2(pipe, O_CLOEXEC) != 0) {
        return std::nullopt;
    }
    int in_pipe[2] = {-1, -1};
    if (input == Input::Piped && ::pipe2(in_pipe, O_CLOEXEC) != 0) {
        ::close(pipe[0]);
        ::close(pipe[1]);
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
    if (input == Input::Piped) {
        posix_spawn_file_actions_adddup2(&actions, in_pipe[0], STDIN_FILENO);
    } else {
        posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    }
    posix_spawn_file_actions_adddup2(&actions, pipe[1], STDOUT_FILENO);
    posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);

    pid_t pid = 0;
    const int r = posix_spawn(&pid, CURL, &actions, &attr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attr);
    ::close(pipe[1]);
    if (in_pipe[0] >= 0) {
        ::close(in_pipe[0]);
    }
    if (r != 0) {
        ::close(pipe[0]);
        if (in_pipe[1] >= 0) {
            ::close(in_pipe[1]);
        }
        return std::nullopt;
    }
    return Child{.pid = pid, .out = pipe[0], .in = in_pipe[1]};
}

// Rust `stdin.write_all(b)`: errors ignored by the caller.
void write_all(int fd, std::span<const uint8_t> bytes) {
    while (!bytes.empty()) {
        const ssize_t n = ::write(fd, bytes.data(), bytes.size());
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            return;
        }
        bytes = bytes.subspan(static_cast<size_t>(n));
    }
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

// One request; with a body it is a POST of plain text.
std::expected<Reply, NetError> send(const Fetch& req, std::optional<Body> body) {
    const std::string url = "https://" + std::string(req.host) + std::string(req.path);
    const std::string secs = std::to_string(std::max<int64_t>(req.timeout.count() / 1000, 1));
    const std::string limit = std::to_string(req.limit);
    // `-q` must come first to skip ~/.curlrc.
    std::vector<std::string> args = {
        "-q", "--silent", "--globoff", "--proto", "=https", "--max-redirs", "0", "--max-time", secs, "--max-filesize", limit,
        "--user-agent", std::string(req.agent), "--write-out", TRAILER, url,
    };
    if (body) {
        args.insert(args.end(), POST_ARGS.begin(), POST_ARGS.end());
        args.emplace_back(content::header(body->content));
    }
    // Rust refuses arguments with a NUL byte.
    for (const std::string& a : args) {
        if (a.find('\0') != std::string::npos) {
            return std::unexpected(NetError::Failed);
        }
    }
    const auto child = start(args, body ? Input::Piped : Input::Null);
    if (!child) {
        return std::unexpected(NetError::Failed);
    }
    // curl reads the whole body before it connects; closing stdin ends it.
    if (child->in >= 0) {
        write_all(child->in, body->bytes);
        ::close(child->in);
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

} // namespace

std::expected<Reply, NetError> get(const Fetch& req) {
    return send(req, std::nullopt);
}

std::expected<Reply, NetError> post(const Fetch& req, std::span<const uint8_t> body) {
    return send(req, Body{.bytes = body, .content = Content::Text});
}

std::expected<Reply, NetError> post_as(const Fetch& req, std::span<const uint8_t> body, Content content) {
    return send(req, Body{.bytes = body, .content = content});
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

TEST_CASE("trailer_splits_off_the_body") {
    auto r = util::must(split_trailer(bytes("{\"a\":\n1}\n200\n")));
    CHECK((r.status == 200 && r.location == std::nullopt && r.body == bytes("{\"a\":\n1}")));
    r = util::must(split_trailer(bytes("\n302\nhttps://x/y")));
    CHECK((r.status == 302 && r.location == std::optional<std::string>("https://x/y")));
    CHECK(!split_trailer(bytes("\n000\n")));
    CHECK(!split_trailer(bytes("x")));
}

#endif
