// Drawing vocabulary of the view: geometry, colors, text style. The
// drawing surface `Gfx` comes from the platform backend and works in
// device-independent pixels.
#pragma once

#include <cstdint>
#include <variant>

namespace platform::gfx {
class Gfx;
}

namespace gfx {

// Rust `pub use crate::platform::gfx::Gfx`. The full class is in
// platform/platform.hpp, included at the end of this header.
using Gfx = ::platform::gfx::Gfx;

struct Rect {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;

    static constexpr Rect new_(float x, float y, float w, float h) {
        return Rect{x, y, w, h};
    }

    constexpr bool contains(float px, float py) const {
        return px >= x && px < x + w && py >= y && py < y + h;
    }

    // Shrinks by `d` on every side.
    constexpr Rect inset(float d) const {
        return Rect::new_(x + d, y + d, w - 2.0f * d, h - 2.0f * d);
    }

    bool operator==(const Rect&) const = default;
};

// `0xRRGGBB` with alpha `0..=255`. Rust tuple struct `Color(u32, u8)`.
struct Color {
    uint32_t _0 = 0;
    uint8_t _1 = 0;

    static constexpr Color rgb(uint32_t v) {
        return Color{v, 255};
    }

    bool operator==(const Color&) const = default;
};

// Type ramp (Fluent 2): the only text sizes of the UI.
//
//  Caption 12   notes, axis labels      Subtitle 20  dialog titles, tile values
//  Label   12   UPPER-CASE captions     Title    28  page titles, card values
//  Body    14   text, rows, buttons     Hero     40  battery level
//  Large   16   emphasis, tile titles
enum class Size {
    Caption,
    // Upper-case section caption: Semibold, letter-spaced.
    Label,
    Body,
    Large,
    Subtitle,
    Title,
    Hero,
};

// Optical size of the UI font: Text cut for small sizes, Display from 20 px.
// Linux: one family (Pango).
enum class Face {
    Text,
    Display,
};

// `impl Size`. `DISPLAY_FROM` and `LABEL_TRACKING` are private in Rust;
// they sit here because the functions are constexpr.
namespace size {

inline constexpr float DISPLAY_FROM = 20.0f;
inline constexpr float LABEL_TRACKING = 0.4f;

constexpr float px(Size self) {
    switch (self) {
    case Size::Caption:
    case Size::Label:
        return 12.0f;
    case Size::Body:
        return 14.0f;
    case Size::Large:
        return 16.0f;
    case Size::Subtitle:
        return 20.0f;
    case Size::Title:
        return 28.0f;
    case Size::Hero:
        return 40.0f;
    }
    return 14.0f;
}

// Extra space after each character, in DIPs.
constexpr float tracking(Size self) {
    if (self == Size::Label) {
        return LABEL_TRACKING;
    }
    return 0.0f;
}

constexpr Face face(Size self) {
    return px(self) >= DISPLAY_FROM ? Face::Display : Face::Text;
}

} // namespace size

namespace seg {

// Starts a new figure.
struct Move {
    float _0 = 0.0f;
    float _1 = 0.0f;
    bool operator==(const Move&) const = default;
};

struct Line {
    float _0 = 0.0f;
    float _1 = 0.0f;
    bool operator==(const Line&) const = default;
};

// Cubic Bezier: two control points, then the end point.
struct Curve {
    float _0 = 0.0f;
    float _1 = 0.0f;
    float _2 = 0.0f;
    float _3 = 0.0f;
    float _4 = 0.0f;
    float _5 = 0.0f;
    bool operator==(const Curve&) const = default;
};

// Closes the figure back to its `Move`.
struct Close {
    bool operator==(const Close&) const = default;
};

} // namespace seg

// Outline step of a path (`Gfx::fill_path`, `Gfx::stroke_path`) in DIPs.
struct Seg : std::variant<seg::Move, seg::Line, seg::Curve, seg::Close> {
    using variant::variant;
    bool operator==(const Seg&) const = default;
};

enum class Weight {
    Normal,
    Semibold,
    Bold,
};

enum class Align {
    Left,
    Center,
    Right,
    // Top-left, wrapped at word boundaries.
    Wrap,
};

} // namespace gfx

// Completes `gfx::Gfx` for every user of this header.
#include "platform/platform.hpp"
