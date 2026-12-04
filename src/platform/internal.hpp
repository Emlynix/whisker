// Private helpers both backends share (Rust `platform/mod.rs`, private items).
#pragma once

#include <string_view>

#include "util.hpp"

namespace platform {

// Only web links may be opened: `file:`, `ms-settings:` or bare paths
// would let a string launch local programs.
inline bool is_web_url(std::string_view url) {
    constexpr std::string_view SCHEMES[2] = {"https://", "http://"};
    // Rust `char::is_whitespace` (Unicode White_Space) / `is_control` (Cc).
    const auto whitespace = [](char32_t c) {
        return (c >= 0x09 && c <= 0x0D) || c == 0x20 || c == 0x85 || c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) ||
               c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000;
    };
    const auto control = [](char32_t c) { return c <= 0x1F || (c >= 0x7F && c <= 0x9F); };

    bool scheme = false;
    for (std::string_view s : SCHEMES) {
        scheme = scheme || url.starts_with(s);
    }
    if (!scheme) {
        return false;
    }
    for (size_t i = 0; i < url.size();) {
        const char32_t c = utf8::next(url, i);
        if (whitespace(c) || control(c)) {
            return false;
        }
    }
    return true;
}

} // namespace platform
