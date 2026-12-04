// Color themes. `System` follows the OS light/dark app setting.
#pragma once

#include <array>
#include <cstddef>
#include <string_view>
#include <variant>

#include "gfx.hpp"

namespace theme {

using gfx::Color;

// Colors of one theme, by role (design tokens). Themes change colors
// only: layout, sizes and fonts are the same in all of them.
//
//  side  title bar, sidebar, status bar     line   hairlines, dividers
//  bg    content area                       line2  control borders
//  panel panels, dialogs                    input  inputs, selects, segments
//  sel   selected nav item, hover           track  slider and progress track
//  acc   accent as TEXT and outlines        acc_fill  accent as FILL
//  acc_on  text on acc_fill                 acc_soft  selected segment / row
struct Theme {
    std::string_view id;
    std::string_view name;
    bool dark;
    Color bg;
    Color side;
    Color panel;
    Color sel;
    Color line;
    Color line2;
    Color text;
    // Secondary text; passes 4.5:1 (WCAG AA) on `bg`, `side` and `panel`.
    Color muted;
    Color acc;
    Color acc_fill;
    Color acc_on;
    Color acc_soft;
    Color ok;
    Color input;
    Color track;
    Color warn;
    Color bad;
    Color scrim;
    // Names from before the redesign, until every screen is redrawn.
    Color card;
    Color card_hi;
    Color border;
    Color hover;
    Color subtle;
    // Decoration and disabled items only, never information.
    Color faint;
    Color accent;
    Color accent_soft;
    Color accent_hover;
    Color on_accent;
    Color good;
};

// The design's four palettes. More can follow; a theme is only colors.
extern const std::array<Theme, 4> THEMES;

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
