// Whisker: lightweight control app for gaming mice (first: White Shark Lionel).
// Sets DPI and polling rate, shows battery and usage statistics, lives
// in the notification area.
#pragma once

#include <string_view>

// Product name: window title, install folder, registry keys. Rust `crate::APP_NAME`.
inline constexpr std::string_view APP_NAME = "Whisker";
