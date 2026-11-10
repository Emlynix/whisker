// Private items of view.rs that its children (view/*.rs, `use super::..`)
// share, and the pub(super) drawing functions of the children. Included
// only by view.cpp and view/*.cpp.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "gfx.hpp"
#include "i18n.hpp"
#include "theme.hpp"
#include "view.hpp"

namespace view {

inline const theme::Theme& th() {
    return theme::current();
}

// Status row in the bottom margin of the page area, under the cards.
inline constexpr float STATUS_H = 26.0f;
// Bottom of page content; the status row sits below.
inline constexpr float PAGE_H = HEIGHT - STATUS_H;

inline constexpr float X0 = 234.0f;
inline constexpr float CW = 562.0f;
inline constexpr float TOP = 70.0f;
// Spacing on a 4 px grid (8 / 12 / 16 / 24).
inline constexpr float GAP = 16.0f;
// Corner radii: controls and tiles, cards and dialogs (R_INNER stays in
// view.cpp); toggles and chips are pills (half their height).
inline constexpr float R_CTRL = 8.0f;
inline constexpr float RADIUS = 12.0f;

// Underlined tab row under the title; tabbed pages start below it.
inline constexpr float TAB_H = 30.0f;
inline constexpr float BODY = TOP + TAB_H + GAP;

// Rust `env!("CARGO_PKG_VERSION")`; the build defines WHISKER_VERSION.
inline constexpr std::string_view VERSION = WHISKER_VERSION;

// Whether a list entry is the current one (sidebar, picker categories).
enum class Mark {
    Current,
    Other,
};

// Rust `Mark::of`.
inline Mark mark_of(bool current) {
    return current ? Mark::Current : Mark::Other;
}

// Where a glyph sits next to a label.
enum class Place {
    Lead,
    Trail,
};

// Line glyphs on a 16 px box, 1.5 px stroke.
enum class Glyph {
    Check,
    ChevronRight,
    ChevronLeft,
    ChevronDown,
    ArrowRight,
    ArrowLeft,
};

// One frame being drawn: the surface, the hovered act and the hits so far.
struct Frame {
    gfx::Gfx& g;
    std::optional<Act> hot;
    std::vector<Hit> hits;

    // Adds a button hit; true when it is hovered.
    bool button(Act act, gfx::Rect r);

    void card(gfx::Rect r) const;

    // Card-like area: a 1 px border in dark themes; in light ones a cheap
    // shadow, since a border there is barely visible (1.3:1).
    void surface(gfx::Rect r, gfx::Color c) const;

    void caption(std::string_view s, float x, float y);

    // Upper-case section caption; a long translation ends in "…" at `w`.
    void caption_in(std::string_view s, float x, float y, float w);

    void bar(gfx::Rect r, uint8_t pct, gfx::Color c) const;

    // Pill switch, 40 x 22.
    void toggle(std::optional<Act> act, float x, float y, bool on);

    void push_button(Act act, gfx::Rect r, std::string_view label, bool primary);

    // Secondary button with a glyph before or after the label, e.g. "‹ Back".
    void glyph_button(Act act, gfx::Rect r, std::string_view label, Glyph g, Place place);

    // Button that can't be pressed now, e.g. "Clear" on an empty macro.
    void dead_button(gfx::Rect r, std::string_view label);

    // Underlined text tabs, e.g. "Buttons | Macros"; a tab is a page.
    void tabs(std::span<const std::pair<Page, i18n::T>> items, Page current);

    // Selectable chip or tile with a title and optional subtitle. Selected:
    // 2 px accent border, soft fill, and a check badge on tiles.
    void choice(Act act, gfx::Rect r, std::string_view title, std::string_view sub, bool selected);
};

// Draws `g` centered at `cx`, `cy`.
void glyph(const gfx::Gfx& gfx, Glyph g, float cx, float cy, gfx::Color c);

// Sidebar icon of a page.
void icon(const gfx::Gfx& g, Page page, float x, float y, gfx::Color c);

void mouse_logo(const gfx::Gfx& g, float x, float y);

// Mouse name for the sidebar in up to two lines: breaks after a space or
// "/" so "Logitech Marathon Mouse/Performance Plus M705" stays inside the
// panel; the second line is trimmed with "…" when still too long.
std::pair<std::string, std::optional<std::string>> name_lines(std::string_view name, float width, gfx::Size size);

// Rough width of a one-line text in DIPs.
float text_w(std::string_view text, gfx::Size size);

namespace art {

// Button markers on the drawing.
namespace marks {

struct None {
    bool operator==(const None&) const = default;
};

// Clickable markers ①–⑥; `lit` is the hovered or focused button.
struct Buttons {
    std::optional<size_t> lit;
    bool operator==(const Buttons&) const = default;
};

} // namespace marks

using Marks = std::variant<marks::None, marks::Buttons>;

// Draws the mouse into `r` (aspect 2:3); markers add hits `EditButton(i)`.
void mouse(Frame& f, gfx::Rect r, Marks marks);

// Round number badge "1".."6"; accent when its button is lit.
void marker(Frame& f, float cx, float cy, size_t index, bool lit);

} // namespace art

namespace buttons {

void buttons_page(Frame& f, const View& v);
void macros_page(Frame& f, const View& v);
void assign_dialog(Frame& f, const View& v);
void picker(Frame& f, const View& v, const Picker& p);

} // namespace buttons

namespace device {

void device_page(Frame& f, const View& v);
void detect_dialog(Frame& f, const Detect& d);
void banner(Frame& f, const Banner& b);
void access_banner(Frame& f);

} // namespace device

namespace report {

void report_dialog(Frame& f, const ReportView& r);

} // namespace report

namespace update {

// Left side of the status bar: "● Version 0.9.1 is available", opens the dialog.
void status_notice(Frame& f, const UpdateView& u);

// About: "Check for updates" and, on its own line below, what the last
// check found (long translations need the full width).
void about_row(Frame& f, const UpdateView& u, float x, float y, float w);

// Settings › General card: the daily check switch.
void settings_card(Frame& f, const UpdateView& u, gfx::Rect card);

void update_dialog(Frame& f, const UpdateView& u);

} // namespace update

} // namespace view
