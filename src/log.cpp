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
#include "log.hpp"

#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

#include "util.hpp"

namespace log_ {

namespace fs = std::filesystem;

namespace {

constexpr std::string_view FILE_ = "log.txt";
// The file is cut back to `KEEP` once it grows past `MAX`.
constexpr uint64_t MAX = 256 * 1024;
constexpr size_t KEEP = 128 * 1024;
// Most of the log handed out for a bug report.
constexpr size_t SHARE = 64 * 1024;
// Runs handed out: the one that went wrong and the current one.
constexpr size_t SHARE_RUNS = 2;
// Longest device string logged; firmware decides what it holds.
constexpr size_t NAME_MAX_ = 64;
// A panic waits this often, 1 ms apart, for a line being written.
constexpr uint32_t CRASH_TRIES = 50;

#ifndef _WIN32
// Linux: read and write for the owner only.
constexpr mode_t PRIVATE_MODE = 0600;
#endif

constexpr std::string_view START = "--- start";
constexpr std::string_view EXIT = "--- exit";
constexpr std::string_view CRASH = "CRASH";
constexpr std::string_view HANG = "HANG";
constexpr std::string_view RECOVERED = "RECOVERED";
// Column of the time, e.g. `"   12.400 "`.
constexpr int TIME_WIDTH = 9;

// ---- Rust std stand-ins ----------------------------------------------------

// Rust `char::is_control` (general category Cc).
constexpr bool is_control(char32_t c) {
    return c < 0x20 || (c >= 0x7F && c <= 0x9F);
}

// Rust `char::is_whitespace` (Unicode White_Space).
constexpr bool is_whitespace(char32_t c) {
    return (c >= 0x09 && c <= 0x0D) || c == 0x20 || c == 0x85 || c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) ||
           c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000;
}

// Rust `String::from_utf8_lossy`.
std::string lossy(std::string_view bytes) {
    return utf8::encode(utf8::chars(bytes));
}

// Rust `s.is_char_boundary(k)`.
bool char_boundary(std::string_view s, size_t k) {
    if (k == 0 || k == s.size()) {
        return true;
    }
    if (k > s.size()) {
        return false;
    }
    return (static_cast<unsigned char>(s[k]) & 0xC0) != 0x80;
}

// Rust `s.split_whitespace()`.
std::vector<std::string_view> words(std::string_view s) {
    std::vector<std::string_view> out;
    size_t from = 0;
    bool in_word = false;
    for (size_t i = 0; i < s.size();) {
        const size_t at = i;
        const char32_t c = utf8::next(s, i);
        if (is_whitespace(c)) {
            if (in_word) {
                out.push_back(s.substr(from, at - from));
            }
            in_word = false;
            continue;
        }
        if (!in_word) {
            from = at;
        }
        in_word = true;
    }
    if (in_word) {
        out.push_back(s.substr(from));
    }
    return out;
}

// Rust `s.lines()`: split at `\n`, a trailing `\r` dropped, no empty last line.
std::vector<std::string_view> lines(std::string_view text) {
    std::vector<std::string_view> out = util::split(text, '\n');
    if (!out.empty() && out.back().empty()) {
        out.pop_back();
    }
    for (std::string_view& l : out) {
        if (l.ends_with('\r')) {
            l.remove_suffix(1);
        }
    }
    return out;
}

// Rust `std::fs::read`.
std::optional<std::string> read_file(const fs::path& path) {
#ifdef _WIN32
    std::FILE* f = _wfopen(path.c_str(), L"rb");
#else
    // "e": close-on-exec, so child processes never inherit the file.
    std::FILE* f = std::fopen(path.c_str(), "rbe");
#endif
    if (f == nullptr) {
        return std::nullopt;
    }
    std::string out;
    char buf[4096];
    size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) {
        out.append(buf, n);
    }
    const bool failed = std::ferror(f) != 0;
    std::fclose(f);
    if (failed) {
        return std::nullopt;
    }
    return out;
}

// Rust `std::fs::write`.
bool write_file(const fs::path& path, std::string_view text) {
#ifdef _WIN32
    std::FILE* f = _wfopen(path.c_str(), L"wb");
#else
    std::FILE* f = std::fopen(path.c_str(), "wbe");
#endif
    if (f == nullptr) {
        return false;
    }
    const bool written = std::fwrite(text.data(), 1, text.size(), f) == text.size();
    return std::fclose(f) == 0 && written;
}

// Rust `(&file).write_all(bytes)` on a raw descriptor: no buffer, so a
// crash handler may call it.
bool write_all(int fd, std::span<const uint8_t> bytes) {
    size_t done = 0;
    while (done < bytes.size()) {
        const size_t left = bytes.size() - done;
#ifdef _WIN32
        const int n = _write(fd, bytes.data() + done, static_cast<unsigned>(left));
#else
        const ssize_t n = ::write(fd, bytes.data() + done, left);
#endif
        if (n <= 0) {
            return false;
        }
        done += static_cast<size_t>(n);
    }
    return true;
}

std::span<const uint8_t> bytes_of(std::string_view s) {
    return {reinterpret_cast<const uint8_t*>(s.data()), s.size()};
}

void close_fd(int fd) {
#ifdef _WIN32
    _close(fd);
#else
    ::close(fd);
#endif
}

// ---- the sink ----------------------------------------------------------------

std::string one_line(std::string_view text);
std::string_view tail(std::string_view text, size_t max);
double seconds();

struct Sink {
    fs::path path;
    // Rust `File`: an append-only descriptor, closed on drop.
    int file = -1;
    uint64_t size = 0;
    // Last line and how often it came again, so a dragged slider is one line.
    std::string last;
    uint32_t repeats = 0;

    Sink(fs::path p, int fd, uint64_t n) : path(std::move(p)), file(fd), size(n) {}
    Sink(Sink&& o) noexcept : path(std::move(o.path)), file(std::exchange(o.file, -1)), size(o.size), last(std::move(o.last)), repeats(o.repeats) {}
    Sink& operator=(Sink&&) = delete;
    ~Sink() {
        if (file >= 0) {
            close_fd(file);
        }
    }

    void line(std::string_view text);
    void flush_repeats();
    void put(std::string_view s);
    void shrink();
};

std::mutex SINK_LOCK;
std::optional<Sink> SINK;

// Rust `OnceLock<Instant>`: set once by `start`, read by any thread.
std::once_flag T0_ONCE;
std::atomic<bool> T0_SET{false};
std::chrono::steady_clock::time_point T0;

double seconds() {
    if (!T0_SET.load(std::memory_order_acquire)) {
        return 0.0;
    }
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - T0).count();
}

std::optional<Sink> open(const fs::path& path) {
#ifdef _WIN32
    const int fd = _wopen(path.c_str(), _O_WRONLY | _O_CREAT | _O_APPEND | _O_BINARY | _O_NOINHERIT, _S_IREAD | _S_IWRITE);
    if (fd < 0) {
        return std::nullopt;
    }
    struct _stat64 st{};
    const uint64_t size = _fstat64(fd, &st) == 0 ? static_cast<uint64_t>(st.st_size) : 0;
#else
    // The owner's eyes only: it tells which devices were used and when.
    ::chmod(path.c_str(), PRIVATE_MODE);
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, PRIVATE_MODE);
    if (fd < 0) {
        return std::nullopt;
    }
    struct stat st{};
    const uint64_t size = ::fstat(fd, &st) == 0 ? static_cast<uint64_t>(st.st_size) : 0;
#endif
    return std::optional<Sink>(std::in_place, path, fd, size);
}

void Sink::line(std::string_view text) {
    std::string t = one_line(text);
    if (t == last) {
        repeats += 1;
        return;
    }
    flush_repeats();
    put(util::format("%*.3f %s\n", TIME_WIDTH, seconds(), t.c_str()));
    last = std::move(t);
}

// "… 12 more times" for the line that kept coming.
void Sink::flush_repeats() {
    if (repeats == 0) {
        return;
    }
    const uint32_t n = std::exchange(repeats, 0);
    put(util::format("%*s %u more times\n", TIME_WIDTH, "", n));
}

void Sink::put(std::string_view s) {
    if (!write_all(file, bytes_of(s))) {
        return;
    }
    size += s.size();
    if (size > MAX) {
        shrink();
    }
}

// Rewrites the file with its newest `KEEP` bytes.
void Sink::shrink() {
    // Counted from zero either way: a file that cannot be rewritten
    // (held by a scanner) must not be re-read on every line.
    size = 0;
    const std::optional<std::string> bytes = read_file(path);
    if (!bytes) {
        return;
    }
    const std::string all = lossy(*bytes);
    if (!write_file(path, tail(all, KEEP))) {
        return;
    }
    if (std::optional<Sink> fresh = open(path)) {
        std::swap(file, fresh->file);
        size = fresh->size;
    }
}

// Line breaks inside a message would forge log lines; direction marks
// would reorder it on screen. Device names are what brings them in.
std::string one_line(std::string_view text) {
    // Line and paragraph separators, direction marks and overrides.
    constexpr std::pair<char32_t, char32_t> UNSAFE[3] = {{0x2028, 0x202E}, {0x2066, 0x2069}, {0x200E, 0x200F}};
    const auto bad = [&](char32_t c) {
        if (is_control(c)) {
            return true;
        }
        for (const auto& [lo, hi] : UNSAFE) {
            if (c >= lo && c <= hi) {
                return true;
            }
        }
        return false;
    };
    std::string out;
    for (size_t i = 0; i < text.size();) {
        const char32_t c = utf8::next(text, i);
        utf8::push(out, bad(c) ? U' ' : c);
    }
    return out;
}

// Where each run starts: a start mark at the beginning of a line (one
// inside a device name is no start).
std::vector<size_t> run_starts(std::string_view log) {
    size_t at = 0;
    std::vector<size_t> out;
    // Rust `split_inclusive('\n')`.
    while (at < log.size()) {
        const size_t nl = log.find('\n', at);
        const size_t end = nl == std::string_view::npos ? log.size() : nl + 1;
        if (log.substr(at, end - at).starts_with(START)) {
            out.push_back(at);
        }
        at = end;
    }
    return out;
}

// The last `n` runs of `log`.
std::string_view last_runs(std::string_view log, size_t n) {
    const std::vector<size_t> starts = run_starts(log);
    if (starts.size() < n) {
        return log;
    }
    return log.substr(starts[starts.size() - n]);
}

// The last whole lines of `text` that fit in `max` bytes.
std::string_view tail(std::string_view text, size_t max) {
    if (text.size() <= max) {
        return text;
    }
    size_t at = text.size() - max;
    while (!char_boundary(text, at)) {
        at += 1;
    }
    // Drop the line that was cut in half.
    const size_t nl = text.find('\n', at);
    if (nl == std::string_view::npos) {
        return text.substr(at);
    }
    return text.substr(nl + 1);
}

// Whether the last run in `log` crashed, or ended (without the exit
// line) while its window did not answer. A run that was merely killed,
// e.g. by a shutdown, is fine.
bool ended_badly(std::string_view log) {
    const std::string_view run = last_runs(log, 1);
    const auto mark = [](std::string_view l, std::string_view m) {
        const std::vector<std::string_view> w = words(l);
        for (size_t i = 0; i < w.size() && i < 2; i++) {
            if (w[i] == m) {
                return true;
            }
        }
        return false;
    };

    bool hung = false;
    bool exited = false;
    for (std::string_view l : lines(run)) {
        if (mark(l, CRASH)) {
            return true;
        }
        if (mark(l, HANG)) {
            hung = true;
        } else if (mark(l, RECOVERED)) {
            hung = false;
        }
        exited = l.starts_with(EXIT);
    }
    return hung && !exited;
}

} // namespace

// Rust `log!("mice: {} in {} ms", n, ms)`: one line with the time.
void log(const char* fmt, ...) {
    va_list args, again;
    va_start(args, fmt);
    va_copy(again, args);
    const int n = std::vsnprintf(nullptr, 0, fmt, args);
    va_end(args);
    std::string text;
    if (n > 0) {
        text.resize(static_cast<size_t>(n) + 1);
        std::vsnprintf(text.data(), text.size(), fmt, again);
        text.resize(static_cast<size_t>(n));
    }
    va_end(again);
    line(text);
}

// Opens the log in `dir` and starts a run with `header` (version, OS).
// Tells how the run before ended.
Last start(std::optional<fs::path> dir, std::string_view header) {
    std::call_once(T0_ONCE, [] {
        T0 = std::chrono::steady_clock::now();
        T0_SET.store(true, std::memory_order_release);
    });
    if (!dir) {
        return Last::Fine;
    }
    std::error_code ec;
    fs::create_directories(*dir, ec);
    const fs::path path = *dir / fs::path(FILE_);

    // The old log: judge its last run, keep its tail.
    const std::string old = lossy(read_file(path).value_or(std::string()));
    const Last last = ended_badly(old) ? Last::Crashed : Last::Fine;
    if (old.size() > KEEP) {
        write_file(path, tail(old, KEEP));
    }

    std::optional<Sink> sink = open(path);
    if (!sink) {
        return last;
    }
    sink->put(std::string(START) + " " + std::string(header) + "\n");
    const std::lock_guard guard(SINK_LOCK);
    SINK.reset();
    SINK.emplace(std::move(*sink));
    return last;
}

// One line with the seconds since start.
void line(std::string_view text) {
    const std::lock_guard guard(SINK_LOCK);
    if (SINK) {
        SINK->line(text);
    }
}

// The window stopped answering.
void hang(std::string_view text) {
    line(std::string(HANG) + " " + std::string(text));
}

// The window answers again.
void recovered(std::string_view text) {
    line(std::string(RECOVERED) + " " + std::string(text));
}

// A crash, from a panic hook. Waits only briefly for a line another
// thread is writing: the note must not hang the dying process.
void crash(std::string_view text) {
    const std::string l = util::format("%*.3f %s %s\n", TIME_WIDTH, seconds(), std::string(CRASH).c_str(), one_line(text).c_str());
    for (uint32_t i = 0; i < CRASH_TRIES; i++) {
        if (crash_raw(bytes_of(l))) {
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

// A crash, from an exception filter or signal handler: `line` is written
// as it is (it must hold `CRASH_MARK` and end in a newline). No
// allocation, no waiting: false when the log was busy.
bool crash_raw(std::span<const uint8_t> line) {
    if (!SINK_LOCK.try_lock()) {
        return false;
    }
    if (SINK) {
        write_all(SINK->file, line);
    }
    SINK_LOCK.unlock();
    return true;
}

// A name a device reports, fit for the log: short, on one line.
std::string name(std::string_view s) {
    const std::u32string cs = utf8::chars(one_line(s));
    return utf8::encode(std::u32string_view(cs).substr(0, NAME_MAX_));
}

// A clean end of the run.
void exit() {
    const std::lock_guard guard(SINK_LOCK);
    if (!SINK) {
        return;
    }
    SINK->flush_repeats();
    SINK->put(std::string(EXIT) + "\n");
    SINK.reset();
}

// The log for a bug report: the last run and the current one, so the
// user hands out what the notice is about, not weeks of history.
std::string text() {
    const std::lock_guard guard(SINK_LOCK);
    if (!SINK) {
        return std::string();
    }
    const std::string all = lossy(read_file(SINK->path).value_or(std::string()));
    return std::string(tail(last_runs(all, SHARE_RUNS), SHARE));
}

} // namespace log_

#ifdef WHISKER_TESTS
#ifdef _WIN32
#include <process.h>
#endif

#include "test.hpp"

using namespace log_;

namespace {

constexpr std::string_view HEAD = "--- start 2026-11-10 Whisker 0.9.0, Windows 11 26200\n";

std::string cat(std::initializer_list<std::string_view> parts) {
    std::string out;
    for (std::string_view p : parts) {
        out += p;
    }
    return out;
}

// Rust `s.matches(pat).count()`.
size_t count_of(std::string_view s, std::string_view pat) {
    size_t n = 0;
    for (size_t at = s.find(pat); at != std::string_view::npos; at = s.find(pat, at + pat.size())) {
        n++;
    }
    return n;
}

} // namespace

TEST_CASE("clean_and_killed_runs_are_fine") {
    CHECK(!ended_badly(""));
    CHECK(!ended_badly(cat({HEAD, "    0.012 mice: 2 in 38 ms\n--- exit\n"})));
    // Killed by a shutdown: no exit line, nothing wrong either.
    CHECK(!ended_badly(cat({HEAD, "    0.012 mice: 2 in 38 ms\n"})));
}

TEST_CASE("crash_is_bad_however_it_was_written") {
    CHECK(ended_badly(cat({HEAD, "    3.100 CRASH panic at src/app.rs:10: boom\n"})));
    CHECK(ended_badly(cat({HEAD, CRASH_MARK, "exception C0000005\n"})));
    // A mouse named CRASH is no crash.
    CHECK(!ended_badly(cat({HEAD, "    0.500 mouse \"CRASH\" opened\n--- exit\n"})));
}

TEST_CASE("hang_is_bad_only_when_the_run_died_in_it") {
    const std::string hang = cat({HEAD, "   17.900 HANG window not answering for 5 s\n"});
    CHECK(ended_badly(hang));
    CHECK(!ended_badly(cat({hang, "   23.100 RECOVERED after 10 s\n"})));
    // Slow but clean exit.
    CHECK(!ended_badly(cat({hang, "--- exit\n"})));
}

TEST_CASE("only_the_last_run_counts") {
    const std::string crashed = cat({HEAD, "    3.100 CRASH panic\n"});
    CHECK(!ended_badly(cat({crashed, HEAD, "--- exit\n"})));
    CHECK(ended_badly(cat({HEAD, "--- exit\n", crashed})));
}

TEST_CASE("tail_keeps_whole_lines") {
    const std::string_view text = "first line\nsecond line\nthird\n";
    CHECK_EQ(tail(text, 100), text);
    CHECK_EQ(tail(text, 10), "third\n");
    CHECK_EQ(tail(text, 20), "second line\nthird\n");
    // Never splits a character.
    CHECK_EQ(tail("ááá\nžž\n", 7), "žž\n");
}

TEST_CASE("messages_stay_on_one_line") {
    CHECK_EQ(one_line("name\r\n--- exit"), "name  --- exit");
    // Unicode line break, right-to-left override, escape, NUL.
    CHECK_EQ(one_line(std::string_view("a b‮c\x1b" "d\0e", 13)), "a b c d e");
    CHECK_EQ(name(std::string(200, 'x')).size(), NAME_MAX_);
}

TEST_CASE("a_device_name_cannot_fake_a_new_run") {
    // The name is logged after the crash; it must not hide it.
    const std::string log = cat({HEAD, "    3.100 CRASH panic\n    3.200 mouse: \"--- start\"\n"});
    CHECK(ended_badly(log));
}

TEST_CASE("only_the_last_two_runs_are_shared") {
    const std::string log = cat({HEAD, "    1.000 old\n--- exit\n", HEAD, "    2.000 bad\n", HEAD, "    3.000 now\n"});
    const std::string_view shared = last_runs(log, SHARE_RUNS);
    CHECK(!shared.contains("old"));
    CHECK((shared.contains("bad") && shared.contains("now")));
    // Fewer runs than asked for: everything.
    CHECK_EQ(last_runs("no start line\n", SHARE_RUNS), "no start line\n");
}

TEST_CASE("repeated_lines_fold_into_one") {
    // Its own sink: other tests may log through the shared one.
#ifdef _WIN32
    const int pid = _getpid();
#else
    const int pid = static_cast<int>(::getpid());
#endif
    std::error_code ec;
    const fs::path dir = fs::temp_directory_path(ec) / util::format("whisker-log-test-%d", pid);
    fs::create_directories(dir, ec);
    const fs::path path = dir / fs::path(FILE_);
    fs::remove(path, ec);

    {
        std::optional<Sink> s = open(path);
        CHECK(s.has_value());
        if (!s) {
            return;
        }
        for (int i = 0; i < 4; i++) {
            s->line("act Slider");
        }
        s->line("act Nav");
    }
    const std::string got = read_file(path).value_or(std::string());
    fs::remove_all(dir, ec);

    CHECK_EQ(count_of(got, "act Slider"), size_t{1});
    CHECK(got.contains("3 more times"));
    CHECK(got.ends_with("act Nav\n"));
}

// Stress: every thread logs (past `MAX`, so the file is cut back while
// others wait), a crash handler writes raw lines, the report reads the
// log, then the run ends. Meant for TSan/ASan (presets asan, tsan).
TEST_CASE("the_shared_log_takes_lines_from_every_thread") {
    constexpr int WRITERS = 4;
    constexpr int LINES = 1500;
#ifdef _WIN32
    const int pid = _getpid();
#else
    const int pid = static_cast<int>(::getpid());
#endif
    std::error_code ec;
    const fs::path dir = fs::temp_directory_path(ec) / util::format("whisker-log-stress-%d", pid);
    fs::remove_all(dir, ec);
    log_::start(dir, "stress");

    std::vector<std::thread> threads;
    for (int w = 0; w < WRITERS; w++) {
        threads.emplace_back([w] {
            for (int i = 0; i < LINES; i++) {
                log_::log("writer %d line %d of the stress test, long enough to fill the file", w, i);
            }
        });
    }
    threads.emplace_back([] {
        const std::string raw = std::string(CRASH_MARK) + "stress\n";
        for (int i = 0; i < LINES; i++) {
            (void)log_::crash_raw(bytes_of(raw));
        }
    });
    threads.emplace_back([] {
        for (int i = 0; i < 20; i++) {
            CHECK(!log_::text().empty());
        }
    });
    for (std::thread& t : threads) {
        t.join();
    }
    log_::exit();
    log_::log("after the end: nowhere");

    const std::string got = read_file(dir / fs::path(FILE_)).value_or(std::string());
    fs::remove_all(dir, ec);
    CHECK(got.size() <= MAX + 4096);
    CHECK(got.ends_with("--- exit\n"));
    CHECK(!got.contains("nowhere"));
    // No line was torn by another thread's write.
    for (std::string_view l : lines(got)) {
        const bool whole = l.starts_with(CRASH_MARK) || l.starts_with("---") || l.ends_with("fill the file") || l.ends_with("more times");
        CHECK(whole);
        if (!whole) {
            break;
        }
    }
}
#endif
