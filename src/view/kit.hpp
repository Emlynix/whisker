// Drawing kit of an attached edition (`crate::edition`): the controls
// of the pages, handed out through a narrow public face. A page drawn
// with it looks like the built-in ones and cannot reach the rest of
// the view.
//
//  edition page  ->  Ui (this file)  ->  Frame (private)  ->  Gfx
//  control id u16 ->  Act::Ext(id)   ->  hit of the frame
//
// `kit::page` (pub(super)) is in view/internal.hpp.
#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "gfx.hpp"

namespace view {

// Private to the view (view/internal.hpp); `Ui` only holds it.
struct Frame;

} // namespace view

namespace view::kit {

// Height of a segmented control.
inline constexpr float SEGMENT_H = 30.0f;
// Header row of a panel.
inline constexpr float PANEL_HEAD = 36.0f;
// Padding inside a panel.
inline constexpr float PANEL_PAD = 12.0f;
// Space between two panels.
inline constexpr float PANEL_GAP = 12.0f;
// Height of a checkbox with its label.
inline constexpr float CHECK_H = 22.0f;

// Colors of the current theme, by role.
struct Palette {
    gfx::Color bg;
    gfx::Color panel;
    gfx::Color sel;
    gfx::Color line;
    gfx::Color line2;
    gfx::Color text;
    gfx::Color muted;
    gfx::Color acc;
    gfx::Color acc_fill;
    gfx::Color acc_on;
    gfx::Color acc_soft;
    gfx::Color input;
    gfx::Color track;
    gfx::Color ok;
    gfx::Color warn;
    gfx::Color bad;
};

// The current theme's colors.
Palette palette();

// Estimated width of `text` in DIPs.
float text_w(std::string_view text, gfx::Size size);

// One cell of a segmented control.
struct Choice {
    uint16_t id;
    std::string label;
    bool selected;
};

// A setting row: its name and a short description left, the control right.
// Rust `Row<'a>`: the texts are borrowed.
struct Row {
    std::string_view title;
    std::string_view desc;
    // Height of the control itself.
    float control_h;

    // Height of the row in a panel `w` wide.
    float height(float w) const;
};

// Whether a row is the first of its panel (no hairline above it).
enum class Order {
    First,
    Next,
};

// Weight of a button in its panel.
enum class Rank {
    Primary,
    Plain,
};

// State of a checkbox.
enum class Mark {
    On,
    Off,
};

// The page of an edition while it is drawn. Rust `Ui<'a, 'b> { f: &mut
// Frame }`: borrows the frame for the call of the edition's page.
class Ui {
public:
    // Only the view can make one: `Frame` is private to it.
    explicit Ui(Frame& f) : f_(&f) {}

    // Where the page may draw: under the page title, above the status bar.
    gfx::Rect area() const;

    // A clickable area that sends `id`; true while the pointer is on it.
    bool hit(uint16_t id, gfx::Rect r);

    void text(std::string_view s, gfx::Rect r, gfx::Size size, gfx::Weight weight, gfx::Align align, gfx::Color c);

    void fill(gfx::Rect r, gfx::Color c);

    // 1 px outline inside `r`.
    void stroke(gfx::Rect r, gfx::Color c);

    void polyline(std::span<const std::pair<float, float>> pts, float width, gfx::Color c);

    // A panel without a header.
    void card(gfx::Rect r);

    // A panel with a header row; returns the body under the header.
    gfx::Rect panel(gfx::Rect r, std::string_view title);

    // Caption on the right of a panel's header.
    void panel_note(gfx::Rect r, std::string_view note);

    // Name and description of a setting row at `y`; returns where its
    // control goes.
    gfx::Rect row(float x, float y, float w, const Row& row, Order order);

    void segments(gfx::Rect r, std::span<const Choice> items);

    // A checkbox with its label, `CHECK_H` tall.
    void check(uint16_t id, float x, float y, float w, std::string_view label, Mark mark);

    void button(uint16_t id, gfx::Rect r, std::string_view label, Rank rank);

    // A button that cannot be pressed now.
    void dead_button(gfx::Rect r, std::string_view label);

    // A text link; returns its width.
    float link(uint16_t id, std::string_view label, float x, float y);

    // A key cap, display only; returns its width.
    float key_cap(float x, float y, std::string_view label);

    // The PRO tag; returns its width.
    float pro_tag(float x, float y);

private:
    Frame* f_;
};

} // namespace view::kit
