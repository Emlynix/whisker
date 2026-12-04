# Code rules (and where they come from)

Whisker was written in Rust until 0.9.2 (commit `5ab8d68`) and ported
from there to C++23, 1:1 in look and behaviour: same modules, same
names, same constants, same order of operations, same comments. The
Rust terms below say where a C++ construct comes from; new code follows
the same rules.

## Layout

```
Rust                               C++
src/foo.rs                         src/foo.hpp + src/foo.cpp
src/foo/bar.rs                     src/foo/bar.hpp + src/foo/bar.cpp
src/lib.rs                         src/whisker.hpp + src/whisker.cpp  (namespace whisker)
src/main.rs                        src/main.cpp
src/platform/mod.rs                src/platform/platform.hpp   (the contract)
src/platform/windows/x.rs          src/platform/windows/x.cpp  (implements platform.hpp)
src/platform/linux/x.rs            src/platform/linux/x.cpp
#[cfg(test)] mod tests { .. }      bottom of the same .cpp, inside #ifdef WHISKER_TESTS
include_str!("../data/mice.toml")  #embed "data/mice.toml"
```

Includes are relative to `src/`: `#include "hid_link.hpp"`,
`#include "platform/platform.hpp"`. Every header starts with
`#pragma once` and compiles on its own.

## Language rules

- C++23. No exceptions, no RTTI (`/EHs-c- /GR-`, `-fno-exceptions
  -fno-rtti`): never `throw`, `try`, `dynamic_cast`, `typeid`, and no
  throwing helpers (`std::stoi`, `.at()`, `std::function` on an empty
  target). Parse numbers with `std::from_chars`.
- No `<iostream>`, `<format>`, `<print>`, `<regex>`, `<sstream>`,
  `<locale>` (binary size). Format with `snprintf` or `util::fill`.
- Windows headers only inside `src/platform/windows/*.cpp`; GTK/Linux
  headers only inside `src/platform/linux/*.cpp`. Everything else is
  portable.
- `#ifndef NDEBUG` is `cfg(debug_assertions)`; `#ifdef _WIN32` is
  `cfg(windows)`; `#ifdef __linux__` is `cfg(target_os = "linux")`.

## Names

- One namespace per module, same path: `crate::view::buttons::draw` is
  `view::buttons::draw`. The platform backends both define
  `platform::window`, `platform::hid`, … exactly as `platform.hpp`
  declares them.
- Keep every Rust name as it is: `snake_case` functions and fields,
  `PascalCase` types and enum variants, `UPPER_CASE` constants.
  If a name is a C++ keyword or a common macro (`delete`, `default`,
  `new`, `small`, `near`, `min`, `max`, `ERROR`), append `_`.
- `pub` items go into the header. Everything else stays in the `.cpp`
  in an anonymous namespace (or `static`). Do not widen visibility.
  Private items that a sibling file of the same module needs (e.g.
  `impl App` spread over `app/*.rs`) go into `src/<module>/internal.hpp`.

## Types

| Rust | C++ |
|---|---|
| `u8 u16 u32 u64 i32 i64 usize f32 f64` | `uint8_t uint16_t uint32_t uint64_t int32_t int64_t size_t float double` |
| `String` / `&str` param / `&'static str` | `std::string` / `std::string_view` / `std::string_view` |
| `Vec<T>` / `&[T]` / `[T; N]` | `std::vector<T>` / `std::span<const T>` / `std::array<T, N>` |
| `Option<T>` / `Option<&T>` | `std::optional<T>` / `const T*` |
| `Result<T, E>` | `std::expected<T, E>` |
| `&T` / `&mut T` / `&'static T` | `const T&` / `T&` / `const T&` (or `const T*` in fields) |
| `Box<dyn Fn(A) -> R>` / `fn(A) -> R` | `std::function<R(A)>` / `R (*)(A)` |
| `HashMap` / `BTreeMap` / `HashSet` | `std::unordered_map` / `std::map` / `std::unordered_set` |
| `PathBuf` / `&Path` | `std::filesystem::path` / `const std::filesystem::path&` |
| `Duration` / `Instant` | `std::chrono::milliseconds` / `std::chrono::steady_clock::time_point` |
| unit-only `enum` | `enum class` (same variant order, same explicit values) |
| `enum` with data | `std::variant` of small structs named after the variants, inside a namespace or as nested types; match with `std::get_if` or `std::visit(util::overloaded{..})` |
| `struct` with `#[derive(PartialEq)]` | add `bool operator==(const T&) const = default;` |
| `#[derive(Default)]` | default member initialisers |
| `Mutex<T>` / `mpsc::channel` / `thread::spawn` | `std::mutex` + value / `util::Channel<T>` / `std::thread` |
| tuple return | `std::pair` / `std::tuple` / a small named struct when it reads better |

Option chains map to the C++23 monadic calls: `.map` → `.transform`,
`.and_then` → `.and_then`, `.or_else` → `.or_else`,
`.unwrap_or(x)` → `.value_or(x)`, `.filter(p)` → `util::filter(o, p)`.

## Semantics that differ

- Integer overflow: Rust panics in debug and has explicit
  `wrapping_*` / `saturating_*` / `checked_*`. Use the helpers in
  `util.hpp`; cast explicitly (`as u8` truncates: `static_cast<uint8_t>`).
- `as` from float to int saturates in Rust: use `util::to_int<T>(f)`.
- Slices are bounds-checked in Rust. Where Rust uses `.get(i)` keep the
  check; where it indexes directly and the index comes from outside
  (device replies, files, network) add the check – a panic there was a
  clean abort, in C++ it is memory corruption.
- Strings are UTF-8 bytes. `chars()`, `char_indices()`, `to_uppercase()`
  on non-ASCII text need the helpers in `util.hpp` (`utf8::*`).
- `unwrap()` / `expect()` / `unreachable!()` on "cannot happen":
  `util::must(opt)` / `util::unreachable()`, which abort.
- Float formatting: `{:.2}` → `snprintf("%.2f")`; mind that `snprintf`
  obeys the C locale – never call `setlocale`.

## Code style (owner's rules)

- Early returns, no deep nesting; braces on every `if`.
- No magic numbers or strings: keep the Rust constants.
- Function names under 30 characters; enums instead of bool parameters.
- Empty lines between logical blocks; a short comment says what and
  why – carry the Rust comments and ASCII diagrams over.
- Layers talk only to the layer below (view → app → mouse → drivers /
  protocol → hid_link → platform).

## Tests

Tests are written with [doctest](https://github.com/doctest/doctest)
(`src/third_party/doctest.h`, through `test.hpp`). Each Rust `#[test]`
is ported with the same name and the same assertions, at the bottom of
the module's `.cpp`:

```cpp
#ifdef WHISKER_TESTS
#include "test.hpp"

TEST_CASE("long_mouse_name_wraps_in_two_lines") {
    CHECK_EQ(first, "Logitech Marathon");
    CHECK(text_w(first, Size::Caption) <= W);
}
#endif
```

- `assert!` is `CHECK`, `assert_eq!` / `assert_ne!` are `CHECK_EQ` /
  `CHECK_NE`, a `panic!` in a test is `FAIL_CHECK("why")`. No
  `REQUIRE`: the build has no exceptions.
- doctest takes `CHECK(a == b)` apart to print both sides; a condition
  with `&&` or `||` needs its own brackets: `CHECK((a && b))`.
- `#[ignore]` tests are `TEST_CASE("name" * doctest::skip())`; run one
  with `whisker_tests --no-skip --test-case=name`.

Build and run the tests of chosen files (they are compiled together with
`tests/test_main.cpp` and `-DWHISKER_TESTS`):

```
bash tools/check.sh src/keys.cpp src/theme.cpp            # Windows (Git Bash)
wsl -e bash tools/check.sh src/keys.cpp src/theme.cpp     # Linux
NAME=mine bash tools/check.sh src/keys.cpp -- -tc=*theme*  # own build dir, test filter
SYNTAX=1 bash tools/check.sh src/a.hpp src/b.cpp          # compile only
```

Pass every `.cpp` the test binary needs to link. Once the whole app
builds: `zig build test` (see `build.zig`).

The only compiler is Zig's (`zig c++`: Clang with libc++), for both
systems. libc++ has no `std::move_only_function`: use `util::MoveFn<R(A)>`
(`util::Job` for `void()`).

## Generated and converted files

- Where Rust has `include_str!` / `include_bytes!`, use `#embed` with
  the path from the repository root (`data/mice.toml`,
  `src/devices/snapshot.txt`, `bundle/linux/70-whisker.rules`,
  `assets/icon.ico`, `assets/fonts/*.ttf`):

  ```cpp
  constexpr unsigned char MICE_BYTES[] = {
  #embed "data/mice.toml"
  };
  const std::string_view MICE(reinterpret_cast<const char*>(MICE_BYTES), sizeof MICE_BYTES);
  ```

- `src/i18n_tables.inc`: the 13 translation tables (`EN`, `SK`, … as
  `constexpr std::array<std::string_view, COUNT>`), included by
  `i18n.cpp`. Converted from `i18n.rs` once; edited by hand since.
- `WHISKER_VERSION` (a string literal define, from `build.zig.zon`) is `env!("CARGO_PKG_VERSION")`.

## Conventions fixed by the headers

The headers in `src/` are the contract; implement against them.

- Data-carrying enums come in two shapes, both `std::variant`:
  `struct E : std::variant<e::A, e::B> { using variant::variant; }`
  (protocol, mouse, devices, update, gfx, theme, tray, shell; tuple
  fields are `_0`, `_1`) and `using E = std::variant<e::A, e::B>` (view,
  app; named fields). Case structs live in a snake_case namespace named
  after the enum. `std::get_if` and `std::visit` work on both.
- Methods of plain enums are free functions in a snake_case namespace
  (`polling_rate::hz(r)`, `gfx::size::px(s)`) or plain functions
  (`view::nav(page)`, `i18n::code(lang)`).
- Trait objects: a Rust `trait` used as `Box<dyn Trait>` / `&mut dyn
  Trait` is an abstract class with pure virtual methods and a virtual
  destructor; `Box<dyn Trait>` is `std::unique_ptr<Trait>`, `&mut dyn
  Trait` is `Trait&`. Calls go through the vtable only, so no RTTI is
  needed; never downcast. Example: `edition::Edition`.
- Generic traits used only for static dispatch (`Hidpp<W: Wire>`) are
  a C++20 `concept` plus a class template; the members are defined in
  the module's `.cpp` and explicitly instantiated there.
- Private items that the ported `#[cfg(test)]` tests reach are opened
  to a test struct with `friend struct XTest;` inside
  `#ifdef WHISKER_TESTS`; never widen them to `public`.
- Rust `crate::log` is `namespace log_` (`::log` is `<cmath>`'s); the
  `log!` macro is the printf-style `log_::log(fmt, ...)`.
- Rust `Type::new()` is `Type::new_()`; names clashing with a method or
  keyword end in `_`; private fields of classes end in `_`.
- Inside `namespace platform`, write other modules from the global
  namespace (`::gfx::Color`), because `platform::gfx` exists.
- You may fix your own module's header when the implementation shows it
  is wrong. A change to another module's header must be minimal; report it.
- While modules are still missing, a test binary may not link. Put
  stand-ins for functions of modules that have no `.cpp` yet into
  `tests/stubs/<your-area>_stub.cpp` (never into `src/`), and list them
  in your report so they can be deleted later.
