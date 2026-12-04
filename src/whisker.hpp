// Whisker: lightweight control app for gaming mice (first: White Shark Lionel).
// Sets DPI and polling rate, shows battery and usage statistics, lives
// in the notification area.
//
// The whole app is this library; an executable only calls `run`. That
// lets another edition be built around the same code.
//
// Rust `lib.rs`. The Rust functions read `std::env::args()`; here the
// executable's `main` hands over `argc` / `argv` (`platform::args`).
#pragma once

#include <memory>
#include <string_view>

namespace edition {
class Edition;
}

namespace whisker {

// Product name: window title, install folder, registry keys. Rust `crate::APP_NAME`.
inline constexpr std::string_view APP_NAME = "Whisker";

// Runs the app with an edition attached to it (`edition`): the body
// of another executable's `main`.
void run_edition(std::unique_ptr<edition::Edition> edition, int argc, char** argv);

// Runs the app until it quits: the body of an executable's `main`.
void run(int argc, char** argv);

} // namespace whisker

// The crate root's constant, written `crate::APP_NAME` in Rust.
using whisker::APP_NAME;
