// Small helpers that stand in for Rust language features. See PORTING.md.
// Append new general helpers at the end; module-specific ones stay in
// their module.
#pragma once

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <expected>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace util {

// `std::visit(overloaded{[](A&) {..}, [](B&) {..}}, v)` = Rust `match`.
template <class... Ts>
struct overloaded : Ts... {
    using Ts::operator()...;
};
template <class... Ts>
overloaded(Ts...) -> overloaded<Ts...>;

// Rust `unreachable!()` / a failed `unwrap()`: stop, never continue.
[[noreturn]] inline void unreachable() {
    std::abort();
}

// Rust `opt.unwrap()` where None cannot happen.
template <class T>
T& must(std::optional<T>& o) {
    if (!o) {
        unreachable();
    }
    return *o;
}
template <class T>
const T& must(const std::optional<T>& o) {
    if (!o) {
        unreachable();
    }
    return *o;
}
template <class T>
T& must(T* p) {
    if (p == nullptr) {
        unreachable();
    }
    return *p;
}

// Rust `opt.filter(pred)`.
template <class T, class P>
std::optional<T> filter(std::optional<T> o, P pred) {
    if (o && pred(*o)) {
        return o;
    }
    return std::nullopt;
}

// ---- integers -------------------------------------------------------------

template <class T>
constexpr T saturating_sub(T a, T b) {
    static_assert(std::is_unsigned_v<T>);
    return a > b ? static_cast<T>(a - b) : T{0};
}

template <class T>
constexpr T saturating_add(T a, T b) {
    static_assert(std::is_unsigned_v<T>);
    const T max = std::numeric_limits<T>::max();
    return a > static_cast<T>(max - b) ? max : static_cast<T>(a + b);
}

template <class T>
constexpr T wrapping_add(T a, T b) {
    static_assert(std::is_unsigned_v<T>);
    return static_cast<T>(a + b);
}

template <class T>
constexpr T wrapping_sub(T a, T b) {
    static_assert(std::is_unsigned_v<T>);
    return static_cast<T>(a - b);
}

template <class T>
constexpr std::optional<T> checked_add(T a, T b) {
    static_assert(std::is_unsigned_v<T>);
    if (a > static_cast<T>(std::numeric_limits<T>::max() - b)) {
        return std::nullopt;
    }
    return static_cast<T>(a + b);
}

template <class T>
constexpr std::optional<T> checked_mul(T a, T b) {
    static_assert(std::is_unsigned_v<T>);
    if (b != 0 && a > static_cast<T>(std::numeric_limits<T>::max() / b)) {
        return std::nullopt;
    }
    return static_cast<T>(a * b);
}

// Rust `x as T` from a float: saturates, NaN becomes 0.
template <class T, class F>
constexpr T to_int(F f) {
    static_assert(std::is_integral_v<T> && std::is_floating_point_v<F>);
    if (f != f) {
        return T{0};
    }
    if (f <= static_cast<F>(std::numeric_limits<T>::min())) {
        return std::numeric_limits<T>::min();
    }
    if (f >= static_cast<F>(std::numeric_limits<T>::max())) {
        return std::numeric_limits<T>::max();
    }
    return static_cast<T>(f);
}

// Rust `f32::round()`: half away from zero.
inline float round(float f) {
    return f < 0.0f ? -static_cast<float>(static_cast<long long>(-f + 0.5f)) : static_cast<float>(static_cast<long long>(f + 0.5f));
}

// ---- strings --------------------------------------------------------------

// Rust `s.trim()` (ASCII whitespace is enough for our inputs).
inline std::string_view trim(std::string_view s) {
    const auto space = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    while (!s.empty() && space(s.front())) {
        s.remove_prefix(1);
    }
    while (!s.empty() && space(s.back())) {
        s.remove_suffix(1);
    }
    return s;
}

// Rust `s.strip_prefix(p)`.
inline std::optional<std::string_view> strip_prefix(std::string_view s, std::string_view p) {
    if (!s.starts_with(p)) {
        return std::nullopt;
    }
    return s.substr(p.size());
}

// Rust `s.split(sep)`: empty pieces kept.
inline std::vector<std::string_view> split(std::string_view s, char sep) {
    std::vector<std::string_view> out;
    size_t from = 0;
    while (true) {
        const size_t at = s.find(sep, from);
        if (at == std::string_view::npos) {
            out.push_back(s.substr(from));
            return out;
        }
        out.push_back(s.substr(from, at - from));
        from = at + 1;
    }
}

// Rust `s.to_ascii_lowercase()`.
inline std::string ascii_lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return out;
}

// `printf` into a std::string; the C locale is never changed, so "." stays
// the decimal point.
// A C-variadic function, so GCC and MinGW check every call's arguments
// against its format string (a template would hide them).
#if defined(__MINGW32__)
__attribute__((format(gnu_printf, 1, 2)))
#elif defined(__GNUC__)
__attribute__((format(printf, 1, 2)))
#endif
inline std::string format(const char* fmt, ...) {
    va_list args, again;
    va_start(args, fmt);
    va_copy(again, args);
    const int n = std::vsnprintf(nullptr, 0, fmt, args);
    va_end(args);

    std::string out;
    if (n > 0) {
        out.resize(static_cast<size_t>(n));
        std::vsnprintf(out.data(), out.size() + 1, fmt, again);
    }
    va_end(again);
    return out;
}

// ---- threads --------------------------------------------------------------

// Why a receive came back without a value.
enum class RecvError { Timeout, Disconnected };

// Rust `mpsc::channel`: many senders, one receiver, unbounded. Rust
// disconnects when the last sender is dropped; here the sending side
// calls `close()`. Values sent before the close are still delivered.
template <class T>
class Channel {
public:
    // False when the channel is closed (Rust `send` on a dropped receiver).
    bool send(T v) {
        {
            std::lock_guard lock(m_);
            if (closed_) {
                return false;
            }
            q_.push_back(std::move(v));
        }
        cv_.notify_one();
        return true;
    }

    // Rust: dropping the sender. Wakes a waiting receiver.
    void close() {
        {
            std::lock_guard lock(m_);
            closed_ = true;
        }
        cv_.notify_all();
    }

    // Rust `recv()`: blocks; None once closed and drained.
    std::optional<T> recv() {
        std::unique_lock lock(m_);
        cv_.wait(lock, [this] { return !q_.empty() || closed_; });
        return pop();
    }

    // Rust `try_recv()`: None when empty (or closed and drained).
    std::optional<T> try_recv() {
        std::lock_guard lock(m_);
        return pop();
    }

    // Rust `recv_timeout(d)`.
    template <class Rep, class Period>
    std::expected<T, RecvError> recv_timeout(std::chrono::duration<Rep, Period> d) {
        std::unique_lock lock(m_);
        cv_.wait_for(lock, d, [this] { return !q_.empty() || closed_; });
        if (auto v = pop()) {
            return std::move(*v);
        }
        return std::unexpected(closed_ ? RecvError::Disconnected : RecvError::Timeout);
    }

private:
    // Caller holds the lock.
    std::optional<T> pop() {
        if (q_.empty()) {
            return std::nullopt;
        }
        T v = std::move(q_.front());
        q_.pop_front();
        return v;
    }

    std::mutex m_;
    std::condition_variable cv_;
    std::deque<T> q_;
    bool closed_ = false;
};

// Rust `Box<dyn FnOnce(A) -> R + Send>`: a callable that owns what it
// captured and can only be moved. `std::move_only_function` is missing
// in libc++.
//
//   util::Job job = [file = std::move(file)] { save(file); };
//   job();
template <typename Sig>
class MoveFn;

template <typename R, typename... Args>
class MoveFn<R(Args...)> {
  public:
    MoveFn() = default;

    template <typename F>
        requires(!std::is_same_v<std::decay_t<F>, MoveFn>)
    MoveFn(F&& f) : target_(new std::decay_t<F>(std::forward<F>(f))), call_(&call<std::decay_t<F>>), drop_(&drop<std::decay_t<F>>) {}

    MoveFn(MoveFn&& other) noexcept : target_(other.target_), call_(other.call_), drop_(other.drop_) { other.target_ = nullptr; }

    MoveFn& operator=(MoveFn&& other) noexcept {
        if (this == &other) {
            return *this;
        }
        reset();
        target_ = std::exchange(other.target_, nullptr);
        call_ = other.call_;
        drop_ = other.drop_;
        return *this;
    }

    MoveFn(const MoveFn&) = delete;
    MoveFn& operator=(const MoveFn&) = delete;

    ~MoveFn() { reset(); }

    explicit operator bool() const { return target_ != nullptr; }

    // An empty one cannot be called (Rust's box is never empty).
    R operator()(Args... args) {
        if (target_ == nullptr) {
            std::abort();
        }
        return call_(target_, std::forward<Args>(args)...);
    }

  private:
    template <typename F>
    static R call(void* target, Args... args) {
        return (*static_cast<F*>(target))(std::forward<Args>(args)...);
    }

    template <typename F>
    static void drop(void* target) {
        delete static_cast<F*>(target);
    }

    void reset() {
        if (target_ != nullptr) {
            drop_(target_);
        }
        target_ = nullptr;
    }

    void* target_ = nullptr;
    R (*call_)(void*, Args...) = nullptr;
    void (*drop_)(void*) = nullptr;
};

using Job = MoveFn<void()>;

} // namespace util

// ---- UTF-8 ------------------------------------------------------------------

namespace utf8 {

// Decodes the code point starting at `s[i]` and moves `i` past it. Invalid
// bytes come back as U+FFFD, one byte at a time (like `String::from_utf8_lossy`).
inline char32_t next(std::string_view s, size_t& i) {
    const auto byte = [&](size_t k) { return static_cast<unsigned char>(s[k]); };
    const unsigned char b0 = byte(i);
    const size_t len = b0 < 0x80 ? 1 : (b0 >> 5) == 0x6 ? 2 : (b0 >> 4) == 0xE ? 3 : (b0 >> 3) == 0x1E ? 4 : 0;
    if (len == 0 || i + len > s.size()) {
        i += 1;
        return 0xFFFD;
    }
    char32_t cp = len == 1 ? b0 : b0 & (0xFF >> (len + 1));
    for (size_t k = 1; k < len; k++) {
        if ((byte(i + k) & 0xC0) != 0x80) {
            i += 1;
            return 0xFFFD;
        }
        cp = (cp << 6) | (byte(i + k) & 0x3F);
    }
    i += len;
    return cp;
}

// Rust `s.chars().collect()`.
inline std::u32string chars(std::string_view s) {
    std::u32string out;
    for (size_t i = 0; i < s.size();) {
        out.push_back(next(s, i));
    }
    return out;
}

// Rust `s.chars().count()`.
inline size_t count(std::string_view s) {
    size_t n = 0;
    for (size_t i = 0; i < s.size(); n++) {
        next(s, i);
    }
    return n;
}

// Rust `String::push(char)`.
inline void push(std::string& out, char32_t cp) {
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

// Rust `chars.iter().collect::<String>()`.
inline std::string encode(std::u32string_view s) {
    std::string out;
    for (char32_t cp : s) {
        push(out, cp);
    }
    return out;
}

} // namespace utf8
