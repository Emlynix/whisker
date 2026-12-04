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

// Type ramp: the only text styles of the UI. Two faces with strict
// roles: `Ui` (Inter) for words, `Mono` (JetBrains Mono) for numbers,
// values, the page title and tags.
//
//  Ui    Caption 12  notes, descriptions     Mono  Tag     10  PRO tag
//        Label   12  small captions                Key     11  key caps, scales
//        Body    13  text, rows, buttons           Fine    12  second line of a segment
//        Large   14  emphasis                      Value   13  values, segments, inputs
//        Subtitle 16 dialog titles                 AppName 12  "WHISKER", spaced
//                                                  Title   18  page title, spaced
//                                                  Hero    28  big numbers, tightened
//                                                  Term    14  cells of the text mode
enum class Size {
    Caption,
    Label,
    Body,
    Large,
    Subtitle,
    Tag,
    Key,
    Fine,
    Value,
    AppName,
    Title,
    Hero,
    Term,
};

// Font family of a text style.
enum class Face {
    Ui,
    Mono,
};

// `impl Size`.
namespace size {

constexpr float px(Size self) {
    switch (self) {
    case Size::Tag:
        return 10.0f;
    case Size::Key:
        return 11.0f;
    case Size::Caption:
    case Size::Label:
    case Size::Fine:
    case Size::AppName:
        return 12.0f;
    case Size::Body:
    case Size::Value:
        return 13.0f;
    case Size::Large:
    case Size::Term:
        return 14.0f;
    case Size::Subtitle:
        return 16.0f;
    case Size::Title:
        return 18.0f;
    case Size::Hero:
        return 28.0f;
    }
    return 13.0f;
}

// Extra space after each character, in DIPs (negative tightens):
// 0.1 em for the tag and the app name, 0.04 em for the page title,
// -0.03 em for big numbers.
constexpr float tracking(Size self) {
    switch (self) {
    case Size::Tag:
        return 1.0f;
    case Size::AppName:
        return 1.2f;
    case Size::Title:
        return 0.72f;
    case Size::Hero:
        return -0.84f;
    default:
        return 0.0f;
    }
}

constexpr Face face(Size self) {
    switch (self) {
    case Size::Tag:
    case Size::Key:
    case Size::Fine:
    case Size::Value:
    case Size::AppName:
    case Size::Title:
    case Size::Hero:
    case Size::Term:
        return Face::Mono;
    default:
        return Face::Ui;
    }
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
    Medium,
    Semibold,
    // The bundled fonts end at Semibold: drawn as that.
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
