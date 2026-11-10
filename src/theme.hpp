// Color themes. `System` follows the OS light/dark app setting.
#pragma once

#include <array>
#include <cstddef>
#include <string_view>
#include <variant>

#include "gfx.hpp"

namespace theme {

using gfx::Color;

struct Theme {
    std::string_view id;
    std::string_view name;
    bool dark;
    Color bg;
    Color card;
    Color card_hi;
    Color border;
    Color hover;
    Color text;
    Color muted;
    // Secondary text, still >= 4.5:1 (WCAG AA) on `bg`, `card`, `card_hi`.
    Color subtle;
    // Decoration and disabled items only, never information.
    Color faint;
    Color accent;
    Color accent_soft;
    Color accent_hover;
    Color on_accent;
    Color good;
    Color warn;
    Color bad;
    Color scrim;
};

extern const std::array<Theme, 9> THEMES;

namespace choice {

struct System {
    bool operator==(const System&) const = default;
};

// Index into `THEMES`.
struct Fixed {
    size_t _0 = 0;
    bool operator==(const Fixed&) const = default;
};

} // namespace choice

// User's pick: follow the OS, or a fixed theme by index into `THEMES`.
struct Choice : std::variant<choice::System, choice::Fixed> {
    using variant::variant;
    bool operator==(const Choice&) const = default;

    std::string_view id() const;

    static Choice from_id(std::string_view id);
};

const Theme& current();

// Applies a choice; `System` reads the OS setting now.
void apply(Choice c);

} // namespace theme
