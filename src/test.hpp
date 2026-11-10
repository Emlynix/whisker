// Tiny test harness: Rust `#[test]` functions ported 1:1. Only compiled
// with WHISKER_TESTS; tests/test_main.cpp runs everything registered.
#pragma once

#ifdef WHISKER_TESTS

#include <cstdio>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace test {

struct Case {
    const char* name;
    const char* file;
    void (*run)();
    bool ignored;
};

inline std::vector<Case>& cases() {
    static std::vector<Case> all;
    return all;
}

// Failures of the test that is running now.
inline int& failures() {
    static int n = 0;
    return n;
}

struct Register {
    Register(const char* name, const char* file, void (*run)(), bool ignored) {
        cases().push_back({name, file, run, ignored});
    }
};

inline void fail(const char* file, int line, const char* expr) {
    std::printf("    FAILED %s:%d: %s\n", file, line, expr);
    failures() += 1;
}

// Values the harness can print next to a failed CHECK_EQ.
inline std::string show(std::string_view s) {
    return "\"" + std::string(s) + "\"";
}
inline std::string show(const char* s) {
    return show(std::string_view(s));
}
inline std::string show(const std::string& s) {
    return show(std::string_view(s));
}
inline std::string show(bool b) {
    return b ? "true" : "false";
}
template <class T>
std::string show(const T& v) {
    if constexpr (std::is_enum_v<T>) {
        return std::to_string(static_cast<long long>(v));
    } else if constexpr (std::is_arithmetic_v<T>) {
        return std::to_string(v);
    } else {
        return "?";
    }
}

template <class A, class B>
void check_eq(const A& a, const B& b, const char* file, int line, const char* expr) {
    if (a == b) {
        return;
    }
    fail(file, line, expr);
    std::printf("      left:  %s\n      right: %s\n", show(a).c_str(), show(b).c_str());
}

} // namespace test

#define TEST_IMPL(name, ignored)                                                        \
    static void test_##name();                                                          \
    static const ::test::Register register_##name(#name, __FILE__, test_##name, ignored); \
    static void test_##name()

// `#[test] fn name()`.
#define TEST(name) TEST_IMPL(name, false)
// `#[test] #[ignore] fn name()`: listed, run only with `--ignored`.
#define TEST_IGNORED(name) TEST_IMPL(name, true)

// `assert!(cond)`.
#define CHECK(cond)                                      \
    do {                                                 \
        if (!(cond)) {                                   \
            ::test::fail(__FILE__, __LINE__, #cond);     \
        }                                                \
    } while (0)

// `assert_eq!(a, b)` / `assert_ne!(a, b)`.
#define CHECK_EQ(a, b) ::test::check_eq((a), (b), __FILE__, __LINE__, #a " == " #b)
#define CHECK_NE(a, b) CHECK(!((a) == (b)))

#endif // WHISKER_TESTS
