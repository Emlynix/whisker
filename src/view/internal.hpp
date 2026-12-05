// Private items of view.rs that its children (view/*.rs, `use super::..`)
// share, and the pub(super) drawing functions of the children. Included
// only by view.cpp and view/*.cpp.
#pragma once

#include <array>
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
#include "view/mesh.hpp"

namespace view {

inline const theme::Theme& th() {
    return theme::current();
}

// Rust `Page::title` (private to view.rs; the text mode names its pages).
i18n::T title(Page page);

// Rust `str::to_uppercase` for the scripts of our translations (page
// titles, captions); shared by the graphical and the text mode.
std::string to_upper(std::string_view s);

// Custom title bar: logo, app name, mouse name, window buttons.
inline constexpr float TITLE_H = 32.0f;
// Status bar across the bottom of the window.
inline constexpr float STATUS_H = 24.0f;
// Bottom of page content; the status bar sits below.
inline constexpr float PAGE_H = HEIGHT - STATUS_H;

inline constexpr float SIDE_W = 176.0f;
// Content padding: 18 left and right, 16 above the page title.
inline constexpr float CONTENT_PAD = 18.0f;
inline constexpr float X0 = SIDE_W + CONTENT_PAD;
inline constexpr float CW = WIDTH - SIDE_W - 2.0f * CONTENT_PAD;
// Page title: 16 below the title bar, 24 tall, then its accent rule,
// 18 above the content.
inline constexpr float TITLE_Y = TITLE_H + 16.0f;
inline constexpr float TOP = TITLE_Y + 24.0f + 18.0f;
// Spacing on a 4 px grid (8 / 12 / 16 / 24).
inline constexpr float GAP = 16.0f;
// Panels: a 36 px header row, 12 px padding, 12 px between panels.
// Height of a segmented control. Rust defines them here and `kit`
// re-exports them; the values live in view/kit.hpp (public), which
// cannot include this file.
using kit::PANEL_GAP;
using kit::PANEL_HEAD;
using kit::PANEL_PAD;
using kit::SEGMENT_H;

// Sharp and thin: no corner radius anywhere (R_INNER stays in view.cpp).
inline constexpr float R_CTRL = 0.0f;
inline constexpr float RADIUS = 0.0f;

// Underlined tab row under the title; tabbed pages start below it.
inline constexpr float TAB_H = 34.0f;
inline constexpr float BODY = TOP + TAB_H + GAP;

// Rust `env!("CARGO_PKG_VERSION")`; the build defines WHISKER_VERSION.
inline constexpr std::string_view VERSION = WHISKER_VERSION;

// One name per effect, in the order of `protocol::effect::ALL`.
inline constexpr std::array<i18n::T, protocol::effect::ALL.size()> EFFECT_NAMES = {
    i18n::T::EffOff,  i18n::T::EffStreaming, i18n::T::EffBreathing, i18n::T::EffSteady,
    i18n::T::EffNeon, i18n::T::EffSnake,     i18n::T::EffColorful,  i18n::T::EffWave,
};

// Values are set in mono; names ("Breathing") in the text face.
enum class Label {
    Value,
    Name,
};

// One cell of a segmented control.
struct Segment {
    Act act;
    std::string label;
    // Second, smaller line; empty for a one-line cell.
    std::string sub;
    bool selected;
    Label kind;

    // Rust `Segment::new`.
    static Segment new_(Act act, std::string label, bool selected);
    static Segment named(Act act, std::string label, bool selected);
};

// The main pattern of a settings page: a row with its name and a short
// description on the left and the control on the right.
//
//  | Debounce            | [4 ms][6 ms][8 ms][12 ms]…  |
//  | Filters double      |                             |
//  | clicks.             |                             |
//
// Rust `SettingRow<'a>`: the texts are borrowed.
struct SettingRow {
    std::string_view title;
    std::string_view desc;
    // Height of the control itself.
    float control_h;

    // Lines the description takes when wrapped to `width`; a little
    // generous, the width of text is an estimate.
    float lines(float width) const;

    static float control_w(float w);

    // More than two lines in the label column: it goes under the control.
    bool desc_under() const;

    float height(float w) const;

    gfx::Rect control(float x, float y, float w) const;
};

enum class RowPlace {
    First,
    Next,
};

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

    bool button(Act act, gfx::Rect r);

    void card(gfx::Rect r) const;

    // Panel: a flat fill with a 1 px hairline border, two corners cut,
    // and the accent tab on its top edge.
    void surface(gfx::Rect r, gfx::Color c) const;

    // Panel with a header row: the title on the left, a hairline under
    // it. Returns the body below the header.
    gfx::Rect panel(gfx::Rect r, std::string_view title);

    // Caption on the right of a panel header.
    void panel_note(gfx::Rect r, std::string_view note);

    // Text link on the right of a panel header.
    void panel_link(gfx::Rect r, Act act, std::string_view label);

    // Segmented control: equal cells in one frame, a hairline between
    // them. The selected one has a soft accent ground, a 1 px accent
    // outline inside and accent text. Labels are values: mono. A cell
    // may carry a second, smaller line ("500 Hz" over "2 ms").
    void segments(gfx::Rect r, std::span<const Segment> items);

    // Title and description of a setting row at `y`, with a hairline
    // above every row but the first. Returns where its control goes.
    gfx::Rect row(float x, float y, float w, const SettingRow& r, RowPlace place);

    void caption(std::string_view s, float x, float y);

    // Upper-case section caption; a long translation ends in "…" at `w`.
    void caption_in(std::string_view s, float x, float y, float w);

    // Progress bar: a flat track with the fill from the left.
    void bar(gfx::Rect r, uint8_t pct, gfx::Color c) const;

    // On/off as a 14 x 14 checkbox (the design has no switches), in the
    // 40 x 22 box rows reserve for it. `None` = cannot be changed now.
    void toggle(std::optional<Act> act, float x, float y, bool on);

    // Button: 1 px border on a transparent ground; the primary one is
    // filled with the accent. At most one primary per panel or dialog.
    void push_button(Act act, gfx::Rect r, std::string_view label, bool primary);

    // Secondary button with a glyph before or after the label, e.g. "‹ Back".
    void glyph_button(Act act, gfx::Rect r, std::string_view label, Glyph g, Place place);

    // Button that can't be pressed now, e.g. "Clear" on an empty macro.
    void dead_button(gfx::Rect r, std::string_view label);

    // Underlined text tabs, e.g. "Buttons | Macros"; a tab is a page.
    void tabs(std::span<const std::pair<Page, std::string_view>> items, Page current);

    // One option of a set: a cell of a segmented control. Selected: soft
    // accent ground, a 1 px accent outline, accent text; nothing else.
    void choice(Act act, gfx::Rect r, std::string_view title, std::string_view sub, bool selected);
};

// Rust `trait Squares for Gfx` (`g.dot(..)` is `dot(g, ..)`).
// The design has no round shapes: what used to be a disc or a ring is a
// square of the same extent (`r` = half its side).
void dot(const gfx::Gfx& g, float cx, float cy, float r, gfx::Color c);
void frame(const gfx::Gfx& g, float cx, float cy, float r, float width, gfx::Color c);

// Draws `g` centered at `cx`, `cy`.
void glyph(const gfx::Gfx& gfx, Glyph g, float cx, float cy, gfx::Color c);

// Sidebar icon of a page.
void icon(const gfx::Gfx& g, Page page, float x, float y, gfx::Color c);

// The logo: a mouse with whiskers drawn as circuit traces, on a 24 x 24
// grid scaled to `size`. Strokes in the text color, the nose in the accent.
//
//   ─╲___   ___╱─      whiskers: three per side, the outer ones bend
//   ──────■──────      nose
//   ─╱‾‾‾ ┌─┬─┐ ‾‾‾╲─
//         ├─┴─┤        body: chamfered corners, split between the buttons
//         └───┘
void logo(const gfx::Gfx& g, float x, float y, float size);

// The "PRO" tag: features of the paid version.
float pro_tag(Frame& f, float x, float y);

// The status text with the firmware version after it, when known.
std::pair<std::string, gfx::Color> status_line(const View& v);

// One cell of a stat strip: caption, big number with its unit, then a
// progress bar and a note. Rust `Stat<'a>`: label and unit are borrowed.
struct Stat {
    std::string_view label;
    // `UNKNOWN` shows a skeleton bar; empty shows the note alone.
    std::string value;
    std::string_view unit;
    std::string note;
    // Percent and color of the bar under the number.
    std::optional<std::pair<uint8_t, gfx::Color>> bar;
};

// The numbers of the Overview, for both the graphical and the text mode:
// battery, DPI, polling rate, today. A cell the mouse has nothing for is
// left out.
std::vector<Stat> overview_stats(const View& v);

// Mouse name for the sidebar in up to two lines: breaks after a space or
// "/" so "Logitech Marathon Mouse/Performance Plus M705" stays inside the
// panel; the second line is trimmed with "…" when still too long.
std::pair<std::string, std::optional<std::string>> name_lines(std::string_view name, float width, gfx::Size size);

// Rough width of a one-line text in DIPs.
float text_w(std::string_view text, gfx::Size size);

// Accent text that opens `act`, underlined on hover; returns its right edge.
float text_link(Frame& f, Act act, std::string_view label, float x, float y);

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

// Square number badge "1".."6"; accent when its button is lit.
void marker(Frame& f, float cx, float cy, size_t index, bool lit);

} // namespace art

namespace buttons {

// Buttons: one panel. On the left the mouse with its buttons numbered,
// on the right a row per button with the action it has; a click opens
// the picker.
//
//  +-----------+----------------------------------------+
//  | 3D mouse  | [1] Left button        [Left click  v] |
//  | 1 ─╱▔▔╲─ 2| [2] Right button       [Right click v] |
//  |   ╲__╱    | …                                      |
//  +-----------+----------------------------------------+
void buttons_page(Frame& f, const View& v);

// Macros: the list on the left, the selected macro on the right.
//
//  +-------------+  +-------------------------------------------+
//  | Macro 1     |  | Macro 2                [Assign to button…] |
//  |▌Macro 2     |  | [Record] [Clear]        Delay [Recorded|…] |
//  | Macro 3     |  | steps …                                    |
//  +-------------+  +-------------------------------------------+
void macros_page(Frame& f, const View& v);

// "Assign macro N to button": one row per button with what it does now.
void assign_dialog(Frame& f, const View& v);
void picker(Frame& f, const View& v, const Picker& p);

} // namespace buttons

namespace device {

void device_page(Frame& f, const View& v);
void detect_dialog(Frame& f, const Detect& d);

// New-mouse offer over the title row: mouse icon, name with its support
// badge, "Not now" and "Switch".
void banner(Frame& f, const Banner& b);

// "Whisker needs permission to access the mouse  [Copy command]" over
// the title row, in the warning colour.
void access_banner(Frame& f);

} // namespace device

namespace kit {

// Lets the attached edition draw the Overlay page; false without one.
bool page(Frame& f);

} // namespace kit

namespace pro {

// A checkbox with its label that sends `act`; not `live`, it is dimmed
// and takes no press.
void check_box(Frame& f, Act act, float x, float y, float w, std::string_view label, bool on, bool live);

// A key cap: display only.
float key_cap(Frame& f, float x, float y, std::string_view label);

// The in-game overlay.
void overlay_page(Frame& f);

// Settings › About: "Backup & sync" of the PRO version, as a mock-up.
// Returns the y under the panel.
float backup_panel(Frame& f, float y);

} // namespace pro

namespace profiles {

// The Profiles page.
void page(Frame& f, const View& v);

// "App for profile FPS": the programs seen in focus lately, one row each.
void app_dialog(Frame& f, const View& v);

// Height of the Overview panel for `count` profiles.
float switch_h(size_t count);

// Overview: one segment per profile, four to a row, with "Manage".
// Rust `switch`.
void switch_(Frame& f, const View& v, gfx::Rect r);

} // namespace profiles

namespace report {

void report_dialog(Frame& f, const ReportView& r);

} // namespace report

namespace tui {

// Draws the text mode under the title bar and registers what can be
// pressed.
void draw(Frame& f, const View& v);

} // namespace tui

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
