// Screens. `draw` paints the whole UI from a `View` snapshot and returns
// the clickable areas (`Hit`) of that frame; the window layer turns mouse
// input on them into `Act`s for the controller. Immediate mode: no widget
// objects, a frame is just a function of state.
//
//  +--------------------------------------------------------+
//  | [logo] WHISKER [mouse name]                    [–] [×] |  title bar 32, drags the window
//  +-----------+--------------------------------------------+
//  | nav x6    |  PAGE TITLE               [status chip]    |
//  | ///////// |  Tab | Tab   (Buttons, Settings only)      |
//  | [PRO]     |  page content (panels)                     |
//  | Profiles  |                                            |
//  | Overlay … |              [toast · Undo]                |
//  | Settings  |                                            |
//  +-----------+--------------------------------------------+
//  | ■ Connected · 78 %                    Update available |  status bar 24
//  +--------------------------------------------------------+
//    176 px          content x = 194 .. 782
#include "view.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <numbers>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "devices.hpp"
#include "edition.hpp"
#include "i18n.hpp"
#include "protocol.hpp"
#include "store.hpp"
#include "theme.hpp"
#include "util.hpp"
#include "view/internal.hpp"
#include "whisker.hpp"

namespace view {

using gfx::Align;
using gfx::Color;
using gfx::Face;
using gfx::Rect;
using gfx::Seg;
using gfx::Size;
using gfx::Weight;
using i18n::fill;
using i18n::T;
using i18n::tr;

namespace {

// Setting rows: a 170 px label column, 16 px to the control column, 12 px
// padding all around.
constexpr float LABEL_W = 170.0f;
constexpr float ROW_PAD = 12.0f;
constexpr float ROW_GAP = 16.0f;
// Line height of a wrapped caption.
constexpr float CAPTION_LINE = 16.0f;

// The "mecha" look: flat cuts and short accent bars on top of the sharp
// base. These are all of them; nothing else is decorated.
//
//   ▔▔                    ╲     panel: accent tab on the top edge, the
//  ┌────────────────────────╲   top-right and bottom-left corners cut
//  │                        │
//  ╲                        │   selected segment: top-right corner cut
//   ╲───────────────────────┘   primary button: bottom-right corner cut
constexpr float PANEL_CUT = 10.0f;
constexpr Rect ACCENT_TAB = Rect::new_(14.0f, 0.0f, 28.0f, 2.0f);
constexpr float SEGMENT_CUT = 7.0f;
constexpr float BUTTON_CUT = 7.0f;
// Selected nav item: its right edge leans in by this much at the bottom.
constexpr float NAV_SLANT = 12.0f;
// Accent bar under the page title.
constexpr Rect TITLE_RULE = Rect::new_(0.0f, 4.0f, 24.0f, 2.0f);
// Battery meter: blocks of 6 px with 2 px between them.
constexpr float METER_H = 6.0f;
constexpr float METER_BLOCK = 6.0f;
constexpr float METER_GAP = 2.0f;

// Which corners of a box are cut off.
enum class Cut {
    // Top-right and bottom-left: panels.
    Panel,
    TopRight,
    BottomRight,
};

using Points = std::vector<std::pair<float, float>>;

// Outline of `r` with corners cut by `size`, clockwise from the top-left.
Points cut_box(Rect r, Cut cut, float size) {
    const float x0 = r.x;
    const float y0 = r.y;
    const float x1 = r.x + r.w;
    const float y1 = r.y + r.h;
    Points pts = {{x0, y0}};
    if (cut == Cut::Panel || cut == Cut::TopRight) {
        pts.insert(pts.end(), {{x1 - size, y0}, {x1, y0 + size}});
    } else {
        pts.push_back({x1, y0});
    }
    if (cut == Cut::BottomRight) {
        pts.insert(pts.end(), {{x1, y1 - size}, {x1 - size, y1}});
    } else {
        pts.push_back({x1, y1});
    }
    if (cut == Cut::Panel) {
        pts.insert(pts.end(), {{x0 + size, y1}, {x0, y1 - size}});
    } else {
        pts.push_back({x0, y1});
    }
    return pts;
}

// Closed path through `pts`.
std::vector<Seg> polygon(std::span<const std::pair<float, float>> pts) {
    std::vector<Seg> segs;
    for (size_t k = 0; k < pts.size(); k++) {
        const auto [x, y] = pts[k];
        if (k == 0) {
            segs.push_back(gfx::seg::Move{x, y});
        } else {
            segs.push_back(gfx::seg::Line{x, y});
        }
    }
    segs.push_back(gfx::seg::Close{});
    return segs;
}

// Fills a cut box.
void fill_cut(const gfx::Gfx& g, Rect r, Cut cut, float size, Color c) {
    g.fill_path(polygon(cut_box(r, cut, size)), c);
}

// 1 px outline of a cut box, inside `r`.
void stroke_cut(const gfx::Gfx& g, Rect r, Cut cut, float size, Color c) {
    // Half a pixel in: a 1 px line centred on the path lands on whole pixels.
    g.stroke_path(polygon(cut_box(r.inset(0.5f), cut, size)), 1.0f, c);
}

// Segmented battery meter: filled blocks in `c`, the rest in the track color.
void meter(const gfx::Gfx& g, Rect r, uint8_t pct, Color c) {
    const size_t blocks = util::to_int<size_t>(std::max(std::floor((r.w + METER_GAP) / (METER_BLOCK + METER_GAP)), 1.0f));
    const size_t filled = util::to_int<size_t>(
        std::round(static_cast<float>(blocks) * static_cast<float>(std::min<uint8_t>(pct, 100)) / 100.0f));
    for (size_t k = 0; k < blocks; k++) {
        const float x = r.x + static_cast<float>(k) * (METER_BLOCK + METER_GAP);
        g.fill(Rect::new_(x, r.y, METER_BLOCK, METER_H), 0.0f, k < filled ? c : th().track);
    }
}

// Sharp and thin: no corner radius anywhere.
[[maybe_unused]] constexpr float R_INNER = 0.0f;

constexpr uint8_t LOW = 20;
constexpr uint8_t MID = 50;

// Sidebar order; Settings (`General`) is pinned at the bottom.
constexpr std::array<Page, 7> NAV = {Page::Overview, Page::Dpi,      Page::Polling, Page::Lighting,
                                     Page::Buttons,  Page::Profiles, Page::Stats};
constexpr std::array<std::pair<Page, T>, 2> BUTTON_TABS = {{{Page::Buttons, T::PageButtons}, {Page::Macros, T::PageMacros}}};
constexpr std::array<std::pair<Page, T>, 4> SETTING_TABS = {
    {{Page::General, T::TabGeneral}, {Page::Appearance, T::PageAppearance}, {Page::Mouse, T::TabMouse}, {Page::About, T::About}}};

// The page sends settings to the mouse (offline banner, sync chip).
bool configures(Page self) {
    return self == Page::Dpi || self == Page::Polling || self == Page::Lighting || self == Page::Buttons ||
           self == Page::Macros || self == Page::Profiles;
}

// First nav item 8 below the title bar; items 32 tall, no gaps.
constexpr float NAV_TOP = TITLE_H + 8.0f;
constexpr float NAV_STEP = 32.0f;

constexpr std::string_view COPYRIGHT = "© 2026 Emlynix s.r.o.";
constexpr std::string_view LICENSE = "GPL-3.0-or-later";

constexpr std::array<T, 3> PERIODS = {T::PeriodToday, T::PeriodWeek, T::PeriodAll};

// Rust indexing `a[i]`: out of range is a panic, here an abort.
template <class C>
const auto& at(const C& c, size_t i) {
    if (i >= c.size()) {
        util::unreachable();
    }
    return c[i];
}

// Rust `str::replace`.
std::string replace(std::string_view s, std::string_view from, std::string_view to) {
    std::string out;
    size_t i = 0;
    while (true) {
        const size_t found = s.find(from, i);
        if (found == std::string_view::npos) {
            out.append(s.substr(i));
            return out;
        }
        out.append(s.substr(i, found - i));
        out.append(to);
        i = found + from.size();
    }
}

// Rust `char::is_whitespace`.
bool is_whitespace(char32_t c) {
    return (c >= 0x09 && c <= 0x0D) || c == 0x20 || c == 0x85 || c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) ||
           c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000;
}

// Rust `str::trim_end` / `trim_start` (Unicode whitespace).
std::string_view trim_end(std::string_view s) {
    size_t end = 0;
    for (size_t i = 0; i < s.size();) {
        if (!is_whitespace(utf8::next(s, i))) {
            end = i;
        }
    }
    return s.substr(0, end);
}

std::string_view trim_start(std::string_view s) {
    for (size_t i = 0; i < s.size();) {
        const size_t at_ = i;
        if (!is_whitespace(utf8::next(s, i))) {
            return s.substr(at_);
        }
    }
    return {};
}

// Rust `str::split_whitespace`.
std::vector<std::string_view> split_whitespace(std::string_view s) {
    std::vector<std::string_view> words;
    size_t start = 0;
    bool in_word = false;
    for (size_t i = 0; i < s.size();) {
        const size_t at_ = i;
        const bool space = is_whitespace(utf8::next(s, i));
        if (space && in_word) {
            words.push_back(s.substr(start, at_ - start));
        }
        if (!space && !in_word) {
            start = at_;
        }
        in_word = !space;
    }
    if (in_word) {
        words.push_back(s.substr(start));
    }
    return words;
}

// Rust `str::trim_end_matches` with a string pattern.
std::string_view trim_end_matches(std::string_view s, std::string_view pat) {
    while (!pat.empty() && s.ends_with(pat)) {
        s.remove_suffix(pat.size());
    }
    return s;
}

// Rust `usize::div_ceil`.
constexpr size_t div_ceil(size_t a, size_t b) {
    return (a + b - 1) / b;
}

// Rust `BUTTON_TABS.map(|(p, t)| (p, tr(t)))`.
template <size_t N>
std::array<std::pair<Page, std::string_view>, N> tab_labels(const std::array<std::pair<Page, T>, N>& tabs) {
    std::array<std::pair<Page, std::string_view>, N> out{};
    for (size_t k = 0; k < N; k++) {
        out[k] = {tabs[k].first, tr(tabs[k].second)};
    }
    return out;
}

// Slider: a 2 px track, filled from the left up to the thumb, a 10 x 14
// thumb outlined in the fill's color.
void slider_mark(const gfx::Gfx& g, float x0, float x1, float kx, float cy, Color fill_c) {
    constexpr float TRACK = 2.0f;
    constexpr float THUMB_W = 10.0f;
    constexpr float THUMB_H = 14.0f;
    g.fill(Rect::new_(x0, cy - TRACK / 2.0f, x1 - x0, TRACK), 0.0f, th().track);
    g.fill(Rect::new_(x0, cy - TRACK / 2.0f, kx - x0, TRACK), 0.0f, fill_c);
    const Rect thumb = Rect::new_(kx - THUMB_W / 2.0f, cy - THUMB_H / 2.0f, THUMB_W, THUMB_H);
    g.fill(thumb, 0.0f, th().panel);
    g.stroke(thumb, 0.0f, 1.0f, fill_c);
}

// Placeholder bar while a value from the mouse is still on its way.
void skeleton(const gfx::Gfx& g, Rect r) {
    g.fill(r, 0.0f, th().track);
}

// Rough text width in em: an Inter glyph is ~0.56 em on average, a
// JetBrains Mono one exactly 0.6 em, CJK ~1 em in either.
float ems(std::string_view text, Face face) {
    constexpr float UI_EM = 0.56f;
    constexpr float MONO_EM = 0.6f;
    const float latin = face == Face::Mono ? MONO_EM : UI_EM;
    float sum = 0.0f;
    for (size_t i = 0; i < text.size();) {
        const char32_t c = utf8::next(text, i);
        sum += static_cast<uint32_t>(c) < 0x2E80 ? latin : 1.0f;
    }
    return sum;
}

} // namespace

// Rust `str::to_uppercase` for the scripts of our translations: ASCII,
// Latin-1 and Latin Extended-A; the others (CJK, Hangul) have no case.
std::string to_upper(std::string_view s) {
    std::string out;
    for (size_t i = 0; i < s.size();) {
        char32_t c = utf8::next(s, i);
        if (c == 0xDF) {
            // ß
            out.append("SS");
            continue;
        }
        if ((c >= U'a' && c <= U'z') || (c >= 0xE0 && c <= 0xFE && c != 0xF7)) {
            c -= 0x20;
        } else if (c == 0xFF) {
            c = 0x178;
        } else if (c == 0x17F) {
            c = U'S';
        } else if (c >= 0x100 && c <= 0x17E && c != 0x130 && c != 0x131 && c != 0x138 && c != 0x149) {
            // Pairs: upper even, lower odd; 0x139..0x148 and 0x179..0x17E the other way round.
            const bool odd_upper = (c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E);
            const bool lower = odd_upper ? (c % 2 == 0) : (c % 2 == 1);
            if (lower) {
                c -= 1;
            }
        }
        utf8::push(out, c);
    }
    return out;
}

// ---- Segment, SettingRow ---------------------------------------------------

Segment Segment::new_(Act act, std::string label, bool selected) {
    return Segment{act, std::move(label), {}, selected, Label::Value};
}

Segment Segment::named(Act act, std::string label, bool selected) {
    Segment s = Segment::new_(act, std::move(label), selected);
    s.kind = Label::Name;
    return s;
}

float SettingRow::lines(float width) const {
    constexpr float SAFETY = 1.15f;
    return std::max(std::ceil(text_w(desc, Size::Caption) * SAFETY / width), 1.0f);
}

float SettingRow::control_w(float w) {
    return w - 2.0f * ROW_PAD - LABEL_W - ROW_GAP;
}

bool SettingRow::desc_under() const {
    constexpr float LABEL_LINES_MAX = 2.0f;
    return !desc.empty() && lines(LABEL_W) > LABEL_LINES_MAX;
}

float SettingRow::height(float w) const {
    float label = 18.0f;
    float control = control_h;
    if (desc_under()) {
        control += 6.0f + lines(control_w(w)) * CAPTION_LINE;
    } else if (!desc.empty()) {
        label += 3.0f + lines(LABEL_W) * CAPTION_LINE;
    }
    return 2.0f * ROW_PAD + std::max(label, control);
}

Rect SettingRow::control(float x, float y, float w) const {
    return Rect::new_(x + ROW_PAD + LABEL_W + ROW_GAP, y + ROW_PAD, control_w(w), control_h);
}

// ---- Page ------------------------------------------------------------------

Page nav(Page page) {
    switch (page) {
    case Page::Macros:
        return Page::Buttons;
    case Page::Appearance:
    case Page::Mouse:
    case Page::About:
        return Page::General;
    default:
        return page;
    }
}

T title(Page page) {
    switch (nav(page)) {
    case Page::Overview:
        return T::PageOverview;
    case Page::Dpi:
        return T::PageDpi;
    case Page::Polling:
        return T::PagePolling;
    case Page::Lighting:
        return T::PageLighting;
    case Page::Buttons:
        return T::PageButtons;
    case Page::Stats:
        return T::PageStats;
    case Page::Profiles:
        return T::PageProfiles;
    case Page::Overlay:
        return T::PageOverlay;
    default:
        return T::PageSettings;
    }
}

bool page_visible(Page page, const devices::Caps& caps) {
    switch (nav(page)) {
    case Page::Dpi:
        return caps.dpi != devices::DpiUi::None;
    case Page::Polling:
        return caps.polling;
    case Page::Lighting:
        return caps.lighting;
    // Profiles hold button layouts.
    case Page::Buttons:
    case Page::Profiles:
        return caps.buttons;
    default:
        return true;
    }
}

std::vector<Page> nav_pages(const devices::Caps& caps) {
    std::vector<Page> out;
    for (Page p : NAV) {
        if (page_visible(p, caps)) {
            out.push_back(p);
        }
    }
    return out;
}

std::optional<size_t> Focus::locate(std::span<const Act> acts) const {
    if (index < acts.size() && acts[index] == act) {
        return index;
    }
    const auto it = std::find(acts.begin(), acts.end(), act);
    if (it == acts.end()) {
        return std::nullopt;
    }
    return static_cast<size_t>(it - acts.begin());
}

// ---- Frame -----------------------------------------------------------------

bool Frame::button(Act act, Rect r) {
    hits.push_back(Hit{act, r, kind::Button{}});
    return hot == act;
}

void Frame::card(Rect r) const {
    surface(r, th().panel);
}

void Frame::surface(Rect r, Color c) const {
    fill_cut(g, r, Cut::Panel, PANEL_CUT, c);
    stroke_cut(g, r, Cut::Panel, PANEL_CUT, th().line);
    g.fill(Rect::new_(r.x + ACCENT_TAB.x, r.y, ACCENT_TAB.w, ACCENT_TAB.h), 0.0f, th().acc_fill);
}

Rect Frame::panel(Rect r, std::string_view title_) {
    card(r);
    g.fill(Rect::new_(r.x, r.y + PANEL_HEAD - 1.0f, r.w, 1.0f), 0.0f, th().line);
    const Rect label = Rect::new_(r.x + PANEL_PAD, r.y, r.w - 2.0f * PANEL_PAD, PANEL_HEAD - 1.0f);
    g.text(title_, label, Size::Body, Weight::Semibold, Align::Left, th().text);
    return Rect::new_(r.x, r.y + PANEL_HEAD, r.w, r.h - PANEL_HEAD);
}

void Frame::panel_note(Rect r, std::string_view note) {
    const Rect label = Rect::new_(r.x + r.w / 3.0f, r.y, r.w * 2.0f / 3.0f - PANEL_PAD, PANEL_HEAD - 1.0f);
    g.text(note, label, Size::Caption, Weight::Normal, Align::Right, th().muted);
}

void Frame::panel_link(Rect r, Act act, std::string_view label) {
    // Semibold runs wider than the estimate for regular text.
    constexpr float LINK_ROOM = 1.12f;
    const float w = text_w(label, Size::Caption) * LINK_ROOM;
    text_link(*this, act, label, r.x + r.w - PANEL_PAD - w, r.y + (PANEL_HEAD - 18.0f) / 2.0f);
}

void Frame::segments(Rect r, std::span<const Segment> items) {
    if (items.empty()) {
        return;
    }
    g.fill(r, 0.0f, th().input);
    const float w = r.w / static_cast<float>(items.size());
    for (size_t k = 0; k < items.size(); k++) {
        const Segment& item = items[k];
        const Rect cell = Rect::new_(r.x + static_cast<float>(k) * w, r.y, w, r.h);
        const bool is_hot = button(item.act, cell);
        if (item.selected) {
            fill_cut(g, cell, Cut::TopRight, SEGMENT_CUT, th().acc_soft);
        } else if (is_hot) {
            g.fill(cell, 0.0f, th().sel);
        }
        if (k > 0) {
            g.fill(Rect::new_(cell.x, r.y, 1.0f, r.h), 0.0f, th().line2);
        }
        const Color color = item.selected ? th().acc : th().text;
        const Weight weight = item.selected ? Weight::Semibold : Weight::Medium;
        if (item.sub.empty()) {
            const Size size = item.kind == Label::Name ? Size::Body : Size::Value;
            g.text(item.label, Rect::new_(cell.x + 4.0f, cell.y, cell.w - 8.0f, cell.h), size, weight, Align::Center, color);
            continue;
        }
        const float half = cell.h / 2.0f;
        g.text(item.label, Rect::new_(cell.x, cell.y + 3.0f, cell.w, half), Size::Value, weight, Align::Center, color);
        const Color sub_c = item.selected ? th().acc : th().muted;
        g.text(item.sub, Rect::new_(cell.x, cell.y + half - 2.0f, cell.w, half), Size::Fine, Weight::Medium, Align::Center, sub_c);
    }
    g.stroke(r, 0.0f, 1.0f, th().line2);
    // Drawn last, over the dividers and the frame.
    for (size_t k = 0; k < items.size(); k++) {
        if (items[k].selected) {
            stroke_cut(g, Rect::new_(r.x + static_cast<float>(k) * w, r.y, w + 1.0f, r.h), Cut::TopRight, SEGMENT_CUT, th().acc);
        }
    }
}

Rect Frame::row(float x, float y, float w, const SettingRow& r, RowPlace place) {
    if (place == RowPlace::Next) {
        g.fill(Rect::new_(x + 1.0f, y, w - 2.0f, 1.0f), 0.0f, th().line);
    }
    const float label_x = x + ROW_PAD;
    g.text(r.title, Rect::new_(label_x, y + ROW_PAD, LABEL_W, 18.0f), Size::Body, Weight::Semibold, Align::Left, th().text);
    const Rect control = r.control(x, y, w);
    if (r.desc.empty()) {
        return control;
    }
    // A short description sits under the title; a long one under the
    // control, where the lines are longer.
    const Rect desc = r.desc_under() ? Rect::new_(control.x, control.y + r.control_h + 6.0f, control.w, r.height(w))
                                     : Rect::new_(label_x, y + ROW_PAD + 21.0f, LABEL_W, r.height(w));
    g.text(r.desc, desc, Size::Caption, Weight::Normal, Align::Wrap, th().muted);
    return control;
}

void Frame::caption(std::string_view s, float x, float y) {
    caption_in(s, x, y, 300.0f);
}

void Frame::caption_in(std::string_view s, float x, float y, float w) {
    g.text(s, Rect::new_(x, y, w, 16.0f), Size::Label, Weight::Semibold, Align::Left, th().muted);
}

void Frame::bar(Rect r, uint8_t pct, Color c) const {
    g.fill(r, 0.0f, th().track);
    const float w = r.w * static_cast<float>(std::min<uint8_t>(pct, 100)) / 100.0f;
    if (w > 0.0f) {
        g.fill(Rect::new_(r.x, r.y, w, r.h), 0.0f, c);
    }
}

void Frame::toggle(std::optional<Act> act, float x, float y, bool on) {
    constexpr float BOX = 14.0f;
    constexpr uint8_t DIMMED = 0x73;
    const Rect area = Rect::new_(x, y, 40.0f, 22.0f);
    const bool is_hot = act.has_value() && button(*act, area);
    const uint8_t alpha = act.has_value() ? 0xff : DIMMED;
    const Rect b = Rect::new_(x, y + (area.h - BOX) / 2.0f, BOX, BOX);

    if (on) {
        g.fill(b, 0.0f, Color{th().acc_fill._0, alpha});
        glyph(g, Glyph::Check, b.x + BOX / 2.0f, b.y + BOX / 2.0f, Color{th().acc_on._0, alpha});
        return;
    }
    g.fill(b, 0.0f, Color{th().input._0, alpha});
    const Color edge = is_hot ? th().acc : th().line2;
    g.stroke(b, 0.0f, 1.0f, Color{edge._0, alpha});
}

void Frame::push_button(Act act, Rect r, std::string_view label, bool primary) {
    const bool is_hot = button(act, r);
    const Rect label_r = Rect::new_(r.x + 8.0f, r.y, r.w - 16.0f, r.h);
    if (primary) {
        fill_cut(g, r, Cut::BottomRight, BUTTON_CUT, th().acc_fill);
        if (is_hot) {
            stroke_cut(g, r, Cut::BottomRight, BUTTON_CUT, th().text);
        }
        g.text(label, label_r, Size::Body, Weight::Semibold, Align::Center, th().acc_on);
        return;
    }
    if (is_hot) {
        g.fill(r, 0.0f, th().sel);
    }
    g.stroke(r, 0.0f, 1.0f, th().line2);
    g.text(label, label_r, Size::Body, Weight::Semibold, Align::Center, th().text);
}

void Frame::glyph_button(Act act, Rect r, std::string_view label, Glyph gl, Place place) {
    constexpr float GLYPH_W = 16.0f;
    const bool is_hot = button(act, r);
    if (is_hot) {
        g.fill(r, 0.0f, th().sel);
    }
    g.stroke(r, 0.0f, 1.0f, th().line2);

    // Label and glyph centered as one group.
    const float label_w = std::min(text_w(label, Size::Body), r.w - GLYPH_W - 24.0f);
    const float x = r.x + (r.w - label_w - GLYPH_W - 4.0f) / 2.0f;
    const float gx = place == Place::Lead ? x + GLYPH_W / 2.0f : x + label_w + 4.0f + GLYPH_W / 2.0f;
    const float lx = place == Place::Lead ? x + GLYPH_W + 4.0f : x;
    glyph(g, gl, gx, r.y + r.h / 2.0f, th().text);
    const Rect label_r = Rect::new_(lx, r.y, label_w + 8.0f, r.h);
    g.text(label, label_r, Size::Body, Weight::Semibold, Align::Left, th().text);
}

void Frame::dead_button(Rect r, std::string_view label) {
    g.stroke(r, 0.0f, 1.0f, th().line);
    g.text(label, Rect::new_(r.x + 8.0f, r.y, r.w - 16.0f, r.h), Size::Body, Weight::Semibold, Align::Center, th().line2);
}

void Frame::tabs(std::span<const std::pair<Page, std::string_view>> items, Page current) {
    constexpr float GAP = 20.0f;
    const float y = TOP;
    g.fill(Rect::new_(X0, y + TAB_H - 1.0f, CW, 1.0f), 0.0f, th().line);

    float x = X0;
    for (const auto& [page, label] : items) {
        const Rect r = Rect::new_(x, y, text_w(label, Size::Body) + 8.0f, TAB_H);
        const bool is_hot = button(act::Nav{page}, r);
        const bool sel = page == current;
        const Color color = sel || is_hot ? th().text : th().muted;
        const Weight weight = sel ? Weight::Semibold : Weight::Normal;
        g.text(label, Rect::new_(r.x, r.y, r.w + 20.0f, r.h - 2.0f), Size::Body, weight, Align::Left, color);
        if (sel) {
            g.fill(Rect::new_(r.x, r.y + r.h - 2.0f, r.w - 4.0f, 2.0f), 0.0f, th().acc_fill);
        }
        x += r.w + GAP - 4.0f;
    }
}

void Frame::choice(Act act, Rect r, std::string_view title_, std::string_view sub, bool selected) {
    const bool is_hot = button(act, r);
    if (selected) {
        g.fill(r, 0.0f, th().input);
        fill_cut(g, r, Cut::TopRight, SEGMENT_CUT, th().acc_soft);
        stroke_cut(g, r, Cut::TopRight, SEGMENT_CUT, th().acc);
    } else {
        g.fill(r, 0.0f, is_hot ? th().sel : th().input);
        g.stroke(r, 0.0f, 1.0f, th().line2);
    }

    const Color color = selected ? th().acc : th().text;
    const Weight weight = selected ? Weight::Semibold : Weight::Medium;
    const float x = r.x + 6.0f;
    const float w = r.w - 12.0f;
    if (sub.empty()) {
        g.text(title_, Rect::new_(x, r.y, w, r.h), Size::Body, weight, Align::Center, color);
        return;
    }
    const Rect top = Rect::new_(x, r.y + 3.0f, w, r.h / 2.0f - 1.0f);
    const Rect bottom = Rect::new_(x, r.y + r.h / 2.0f + 1.0f, w, r.h / 2.0f - 4.0f);
    g.text(title_, top, Size::Body, weight, Align::Center, color);
    g.text(sub, bottom, Size::Caption, Weight::Normal, Align::Center, selected ? th().acc : th().muted);
}

// ---- Squares, glyphs, text -------------------------------------------------

void dot(const gfx::Gfx& g, float cx, float cy, float r, Color c) {
    g.fill(Rect::new_(cx - r, cy - r, 2.0f * r, 2.0f * r), 0.0f, c);
}

void frame(const gfx::Gfx& g, float cx, float cy, float r, float width, Color c) {
    g.stroke(Rect::new_(cx - r, cy - r, 2.0f * r, 2.0f * r), 0.0f, width, c);
}

void glyph(const gfx::Gfx& gfx, Glyph g, float cx, float cy, Color c) {
    constexpr float W = 1.5f;
    // The left arrow is the right one mirrored.
    const float mirror = g == Glyph::ArrowLeft ? -1.0f : 1.0f;
    std::array<std::pair<float, float>, 3> pts{};
    switch (g) {
    case Glyph::Check:
        pts = {{{-3.5f, 0.0f}, {-1.0f, 2.5f}, {3.5f, -2.5f}}};
        break;
    case Glyph::ChevronRight:
        pts = {{{-2.0f, -4.5f}, {2.5f, 0.0f}, {-2.0f, 4.5f}}};
        break;
    case Glyph::ChevronLeft:
        pts = {{{2.0f, -4.5f}, {-2.5f, 0.0f}, {2.0f, 4.5f}}};
        break;
    case Glyph::ChevronDown:
        pts = {{{-4.5f, -2.0f}, {0.0f, 2.5f}, {4.5f, -2.0f}}};
        break;
    case Glyph::ArrowRight:
    case Glyph::ArrowLeft:
        // Shaft here, the head below.
        gfx.line(cx - 6.0f, cy, cx + 6.0f, cy, W, c);
        pts = {{{2.0f, -4.0f}, {6.0f, 0.0f}, {2.0f, 4.0f}}};
        break;
    }
    for (auto& [x, y] : pts) {
        x = cx + x * mirror;
        y = cy + y;
    }
    gfx.polyline(pts, W, c);
}

std::pair<std::string, std::optional<std::string>> name_lines(std::string_view name, float width, Size size) {
    if (text_w(name, size) <= width) {
        return {std::string(name), std::nullopt};
    }

    // Last break (after a space or "/") whose first line still fits.
    std::vector<size_t> breaks;
    for (size_t i = 0; i < name.size();) {
        const char32_t c = utf8::next(name, i);
        if (c == U' ' || c == U'/') {
            breaks.push_back(i);
        }
    }
    for (auto it = breaks.rbegin(); it != breaks.rend(); ++it) {
        const std::string_view head = trim_end(name.substr(0, *it));
        if (text_w(head, size) > width) {
            continue;
        }
        return {std::string(head), std::string(trim_start(name.substr(*it)))};
    }
    return {std::string(name), std::nullopt};
}

float text_w(std::string_view text, Size size) {
    return ems(text, gfx::size::face(size)) * gfx::size::px(size) +
           static_cast<float>(utf8::count(text)) * gfx::size::tracking(size);
}

std::string_view battery_hint(const View& v) {
    if (v.charge == Charge::Charging) {
        return tr(T::Charging);
    }
    if (v.charge == Charge::Full) {
        return tr(T::FullyCharged);
    }
    if (v.battery_approx) {
        return "";
    }
    return v.battery_note;
}

std::string battery_text(const View& v) {
    const std::string_view approx = v.battery_approx ? "≈ " : "";
    return std::string(approx) + std::to_string(v.battery) + " %";
}

Color battery_color(const View& v) {
    if (v.charge == Charge::Charging) {
        return th().accent;
    }
    const uint8_t b = v.battery;
    if (b <= LOW) {
        return th().bad;
    }
    if (b <= MID && !v.battery_approx) {
        return th().warn;
    }
    return th().good;
}

namespace {

// Keyboard focus: a ring around the focused hit of this frame.
void focus_ring(const Frame& f, std::optional<Focus> focus) {
    std::vector<Act> acts;
    for (const Hit& h : f.hits) {
        acts.push_back(h.act);
    }
    if (!focus) {
        return;
    }
    const std::optional<size_t> i = focus->locate(acts);
    if (!i) {
        return;
    }
    const Hit h = f.hits[*i];
    // 2 px accent ring, 2 px away from the element (outside a selected
    // tile's own accent border).
    constexpr float OFFSET = 2.0f;
    constexpr float WIDTH = 2.0f;
    const float d = OFFSET + WIDTH;
    const Rect r = Rect::new_(h.rect.x - d, h.rect.y - d, h.rect.w + 2.0f * d, h.rect.h + 2.0f * d);
    f.g.stroke(r, R_CTRL + d, WIDTH, th().accent);
}

// Right side of the title row: offline note on pages that configure the
// mouse, otherwise whether the last change reached it.
void header_status(Frame& f, const View& v) {
    constexpr float H = 28.0f;
    constexpr float MAX_W = 380.0f;
    const bool offline = configures(v.page) && !v.connected;
    std::string_view text;
    Color dot_c;
    uint8_t alpha = 255;
    if (offline) {
        text = tr(T::OfflineBanner);
        dot_c = th().warn;
    } else if (std::holds_alternative<sync::Waiting>(v.sync)) {
        text = tr(T::SyncWaiting);
        dot_c = th().subtle;
    } else if (const auto* saved = std::get_if<sync::Saved>(&v.sync)) {
        text = tr(T::SyncSaved);
        dot_c = th().good;
        alpha = saved->alpha;
    } else {
        return;
    }
    const float w = std::min(text_w(text, Size::Caption) + 52.0f, MAX_W);
    const Rect r = Rect::new_(X0 + CW - w, TITLE_Y - 2.0f, w, H);
    f.g.fill(r, 0.0f, Color{th().panel._0, alpha});
    f.g.stroke(r, 0.0f, 1.0f, Color{th().line._0, alpha});
    dot(f.g, r.x + 15.0f, r.y + H / 2.0f, 4.0f, Color{dot_c._0, alpha});
    const Rect label = Rect::new_(r.x + 26.0f, r.y, r.w - 34.0f, H);
    f.g.text(text, label, Size::Caption, Weight::Normal, Align::Left, Color{th().muted._0, alpha});
}

// Bottom message with an optional "Undo".
void toast(Frame& f, const Toast& t) {
    constexpr float W = 420.0f;
    constexpr float H = 44.0f;
    const Rect r = Rect::new_(X0 + (CW - W) / 2.0f, PAGE_H - H - 4.0f, W, H);
    f.g.fill(r, RADIUS, th().card_hi);
    f.g.stroke(r, RADIUS, 1.0f, th().border);

    const float undo_w = t.undo ? text_w(tr(T::UndoBtn), Size::Body) + 32.0f : 0.0f;
    const Rect label = Rect::new_(r.x + 18.0f, r.y, r.w - 36.0f - undo_w, r.h);
    f.g.text(t.text, label, Size::Body, Weight::Normal, Align::Left, th().text);
    if (!t.undo) {
        return;
    }
    const Rect b = Rect::new_(r.x + r.w - undo_w - 8.0f, r.y + 6.0f, undo_w, r.h - 12.0f);
    const bool hot = f.button(act::Undo{}, b);
    f.g.fill(b, R_CTRL, hot ? th().hover : th().card_hi);
    f.g.text(tr(T::UndoBtn), b, Size::Body, Weight::Semibold, Align::Center, th().accent);
}

// ---- icons (24-unit drawings on a 20 px grid at x, y) ------------------------

constexpr float ICON_PX = 20.0f;
constexpr float ICON_SCALE = ICON_PX / 24.0f;
constexpr float ICON_STROKE = 1.5f;

} // namespace

void icon(const gfx::Gfx& g, Page page, float x, float y, Color c) {
    const float s = ICON_SCALE;
    const auto p = [&](float a, float b) { return std::pair<float, float>{x + a * s, y + b * s}; };
    const float w = ICON_STROKE;

    switch (page) {
    case Page::Overview: {
        constexpr std::array<std::pair<float, float>, 4> CELLS = {{{4.0f, 4.0f}, {13.0f, 4.0f}, {4.0f, 13.0f}, {13.0f, 13.0f}}};
        for (const auto& [a, b] : CELLS) {
            const auto [px, py] = p(a, b);
            g.stroke(Rect::new_(px, py, 7.0f * s, 7.0f * s), 0.0f, w, c);
        }
        break;
    }
    case Page::Dpi: {
        const auto [cx, cy] = p(12.0f, 12.0f);
        frame(g, cx, cy, 4.0f * s, w, c);
        constexpr std::array<std::array<float, 4>, 4> TICKS = {
            {{12.0f, 2.0f, 12.0f, 6.0f}, {12.0f, 18.0f, 12.0f, 22.0f}, {2.0f, 12.0f, 6.0f, 12.0f}, {18.0f, 12.0f, 22.0f, 12.0f}}};
        for (const auto& [a, b, d, e] : TICKS) {
            const auto [x0, y0] = p(a, b);
            const auto [x1, y1] = p(d, e);
            g.line(x0, y0, x1, y1, w, c);
        }
        break;
    }
    case Page::Polling: {
        constexpr std::array<std::pair<float, float>, 6> WAVE = {
            {{2.0f, 12.0f}, {7.0f, 12.0f}, {9.0f, 6.0f}, {13.0f, 18.0f}, {15.0f, 12.0f}, {22.0f, 12.0f}}};
        std::vector<std::pair<float, float>> pts;
        for (const auto& [a, b] : WAVE) {
            pts.push_back(p(a, b));
        }
        g.polyline(pts, w, c);
        break;
    }
    case Page::Lighting: {
        // Sun: lighting.
        const auto [cx, cy] = p(12.0f, 12.0f);
        frame(g, cx, cy, 4.5f * s, w, c);
        for (int k = 0; k < 8; k++) {
            const float a = static_cast<float>(k) * (std::numbers::pi_v<float> / 4.0f);
            const float x0 = cx + std::cos(a) * 7.5f * s;
            const float y0 = cy + std::sin(a) * 7.5f * s;
            const float x1 = cx + std::cos(a) * 10.0f * s;
            const float y1 = cy + std::sin(a) * 10.0f * s;
            g.line(x0, y0, x1, y1, w, c);
        }
        break;
    }
    case Page::Buttons: {
        // Mouse outline: buttons.
        const auto [x0, y0] = p(7.0f, 3.0f);
        g.stroke(Rect::new_(x0, y0, 10.0f * s, 18.0f * s), 0.0f, w, c);
        const auto [lx, ly0] = p(12.0f, 4.0f);
        const float ly1 = p(12.0f, 10.0f).second;
        g.line(lx, ly0, lx, ly1, w, c);
        break;
    }
    case Page::Stats: {
        constexpr std::array<std::pair<float, float>, 3> BARS = {{{5.0f, 11.0f}, {12.0f, 5.0f}, {19.0f, 14.0f}}};
        for (const auto& [a, top] : BARS) {
            const auto [x0, y0] = p(a, top);
            const float y1 = p(a, 20.0f).second;
            g.line(x0, y0, x0, y1, w + 0.5f, c);
        }
        break;
    }
    default: {
        // Two sliders: a track broken around its knob.
        constexpr float KNOB = 3.0f;
        constexpr std::array<std::pair<float, float>, 2> SLIDERS = {{{7.0f, 16.0f}, {17.0f, 8.0f}}};
        for (const auto& [b, knob] : SLIDERS) {
            const auto [x0, y0] = p(3.0f, b);
            const float x1 = p(21.0f, b).first;
            const auto [kx, ky] = p(knob, b);
            const float gap = (KNOB + 1.5f) * s;
            g.line(x0, y0, kx - gap, y0, w, c);
            g.line(kx + gap, y0, x1, y0, w, c);
            frame(g, kx, ky, KNOB * s, w, c);
        }
        break;
    }
    }
}

void logo(const gfx::Gfx& g, float x, float y, float size) {
    using Pt = std::pair<float, float>;
    constexpr float GRID = 24.0f;
    // 1.3 on the grid; never thinner than a pixel.
    constexpr float STROKE = 1.3f;
    constexpr std::array<Pt, 8> BODY_ = {
        {{9.0f, 7.5f}, {15.0f, 7.5f}, {16.5f, 9.0f}, {16.5f, 21.0f}, {15.0f, 22.5f}, {9.0f, 22.5f}, {7.5f, 21.0f}, {7.5f, 9.0f}}};
    constexpr std::array<std::array<Pt, 2>, 2> SPLIT = {{{{{12.0f, 7.5f}, {12.0f, 12.5f}}}, {{{7.5f, 12.5f}, {16.5f, 12.5f}}}}};
    // Left side; the right one mirrors it around x = 12.
    constexpr std::array<Pt, 4> WHISKER_TOP = {{{10.0f, 3.5f}, {6.5f, 3.5f}, {5.0f, 2.0f}, {2.5f, 2.0f}}};
    constexpr std::array<Pt, 2> WHISKER_MID = {{{10.0f, 5.0f}, {2.0f, 5.0f}}};
    constexpr std::array<Pt, 4> WHISKER_LOW = {{{10.0f, 6.5f}, {6.5f, 6.5f}, {5.0f, 8.0f}, {2.5f, 8.0f}}};
    const std::array<std::span<const Pt>, 3> WHISKERS = {WHISKER_TOP, WHISKER_MID, WHISKER_LOW};

    const float s = size / GRID;
    const float w = std::max(STROKE * s, 1.0f);
    const Color c = th().text;
    const auto at_ = [&](Pt pt) { return Pt{x + pt.first * s, y + pt.second * s}; };
    const auto trace = [&](std::span<const Pt> pts) {
        for (size_t k = 0; k + 1 < pts.size(); k++) {
            const auto [x0, y0] = at_(pts[k]);
            const auto [x1, y1] = at_(pts[k + 1]);
            g.line(x0, y0, x1, y1, w, c);
        }
    };

    std::vector<Pt> body(BODY_.begin(), BODY_.end());
    body.push_back(BODY_[0]);
    trace(body);
    for (const auto& line : SPLIT) {
        trace(line);
    }
    for (std::span<const Pt> whisker : WHISKERS) {
        trace(whisker);
        std::vector<Pt> mirrored;
        for (const auto& [px, py] : whisker) {
            mirrored.push_back({GRID - px, py});
        }
        trace(mirrored);
    }
    const auto [nx, ny] = at_({11.0f, 4.0f});
    g.fill(Rect::new_(nx, ny, 2.0f * s, 2.0f * s), 0.0f, th().acc_fill);
}

namespace {

// The "Alive" backdrop of the content area: a grid that fades in toward
// the bottom-right, where pages are empty, and a field of dots in that
// corner. Static; drawn under everything.
//
//  dense content here: nothing     ·
//                              ┼───┼───┼
//                          ┼───┼ · ┼ · ┼   grid and dots grow stronger
//                      ┼───┼ · ┼ · ┼ · ┼   toward this corner
void backdrop(const gfx::Gfx& g) {
    constexpr float CELL = 24.0f;
    // The grid starts 30 % of the way along the diagonal.
    constexpr float GRID_FROM = 0.3f;
    constexpr float DOT_STEP = 6.0f;
    constexpr float DOT = 1.4f;
    constexpr float DOT_AREA = 0.65f;
    constexpr float DOT_ALPHA = 0.28f;
    // The dots are gone 70 % of the way from the corner.
    constexpr float DOT_REACH = 0.7f;
    // Fainter than this is not worth a draw call.
    constexpr float VISIBLE = 0.03f;
    const Rect area = Rect::new_(SIDE_W, TITLE_H, WIDTH - SIDE_W, PAGE_H - TITLE_H);
    const float strength = th().dark ? 0.6f : 0.9f;
    const auto ink = [](Color c, float a) { return Color{c._0, util::to_int<uint8_t>(a * 255.0f)}; };

    // 0 in the top-left corner of the area, 1 in the bottom-right one.
    const auto along = [&](float x, float y) { return ((x - area.x) / area.w + (y - area.y) / area.h) / 2.0f; };
    const auto grid_alpha = [&](float x, float y) {
        return std::clamp((along(x, y) - GRID_FROM) / (1.0f - GRID_FROM), 0.0f, 1.0f) * strength * 0.7f;
    };
    const size_t cols = util::to_int<size_t>(std::ceil(area.w / CELL));
    const size_t rows = util::to_int<size_t>(std::ceil(area.h / CELL));
    for (size_t row = 0; row < rows; row++) {
        for (size_t col = 0; col < cols; col++) {
            const float x = area.x + static_cast<float>(col) * CELL;
            const float y = area.y + static_cast<float>(row) * CELL;
            const float a = grid_alpha(x + CELL / 2.0f, y + CELL / 2.0f);
            if (a < VISIBLE) {
                continue;
            }
            // Each cell draws its top and left edge.
            g.fill(Rect::new_(x, y, CELL, 1.0f), 0.0f, ink(th().line2, a));
            g.fill(Rect::new_(x, y, 1.0f, CELL), 0.0f, ink(th().line2, a));
        }
    }

    // Dots: strongest in the corner, fading with the distance from it.
    const float corner_x = area.x + area.w;
    const float corner_y = area.y + area.h;
    const float reach_w = area.w * DOT_AREA;
    const float reach_h = area.h * DOT_AREA;
    float y = corner_y - DOT_STEP / 2.0f;
    while (y > corner_y - reach_h) {
        float x = corner_x - DOT_STEP / 2.0f;
        while (x > corner_x - reach_w) {
            const float fx = (corner_x - x) / reach_w;
            const float fy = (corner_y - y) / reach_h;
            const float far = std::sqrt(fx * fx + fy * fy) / DOT_REACH;
            const float a = DOT_ALPHA * (1.0f - far);
            if (a >= VISIBLE) {
                g.fill(Rect::new_(x, y, DOT, DOT), 0.0f, ink(th().text, a));
            }
            x -= DOT_STEP;
        }
        y -= DOT_STEP;
    }
}

// Fine grain on the sidebar: sparse 1 px specks, the same every frame.
void speckle(const gfx::Gfx& g, Rect r) {
    constexpr size_t SPECKS = 2200;
    constexpr uint32_t SEED = 0x5eed1e55;
    const uint8_t alpha = th().dark ? 0x1c : 0x16;
    uint32_t state = SEED;
    // A small linear congruential generator: the pattern must not change
    // between frames, so no clock and no global randomness.
    const auto next = [&] {
        state = state * 1664525u + 1013904223u;
        return static_cast<float>(state >> 8) / static_cast<float>(1u << 24);
    };
    for (size_t k = 0; k < SPECKS; k++) {
        const float x = r.x + std::floor(next() * (r.w - 1.0f));
        const float y = r.y + std::floor(next() * r.h);
        g.fill(Rect::new_(x, y, 1.0f, 1.0f), 0.0f, Color{th().text._0, alpha});
    }
}

enum class WinIcon {
    Minimize,
    Close,
};

// A 10 px stroke icon of a window button, centred on (`cx`, `cy`).
void win_icon(const gfx::Gfx& g, WinIcon icon_, float cx, float cy) {
    constexpr float HALF = 5.0f;
    const Color c = th().text;
    switch (icon_) {
    case WinIcon::Minimize:
        g.line(cx - HALF, cy, cx + HALF, cy, 1.0f, c);
        break;
    case WinIcon::Close:
        g.line(cx - HALF, cy - HALF, cx + HALF, cy + HALF, 1.0f, c);
        g.line(cx - HALF, cy + HALF, cx + HALF, cy - HALF, 1.0f, c);
        break;
    }
}

// Title bar: logo, app name, the mouse in use (a click changes it),
// window buttons. Its empty part moves the window.
void title_bar(Frame& f, const View& v) {
    constexpr float PAD = 12.0f;
    constexpr float LOGO = 18.0f;
    constexpr float GAP = 8.0f;
    constexpr float DEVICE_H = 22.0f;
    constexpr float DEVICE_PAD = 9.0f;
    constexpr float DEVICE_MAX = 300.0f;
    constexpr float WIN_BTN_W = 40.0f;
    // Window buttons, right to left.
    const std::array<std::pair<Act, WinIcon>, 2> WIN_BUTTONS = {{{act::WinClose{}, WinIcon::Close}, {act::WinMinimize{}, WinIcon::Minimize}}};

    const Rect bar = Rect::new_(0.0f, 0.0f, WIDTH, TITLE_H);
    f.g.fill(bar, 0.0f, th().side);
    f.g.fill(Rect::new_(0.0f, TITLE_H - 1.0f, WIDTH, 1.0f), 0.0f, th().line);
    // Under everything else in the bar: what is not a control drags.
    f.hits.push_back(Hit{act::Caption{}, bar, kind::Caption{}});

    logo(f.g, PAD, (TITLE_H - LOGO) / 2.0f, LOGO);
    const std::string name = to_upper(whisker::APP_NAME);
    const float name_x = PAD + LOGO + GAP;
    const float name_w = text_w(name, Size::AppName);
    f.g.text(name, Rect::new_(name_x, 0.0f, name_w + 8.0f, TITLE_H), Size::AppName, Weight::Semibold, Align::Left, th().text);

    // The mouse in use; with no name yet there is nothing to show.
    if (!v.device_name.empty()) {
        const float w = std::min(text_w(v.device_name, Size::Caption) + 2.0f * DEVICE_PAD, DEVICE_MAX);
        const Rect r = Rect::new_(name_x + name_w + 14.0f, (TITLE_H - DEVICE_H) / 2.0f, w, DEVICE_H);
        const bool hot = f.button(act::ChangeMouse{}, r);
        f.g.fill(r, 0.0f, hot ? th().sel : th().input);
        f.g.stroke(r, 0.0f, 1.0f, th().line2);
        const Rect label = Rect::new_(r.x + DEVICE_PAD, r.y, r.w - 2.0f * DEVICE_PAD, r.h);
        f.g.text(v.device_name, label, Size::Caption, Weight::Medium, Align::Left, th().text);
    }

    // Text mode switch: ">_ TUI", or "GUI" on the accent while it is on.
    constexpr float MODE_H = 22.0f;
    const std::string_view label = v.tui ? "GUI" : ">_ TUI";
    const float mode_w = text_w(label, Size::Key) + 22.0f;
    const Rect mode = Rect::new_(WIDTH - static_cast<float>(WIN_BUTTONS.size()) * WIN_BTN_W - 9.0f - mode_w,
                                 (TITLE_H - MODE_H) / 2.0f, mode_w, MODE_H);
    const bool hot = f.button(act::ToggleTui{}, mode);
    if (v.tui) {
        f.g.fill(mode, 0.0f, th().acc_fill);
    } else {
        f.g.fill(mode, 0.0f, hot ? th().sel : th().input);
        f.g.stroke(mode, 0.0f, 1.0f, th().line2);
    }
    const Color ink = v.tui ? th().acc_on : hot ? th().text : th().muted;
    f.g.text(label, mode, Size::Key, Weight::Semibold, Align::Center, ink);

    for (size_t k = 0; k < WIN_BUTTONS.size(); k++) {
        const auto& [act_, icon_] = WIN_BUTTONS[k];
        const Rect r = Rect::new_(WIDTH - static_cast<float>(k + 1) * WIN_BTN_W, 0.0f, WIN_BTN_W, TITLE_H - 1.0f);
        if (f.button(act_, r)) {
            f.g.fill(r, 0.0f, th().sel);
        }
        f.g.fill(Rect::new_(r.x, 0.0f, 1.0f, TITLE_H - 1.0f), 0.0f, th().line);
        win_icon(f.g, icon_, r.x + r.w / 2.0f, TITLE_H / 2.0f);
    }
}

} // namespace

float pro_tag(Frame& f, float x, float y) {
    constexpr float H = 16.0f;
    constexpr float PAD = 5.0f;
    constexpr std::string_view LABEL = "PRO";
    const float w = text_w(LABEL, Size::Tag) + 2.0f * PAD;
    const Rect r = Rect::new_(x, y, w, H);
    f.g.fill(r, 0.0f, th().acc_fill);
    f.g.text(LABEL, Rect::new_(r.x + PAD, r.y, r.w, r.h), Size::Tag, Weight::Semibold, Align::Left, th().acc_on);
    return w;
}

namespace {

// Hatched strip between the free pages and the PRO group: diagonal
// hairlines every 6 px, a hairline above and below.
void hatch(const gfx::Gfx& g, Rect r) {
    constexpr float STEP = 6.0f;
    g.fill(Rect::new_(r.x, r.y, r.w, 1.0f), 0.0f, th().line);
    g.fill(Rect::new_(r.x, r.y + r.h - 1.0f, r.w, 1.0f), 0.0f, th().line);

    // Each line climbs from the bottom edge to the top one, 45 degrees.
    const float rise = r.h - 2.0f;
    float x = r.x - rise;
    while (x < r.x + r.w) {
        // Clipped to the strip at both ends.
        const float x0 = std::max(x, r.x);
        const float x1 = std::min(x + rise, r.x + r.w);
        const float y0 = r.y + r.h - 1.0f - (x0 - x);
        const float y1 = r.y + r.h - 1.0f - (x1 - x);
        g.line(x0, y0, x1, y1, 1.0f, th().line2);
        x += STEP;
    }
}

// Sidebar entry: a page. Rust `enum Nav { Page(Page) }`.
struct Nav {
    Page page;
};

// Left padding of nav items and the PRO tag.
constexpr float NAV_PAD = 14.0f;
// Nav icons are drawn for 24 px rows; their box is 20 px.
constexpr float NAV_ICON = 20.0f;

enum class ProIcon {
    Profiles,
    Overlay,
};

// Icon of a PRO page, on a 14 px grid.
void pro_icon(const gfx::Gfx& g, ProIcon icon_, float x, float y, Color c) {
    switch (icon_) {
    // Two stacked squares.
    case ProIcon::Profiles:
        g.stroke(Rect::new_(x + 3.0f, y, 11.0f, 11.0f), 0.0f, 1.0f, c);
        g.line(x + 0.5f, y + 3.0f, x + 0.5f, y + 13.5f, 1.0f, c);
        g.line(x + 0.5f, y + 13.5f, x + 11.0f, y + 13.5f, 1.0f, c);
        break;
    // A screen with a box in its corner.
    case ProIcon::Overlay:
        g.stroke(Rect::new_(x, y + 1.0f, 14.0f, 12.0f), 0.0f, 1.0f, c);
        g.stroke(Rect::new_(x + 2.5f, y + 3.5f, 5.0f, 4.0f), 0.0f, 1.0f, c);
        break;
    }
}

// Sidebar entry: icon, name. The current one gets the selection fill
// and a 2 px accent bar on the left, its only mark.
void nav_item(Frame& f, Nav item, Rect r, Mark mark) {
    constexpr float BAR_W = 2.0f;
    const Act act_ = act::Nav{item.page};
    const std::string_view label = tr(title(item.page));
    const bool sel = mark == Mark::Current;
    const bool hot = f.button(act_, r);
    if (sel) {
        // The right edge leans in toward the bottom.
        const float x1 = r.x + r.w;
        const float y1 = r.y + r.h;
        const Points pts = {{r.x, r.y}, {x1, r.y}, {x1 - NAV_SLANT, y1}, {r.x, y1}};
        f.g.fill_path(polygon(pts), th().sel);
        f.g.fill(Rect::new_(r.x, r.y, BAR_W, r.h), 0.0f, th().acc_fill);
    } else if (hot) {
        f.g.fill(r, 0.0f, Color{th().sel._0, 0x80});
    }
    const Color c = sel ? th().text : th().muted;
    const float icon_y = r.y + (r.h - NAV_ICON) / 2.0f;
    switch (item.page) {
    case Page::Profiles:
        pro_icon(f.g, ProIcon::Profiles, r.x + NAV_PAD, r.y + (r.h - 14.0f) / 2.0f, c);
        break;
    case Page::Overlay:
        pro_icon(f.g, ProIcon::Overlay, r.x + NAV_PAD, r.y + (r.h - 14.0f) / 2.0f, c);
        break;
    default:
        icon(f.g, item.page, r.x + NAV_PAD - 3.0f, icon_y, c);
        break;
    }
    const float text_x = r.x + NAV_PAD + NAV_ICON + 4.0f;
    const Weight weight = sel ? Weight::Semibold : Weight::Medium;
    f.g.text(label, Rect::new_(text_x, r.y, r.w - text_x - 4.0f, r.h), Size::Body, weight, Align::Left, c);
}

void sidebar(Frame& f, const View& v) {
    constexpr float HATCH_H = 8.0f;
    constexpr float PRO_ROW_H = 30.0f;
    constexpr float FOOT_PAD = 4.0f;
    // Pages of the PRO version: mock-ups in this one.
    constexpr std::array<Page, 1> PRO_PAGES = {Page::Overlay};

    const Rect side = Rect::new_(0.0f, TITLE_H, SIDE_W, PAGE_H - TITLE_H);
    f.g.fill(side, 0.0f, th().side);
    if (v.fx_texture) {
        speckle(f.g, side);
    }
    f.g.fill(Rect::new_(SIDE_W - 1.0f, TITLE_H, 1.0f, side.h), 0.0f, th().line);
    const auto item = [](float y) { return Rect::new_(0.0f, y, SIDE_W - 1.0f, NAV_STEP); };

    float y = NAV_TOP;
    for (Page page : nav_pages(v.caps)) {
        nav_item(f, Nav{page}, item(y), mark_of(nav(v.page) == page));
        y += NAV_STEP;
    }

    // The PRO group: one hatched strip, the tag, its pages.
    y += 8.0f;
    hatch(f.g, Rect::new_(0.0f, y, SIDE_W - 1.0f, HATCH_H));
    y += HATCH_H;
    pro_tag(f, NAV_PAD, y + (PRO_ROW_H - 16.0f) / 2.0f);
    y += PRO_ROW_H;
    for (Page page : PRO_PAGES) {
        nav_item(f, Nav{page}, item(y), mark_of(nav(v.page) == page));
        y += NAV_STEP;
    }

    // Pinned at the bottom, over a hairline: Settings (About is a tab of it).
    const float foot = PAGE_H - FOOT_PAD - NAV_STEP;
    f.g.fill(Rect::new_(0.0f, foot - FOOT_PAD, SIDE_W - 1.0f, 1.0f), 0.0f, th().line);
    nav_item(f, Nav{Page::General}, item(foot), mark_of(nav(v.page) == Page::General));
}

// "Connected · 55 %" (⚡ while charging) and the color of its square:
// green, the warning color when the battery runs low, muted offline.
std::pair<std::string, Color> status_text(const View& v) {
    constexpr uint8_t LOW_PCT = 20;
    if (!v.connected) {
        return {std::string(tr(T::Disconnected)), th().muted};
    }
    if (!v.has_battery) {
        return {std::string(tr(T::LinkConnected)), th().good};
    }
    const std::string_view charging = v.charge == Charge::Charging ? " ⚡" : "";
    const Color c = v.battery < LOW_PCT ? th().warn : th().good;
    return {std::string(tr(T::LinkConnected)) + " · " + battery_text(v) + std::string(charging), c};
}

// Status bar: connection and battery on the left (a click opens
// Settings › Mouse), a new version on the right.
void status_bar(Frame& f, const View& v) {
    constexpr float PAD = 12.0f;
    constexpr float DOT = 11.0f;
    constexpr float MARK_H = 8.0f;
    constexpr float MARK_SKEW = 3.0f;
    const Rect bar = Rect::new_(0.0f, PAGE_H, WIDTH, STATUS_H);
    f.g.fill(bar, 0.0f, th().side);
    f.g.fill(Rect::new_(0.0f, PAGE_H, WIDTH, 1.0f), 0.0f, th().line);
    update::status_notice(f, v.update);

    const auto [text, c] = status_line(v);
    const float w = text_w(text, Size::Caption) + DOT + 8.0f + 2.0f * PAD;
    const Rect area = Rect::new_(0.0f, PAGE_H + 1.0f, w, STATUS_H - 1.0f);
    if (f.button(act::Nav{Page::Mouse}, area)) {
        f.g.fill(area, 0.0f, th().sel);
    }
    // An 11 x 8 parallelogram, leaning right.
    const float mx = PAD;
    const float my = PAGE_H + (STATUS_H - MARK_H) / 2.0f + 0.5f;
    const Color mark_c = v.connected ? Color{c._0, v.status_pulse} : c;
    const Points mark = {{mx + MARK_SKEW, my}, {mx + DOT, my}, {mx + DOT - MARK_SKEW, my + MARK_H}, {mx, my + MARK_H}};
    f.g.fill_path(polygon(mark), mark_c);
    const Rect label = Rect::new_(PAD + DOT + 8.0f, PAGE_H + 1.0f, w, STATUS_H - 1.0f);
    f.g.text(text, label, Size::Caption, Weight::Normal, Align::Left, th().muted);
}

} // namespace

std::pair<std::string, Color> status_line(const View& v) {
    auto [text, c] = status_text(v);
    if (!v.connected || v.device.firmware.empty()) {
        return {std::move(text), c};
    }
    return {text + " · FW " + v.device.firmware, c};
}

// ---- pages ---------------------------------------------------------------

namespace {

// Value not known yet (no answer from the mouse, no measurement).
constexpr std::string_view UNKNOWN = "—";

// Whether a stat strip carries the "+" corner marks (Overview only).
enum class Corners {
    Marked,
    Plain,
};

// Side padding of a stat cell.
constexpr float STAT_PAD_X = 14.0f;
// Lines of a note that fit under a cell's bar.
constexpr size_t STAT_NOTE_LINES = 2;
// Most cells the Overview strip holds: battery, DPI, polling rate, today.
constexpr size_t OVERVIEW_CELLS = 4;

// Lines `text` takes when wrapped by words into width `w` (rough, as
// `text_w`).
size_t wrapped_lines(std::string_view text, float w, Size size) {
    const float space = text_w(" ", size);
    size_t lines = 0;
    float used = 0.0f;
    for (std::string_view word : split_whitespace(text)) {
        const float word_w = text_w(word, size);
        if (word_w > w) {
            // No spaces to break at (Japanese, Chinese): broken anywhere.
            lines += util::to_int<size_t>(std::ceil(word_w / w));
            used = std::fmod(word_w, w);
        } else if (lines == 0 || used + space + word_w > w) {
            lines += 1;
            used = word_w;
        } else {
            used += space + word_w;
        }
    }
    return lines;
}

// Crosshair marks "+" centered on the outer corners of `r`: the one
// ornament of the Overview strip.
void corner_marks(const gfx::Gfx& g, Rect r) {
    constexpr float ARM = 4.5f;
    const std::array<std::pair<float, float>, 4> corners = {
        {{r.x, r.y}, {r.x + r.w, r.y}, {r.x, r.y + r.h}, {r.x + r.w, r.y + r.h}}};
    for (auto [x, y] : corners) {
        x -= 0.5f;
        y -= 0.5f;
        g.line(x - ARM, y + 0.5f, x + ARM + 1.0f, y + 0.5f, 1.0f, th().line2);
        g.line(x + 0.5f, y - ARM, x + 0.5f, y + ARM + 1.0f, 1.0f, th().line2);
    }
}

// The numbers of a page at a glance: equal cells in one panel, split by
// hairlines, with "+" marks on the outer corners.
//
//  +                                              +
//   Battery     | DPI          | Polling rate | Today
//   78 %        | 2400         | 500 Hz       | 1 853
//   ━━━━━━──    | Stage 3 of 6 |              | clicks · 36 m moved
//   ≈ 21 days
//  +                                              +
void stat_strip(Frame& f, Rect r, std::span<const Stat> cells, Corners corners) {
    constexpr float PAD_X = STAT_PAD_X;
    constexpr float PAD_Y = 12.0f;
    constexpr float VALUE_Y = 30.0f;
    constexpr float VALUE_H = 34.0f;
    constexpr float BAR_H = METER_H;
    // Under the number: to a plain note, and to and from a bar. The bar
    // sits closer, so that a two-line note under it clears the bottom edge.
    constexpr float NOTE_GAP = 6.0f;
    constexpr float BAR_GAP = 2.0f;
    constexpr float BAR_NOTE_GAP = 4.0f;
    f.card(r);
    if (corners == Corners::Marked) {
        corner_marks(f.g, r);
    }

    const float w = r.w / static_cast<float>(std::max<size_t>(cells.size(), 1));
    for (size_t k = 0; k < cells.size(); k++) {
        const Stat& c = cells[k];
        const float x = r.x + static_cast<float>(k) * w;
        if (k > 0) {
            f.g.fill(Rect::new_(x, r.y, 1.0f, r.h), 0.0f, th().line);
        }
        const float cx = x + PAD_X;
        const float cw = w - 2.0f * PAD_X;
        f.g.text(c.label, Rect::new_(cx, r.y + PAD_Y, cw, 16.0f), Size::Caption, Weight::Normal, Align::Left, th().muted);

        const Rect value = Rect::new_(cx, r.y + VALUE_Y, cw, VALUE_H);
        float below = value.y + VALUE_H + (c.bar.has_value() ? BAR_GAP : NOTE_GAP);
        if (c.value == UNKNOWN) {
            skeleton(f.g, Rect::new_(value.x, value.y + 8.0f, 72.0f, 20.0f));
        } else if (c.value.empty()) {
            // No number to show: the note takes its place.
            below = value.y + 8.0f;
        } else {
            f.g.text(c.value, value, Size::Hero, Weight::Medium, Align::Left, th().text);
            const float unit_x = value.x + text_w(c.value, Size::Hero) + 6.0f;
            f.g.text(c.unit, Rect::new_(unit_x, value.y + 13.0f, cw, 16.0f), Size::Caption, Weight::Normal, Align::Left, th().muted);
        }
        if (c.bar) {
            const auto [pct, color] = *c.bar;
            meter(f.g, Rect::new_(cx, below, cw, BAR_H), pct, color);
            below += BAR_H + BAR_NOTE_GAP;
        }
        f.g.text(c.note, Rect::new_(cx, below, cw, 32.0f), Size::Caption, Weight::Normal, Align::Wrap, th().muted);
    }
}

bool is_ascii_digit(char c) {
    return c >= '0' && c <= '9';
}

// "500 Hz" -> ("500", "Hz"); a value without a unit keeps it empty.
std::pair<std::string, std::string_view> split_unit(std::string_view value) {
    const size_t space = value.rfind(' ');
    if (space == std::string_view::npos) {
        return {std::string(value), ""};
    }
    const std::string_view number = value.substr(0, space);
    const std::string_view unit = value.substr(space + 1);
    if (std::ranges::any_of(number, is_ascii_digit) && !std::ranges::any_of(unit, is_ascii_digit)) {
        return {std::string(number), unit};
    }
    return {std::string(value), ""};
}

std::string hz(uint32_t rate) {
    return std::to_string(rate) + " Hz";
}

// "Measured: 498 Hz" once Raw Input has a real measurement.
std::string measured_note(const View& v) {
    if (!v.measured) {
        return {};
    }
    return fill(tr(T::MeasuredValue), {hz(*v.measured)});
}

std::string measured(const View& v) {
    if (!v.measured) {
        return std::string(UNKNOWN);
    }
    return hz(*v.measured);
}

// Measured rate: (value, note); no value until the mouse moved.
std::pair<std::string, std::string_view> rate_value(std::optional<uint32_t> last) {
    if (last) {
        return {hz(*last), tr(T::MeasuredMoving)};
    }
    return {std::string(), tr(T::MoveMouse)};
}

} // namespace

std::vector<Stat> overview_stats(const View& v) {
    constexpr std::string_view RATE_UNIT = "Hz";
    std::vector<Stat> cells;

    // Battery: from the mouse's driver, or from the OS for a Bluetooth mouse.
    if (v.caps.battery || (v.connected && v.has_battery)) {
        const bool shown = v.connected && v.has_battery;
        // "78 %" or "≈ 50 %": the number, then its unit.
        std::string value = std::string(UNKNOWN);
        std::string_view unit;
        if (shown) {
            value = std::string(trim_end_matches(battery_text(v), " %"));
            unit = "%";
        }
        const std::string_view note = shown ? battery_hint(v) : std::string_view(v.link);
        const uint8_t pct = shown ? v.battery : 0;
        cells.push_back(Stat{tr(T::Battery), std::move(value), unit, std::string(note), std::pair{pct, battery_color(v)}});
    }

    // No DPI cell for a mouse that neither sets nor reports DPI (M705).
    const bool stages = v.caps.dpi == devices::DpiUi::Stages;
    if (v.caps.dpi != devices::DpiUi::None || v.basic.dpi.has_value() || v.basic.stage.has_value()) {
        std::string dpi_;
        std::string note;
        if (!stages) {
            const auto& b = v.basic;
            std::string stage_note;
            if (b.stage && b.stages) {
                stage_note = fill(tr(T::StageOf), {std::to_string(*b.stage), std::to_string(*b.stages)});
            }
            if (b.dpi) {
                dpi_ = std::to_string(*b.dpi);
                note = std::move(stage_note);
            } else if (b.stage && b.stages) {
                dpi_ = std::to_string(*b.stage) + " / " + std::to_string(*b.stages);
                note = std::move(stage_note);
            } else {
                dpi_ = std::string(UNKNOWN);
            }
        } else if (v.active < v.stages.size()) {
            const size_t enabled = static_cast<size_t>(std::ranges::count_if(v.stages, [](const StageView& s) { return s.enabled; }));
            dpi_ = std::to_string(v.stages[v.active].dpi);
            note = fill(tr(T::StageOf), {std::to_string(v.active + 1), std::to_string(enabled)});
        } else {
            dpi_ = std::string(UNKNOWN);
        }
        cells.push_back(Stat{tr(T::ActiveDpi), std::move(dpi_), "", std::move(note), std::nullopt});
    }

    // Polling rate: what the mouse is set to; where it does not tell,
    // what Raw Input measures while it moves.
    std::string rate;
    std::string note;
    if (v.caps.polling && stages) {
        rate = hz(at(RATES, v.polling));
        note = measured_note(v);
    } else if (v.caps.polling) {
        rate = v.basic.rate ? hz(*v.basic.rate) : std::string(UNKNOWN);
        note = measured_note(v);
    } else {
        auto [value, rate_note] = rate_value(v.last_rate);
        rate = std::move(value);
        note = std::string(rate_note);
    }
    // The unit outlives the text it was split from.
    auto [number, unit] = split_unit(rate);
    const std::string_view kept = unit.empty() ? std::string_view() : RATE_UNIT;
    cells.push_back(Stat{tr(T::PollingRate), std::move(number), kept, std::move(note), std::nullopt});

    std::string today = fill(tr(T::ClicksMoved), {v.today_distance});
    cells.push_back(Stat{tr(T::Today), v.today_clicks, "", std::move(today), std::nullopt});
    return cells;
}

namespace {

// Overview: what the mouse reports, as one strip of numbers; then the
// quick DPI switch and, for a mouse with button settings, the profiles.
void overview(Frame& f, const View& v) {
    constexpr float STRIP_H = 108.0f;
    const bool stages = v.caps.dpi == devices::DpiUi::Stages;
    const std::vector<Stat> cells = overview_stats(v);
    stat_strip(f, Rect::new_(X0, TOP, CW, STRIP_H), cells, Corners::Marked);
    float y = TOP + STRIP_H + PANEL_GAP;

    // Quick DPI switch: one segment per enabled stage.
    if (stages) {
        const Rect panel = Rect::new_(X0, y, CW, PANEL_HEAD + SEGMENT_H + 2.0f * PANEL_PAD);
        const Rect body = f.panel(panel, tr(T::QuickDpi));
        f.panel_link(panel, act::Nav{Page::Dpi}, tr(T::EditStages));
        std::vector<Segment> items;
        for (size_t i = 0; i < v.stages.size(); i++) {
            const StageView& s = v.stages[i];
            if (s.enabled) {
                items.push_back(Segment::new_(act::Activate{i}, std::to_string(s.dpi), i == v.active));
            }
        }
        f.segments(Rect::new_(body.x + PANEL_PAD, body.y + PANEL_PAD, body.w - 2.0f * PANEL_PAD, SEGMENT_H), items);
        y += panel.h + PANEL_GAP;
    }
    if (v.caps.buttons) {
        profiles::switch_(f, v, Rect::new_(X0, y, CW, profiles::switch_h(v.profiles.size())));
    }
}

// Big DPI number with its unit, as the head of an editor panel.
void dpi_number(Frame& f, float x, float y, std::optional<uint32_t> dpi_) {
    constexpr std::string_view UNIT = "DPI";
    if (!dpi_) {
        skeleton(f.g, Rect::new_(x, y + 8.0f, 96.0f, 22.0f));
        return;
    }
    const std::string value = std::to_string(*dpi_);
    f.g.text(value, Rect::new_(x, y, 200.0f, 36.0f), Size::Hero, Weight::Medium, Align::Left, th().text);
    const float unit_x = x + text_w(value, Size::Hero) + 6.0f;
    f.g.text(UNIT, Rect::new_(unit_x, y + 14.0f, 60.0f, 16.0f), Size::Caption, Weight::Normal, Align::Left, th().muted);
}

// Slider with its scale underneath: `labels` spread evenly from end to end.
void dpi_slider(Frame& f, Act act_, Rect r, size_t index, size_t steps, std::span<const uint32_t> labels) {
    const float x0 = r.x + 5.0f;
    const float x1 = r.x + r.w - 5.0f;
    const float cy = r.y + 10.0f;
    const float kx = x0 + (x1 - x0) * static_cast<float>(index) / static_cast<float>(std::max<size_t>(steps - 1, 1));
    slider_mark(f.g, x0, x1, kx, cy, th().acc_fill);
    f.hits.push_back(Hit{act_, Rect::new_(r.x - 5.0f, r.y - 4.0f, r.w + 10.0f, 28.0f), kind::Slider{x0, x1, steps}});

    const float last = static_cast<float>(std::max<size_t>(labels.empty() ? 0 : labels.size() - 1, 1));
    for (size_t k = 0; k < labels.size(); k++) {
        const float x = x0 + (x1 - x0) * static_cast<float>(k) / last;
        Rect rect = Rect::new_(x - 40.0f, r.y + 26.0f, 80.0f, 16.0f);
        Align align = Align::Center;
        if (k == 0) {
            rect = Rect::new_(x - 5.0f, r.y + 26.0f, 80.0f, 16.0f);
            align = Align::Left;
        } else if (k == labels.size() - 1) {
            rect = Rect::new_(x - 75.0f, r.y + 26.0f, 80.0f, 16.0f);
            align = Align::Right;
        }
        f.g.text(std::to_string(labels[k]), rect, Size::Key, Weight::Medium, align, th().muted);
    }
}

// One DPI value for driver-based mice: big number and a slider.
void dpi_single(Frame& f, const View& v) {
    const Rect panel = Rect::new_(X0, TOP, CW, PANEL_HEAD + 116.0f);
    const Rect body = f.panel(panel, tr(T::ActiveDpi));
    dpi_number(f, body.x + PANEL_PAD, body.y + PANEL_PAD, v.basic.dpi);

    const std::vector<uint32_t>& vals = v.basic.values;
    if (vals.size() < 2) {
        return;
    }
    size_t idx = 0;
    if (v.basic.dpi) {
        const auto it = std::ranges::find_if(vals, [&](uint32_t x) { return x >= *v.basic.dpi; });
        if (it != vals.end()) {
            idx = static_cast<size_t>(it - vals.begin());
        }
    }
    const Rect track = Rect::new_(body.x + PANEL_PAD, body.y + 62.0f, body.w - 2.0f * PANEL_PAD, 20.0f);
    const std::array<uint32_t, 2> ends = {vals[0], vals[vals.size() - 1]};
    dpi_slider(f, act::BasicDpi{}, track, idx, vals.size(), ends);
}

// DPI of a step of the sensor's table.
uint32_t protocol_dpi(size_t index) {
    return protocol::dpi_of(index);
}

// DPI stages: the list (a click makes a stage the active one, the box
// on the right keeps it in the cycle of the DPI button), and the editor
// of the active stage below.
//
//  Stages
//  Stage 1   1000  ━━──────────────────── | [x]
//  Stage 3   2400  ━━━━━━━━────────────── | [x]   active: tinted, bar on the left
//  Stage 3                                 Color ■
//  2400 DPI                          [-] [+]
//  ━━━━━━━━━━▮───────────────────────────────
//  200     2600      5000      7400     10000
void dpi(Frame& f, const View& v) {
    if (v.caps.dpi == devices::DpiUi::Single) {
        dpi_single(f, v);
        return;
    }
    constexpr float ROW = 32.0f;
    constexpr float CHECK_W = 44.0f;
    constexpr float NAME_W = 84.0f;
    constexpr float VALUE_W = 56.0f;
    constexpr float BAR_H = 4.0f;
    const Rect panel = Rect::new_(X0, TOP, CW, PANEL_HEAD + ROW * static_cast<float>(v.stages.size()));
    const Rect body = f.panel(panel, tr(T::Stages));
    f.panel_note(panel, tr(T::ColCycle));
    const uint32_t top_dpi = std::max<uint32_t>(protocol_dpi(v.steps > 0 ? v.steps - 1 : 0), 1);

    for (size_t i = 0; i < v.stages.size(); i++) {
        const StageView& s = v.stages[i];
        const float y = body.y + static_cast<float>(i) * ROW;
        const bool active = i == v.active;
        const Rect row = Rect::new_(body.x, y, body.w - CHECK_W, ROW);
        // A stage out of the cycle is switched on first; it cannot be active.
        const Act act_ = s.enabled ? Act{act::Activate{i}} : Act{act::Toggle{i}};
        const bool hot = !active && f.button(act_, row);
        if (active) {
            f.g.fill(Rect::new_(body.x + 1.0f, y, body.w - 2.0f, ROW), 0.0f, th().acc_soft);
            f.g.fill(Rect::new_(body.x, y, 2.0f, ROW), 0.0f, th().acc_fill);
        } else if (hot) {
            f.g.fill(Rect::new_(body.x + 1.0f, y, row.w - 1.0f, ROW), 0.0f, th().sel);
        }
        if (i > 0) {
            f.g.fill(Rect::new_(body.x + 1.0f, y, body.w - 2.0f, 1.0f), 0.0f, th().line);
        }

        const Color ink = s.enabled ? th().text : th().line2;
        const Weight weight = active ? Weight::Semibold : Weight::Normal;
        const std::string name = fill(tr(T::StageN), {std::to_string(i + 1)});
        f.g.text(name, Rect::new_(row.x + PANEL_PAD, y, NAME_W, ROW), Size::Body, weight, Align::Left, ink);
        const float value_x = row.x + PANEL_PAD + NAME_W;
        f.g.text(std::to_string(s.dpi), Rect::new_(value_x, y, VALUE_W, ROW), Size::Value, Weight::Semibold, Align::Left, ink);

        // The value against the sensor's top DPI.
        const Rect bar = Rect::new_(value_x + VALUE_W + 8.0f, y + (ROW - BAR_H) / 2.0f,
                                    row.x + row.w - PANEL_PAD - (value_x + VALUE_W + 8.0f), BAR_H);
        const Color bar_c = active ? th().acc_fill : s.enabled ? th().line2 : th().line;
        f.g.fill(bar, 0.0f, th().track);
        f.g.fill(Rect::new_(bar.x, bar.y, bar.w * static_cast<float>(s.dpi) / static_cast<float>(top_dpi), BAR_H), 0.0f, bar_c);

        // In the cycle or not; the active stage always is.
        const float cell_x = body.x + body.w - CHECK_W;
        f.g.fill(Rect::new_(cell_x, y, 1.0f, ROW), 0.0f, th().line);
        const std::optional<Act> toggle_act = active ? std::nullopt : std::optional<Act>(act::Toggle{i});
        f.toggle(toggle_act, cell_x + (CHECK_W - 14.0f) / 2.0f, y + (ROW - 22.0f) / 2.0f, s.enabled);
    }

    if (v.active >= v.stages.size()) {
        return;
    }
    const StageView& s = v.stages[v.active];
    const Rect editor = Rect::new_(X0, panel.y + panel.h + PANEL_GAP, CW, PANEL_HEAD + 124.0f);
    const Rect body2 = f.panel(editor, fill(tr(T::StageN), {std::to_string(v.active + 1)}));

    // Indicator color of the stage; a click steps through the palette.
    constexpr float SWATCH = 16.0f;
    const float sx = editor.x + editor.w - PANEL_PAD - SWATCH;
    const float sy = editor.y + (PANEL_HEAD - SWATCH) / 2.0f;
    const bool hot = f.button(act::DpiColor{v.active}, Rect::new_(sx - 4.0f, sy - 4.0f, SWATCH + 8.0f, SWATCH + 8.0f));
    f.g.fill(Rect::new_(sx, sy, SWATCH, SWATCH), 0.0f, Color::rgb(at(v.dpi_colors, v.active)));
    f.g.stroke(Rect::new_(sx, sy, SWATCH, SWATCH), 0.0f, 1.0f, hot ? th().text : th().line2);
    const Rect caption = Rect::new_(editor.x + editor.w / 2.0f, editor.y, editor.w / 2.0f - PANEL_PAD - SWATCH - 10.0f, PANEL_HEAD - 1.0f);
    f.g.text(tr(T::ColorCaption), caption, Size::Caption, Weight::Normal, Align::Right, th().muted);

    dpi_number(f, body2.x + PANEL_PAD, body2.y + PANEL_PAD, s.dpi);
    // One step down or up, for values the slider is too coarse for.
    constexpr float STEP_W = 28.0f;
    const float right = body2.x + body2.w - PANEL_PAD;
    const float by = body2.y + PANEL_PAD + 4.0f;
    f.push_button(act::StageNudge{-1}, Rect::new_(right - 2.0f * STEP_W - 6.0f, by, STEP_W, 28.0f), "−", false);
    f.push_button(act::StageNudge{1}, Rect::new_(right - STEP_W, by, STEP_W, 28.0f), "+", false);

    const size_t last = v.steps > 0 ? v.steps - 1 : 0;
    std::vector<uint32_t> labels;
    for (size_t k = 0; k <= 4; k++) {
        labels.push_back(protocol_dpi(last * k / 4));
    }
    const Rect track = Rect::new_(body2.x + PANEL_PAD, body2.y + 66.0f, body2.w - 2.0f * PANEL_PAD, 20.0f);
    dpi_slider(f, act::Slider{v.active}, track, s.index, v.steps, labels);
}

// Performance: one panel of setting rows. Polling rate for every
// mouse that can set it; debounce, lift-off distance and the sleep
// timer for those that have them.
void performance(Frame& f, const View& v) {
    constexpr float TWO_LINE_H = 42.0f;
    constexpr float NARROW_CELL = 60.0f;
    // Under the rate segments: what Raw Input measures right now.
    constexpr float MEASURED_H = 8.0f + 18.0f;
    const float x = X0;
    const float w = CW;

    const SettingRow polling{tr(T::PollingRate), tr(T::PollingHelp), TWO_LINE_H + MEASURED_H};
    const SettingRow debounce{tr(T::Debounce), tr(T::DebounceHelp), SEGMENT_H};
    const SettingRow lift_off{tr(T::LiftOff), "", SEGMENT_H};
    const std::string minutes = fill(tr(T::Minutes), {""});
    const SettingRow sleep{tr(T::SleepAfter), util::trim(minutes), SEGMENT_H};

    const float extras = v.caps.extras ? debounce.height(w) + lift_off.height(w) + sleep.height(w) : 0.0f;
    f.card(Rect::new_(x, TOP, w, polling.height(w) + extras));

    // Rates: the Lionel family's four, else what the mouse reported.
    float y = TOP;
    Rect c = f.row(x, y, w, polling, RowPlace::First);
    std::vector<Segment> rates;
    if (v.caps.extras) {
        for (size_t i = 0; i < RATES.size(); i++) {
            const uint32_t rate = RATES[i];
            rates.push_back(Segment{act::Polling{i}, hz(rate), std::to_string(1000 / rate) + " ms", v.polling == i, Label::Value});
        }
    } else {
        for (const uint32_t rate : v.basic.rates) {
            char buf[32];
            std::snprintf(buf, sizeof buf, "%.1f ms", static_cast<double>(1000.0f / static_cast<float>(rate)));
            const std::string ms = replace(buf, ".0 ", " ");
            rates.push_back(Segment{act::BasicRate{rate}, hz(rate), ms, v.basic.rate == rate, Label::Value});
        }
    }
    f.segments(Rect::new_(c.x, c.y, c.w, TWO_LINE_H), rates);
    const std::string line = fill(tr(T::MeasuredValue), {measured(v)});
    f.g.text(line, Rect::new_(c.x, c.y + TWO_LINE_H + 8.0f, c.w, 18.0f), Size::Caption, Weight::Semibold, Align::Left, th().text);
    y += polling.height(w);
    if (!v.caps.extras) {
        return;
    }

    c = f.row(x, y, w, debounce, RowPlace::Next);
    std::vector<Segment> items;
    for (size_t i = 0; i < store::DEBOUNCE_CHOICES.size(); i++) {
        const uint8_t ms = store::DEBOUNCE_CHOICES[i];
        items.push_back(Segment::new_(act::Debounce{i}, std::to_string(ms) + " ms", v.debounce == ms));
    }
    f.segments(c, items);
    y += debounce.height(w);

    c = f.row(x, y, w, lift_off, RowPlace::Next);
    items.clear();
    for (const protocol::Lod lod : {protocol::Lod::Mm1, protocol::Lod::Mm2}) {
        items.push_back(Segment::new_(act::Lod{lod}, std::to_string(static_cast<uint8_t>(lod)) + " mm", v.lod == lod));
    }
    f.segments(Rect::new_(c.x, c.y, NARROW_CELL * static_cast<float>(items.size()), c.h), items);
    y += lift_off.height(w);

    c = f.row(x, y, w, sleep, RowPlace::Next);
    items.clear();
    for (size_t i = 0; i < store::SLEEP_CHOICES.size(); i++) {
        const uint8_t m = store::SLEEP_CHOICES[i];
        items.push_back(Segment::new_(act::Sleep{i}, std::to_string(m), v.power.sleep_min == m));
    }
    f.segments(c, items);
}

// Color swatch: a bordered square; the selected one gets a ring in the
// text color at a 2 px gap.
void swatch(Frame& f, Act act_, float cx, float cy, uint32_t color, bool selected) {
    constexpr float HALF = 11.0f;
    constexpr float GAP_ = 3.0f;
    const bool hot = f.button(act_, Rect::new_(cx - 15.0f, cy - 15.0f, 30.0f, 30.0f));
    if (selected || hot) {
        frame(f.g, cx, cy, HALF + GAP_, 1.0f, selected ? th().text : th().muted);
    }
    dot(f.g, cx, cy, HALF, Color::rgb(color));
    frame(f.g, cx, cy, HALF, 1.0f, th().line2);
}

// Lighting: one panel of setting rows. Rows an effect has no use for
// are left out, not greyed.
void lighting(Frame& f, const View& v) {
    using protocol::Direction;
    using protocol::Effect;
    constexpr size_t EFFECT_COLS = 3;
    constexpr float NARROW_CELL = 44.0f;
    constexpr float SWATCH_STEP = 34.0f;
    constexpr float SWATCH_H = 28.0f;
    constexpr float CHECK_H = 22.0f;
    const protocol::Lighting& l = v.lighting;
    const float x = X0;
    const float w = CW;
    const auto& all = protocol::effect::ALL;

    const float effect_rows = static_cast<float>(div_ceil(all.size(), EFFECT_COLS));
    const SettingRow effect{tr(T::EffectCaption), "", effect_rows * (SEGMENT_H - 1.0f) + 1.0f};
    const SettingRow brightness{tr(T::Brightness), "", SEGMENT_H};
    const SettingRow speed{tr(T::Speed), "", SEGMENT_H};
    const SettingRow direction{tr(T::DirectionCaption), "", SEGMENT_H};
    const bool multi = l.effect == Effect::Breathing;
    const SettingRow colors{tr(multi ? T::ColorsCaption : T::ColorCaption), "", SWATCH_H};
    const SettingRow dark{tr(T::DarkMoving), tr(T::LightingNote), CHECK_H};

    const bool has_colors = l.effect == Effect::Steady || l.effect == Effect::Breathing;
    const bool has_speed = protocol::effect::has_speed(l.effect);
    const std::array<std::pair<const SettingRow*, bool>, 6> shown = {{{&effect, true},
                                                                     {&brightness, true},
                                                                     {&speed, has_speed},
                                                                     {&direction, l.effect == Effect::Streaming},
                                                                     {&colors, has_colors},
                                                                     {&dark, true}}};
    float total = 0.0f;
    for (const auto& [r, on] : shown) {
        if (on) {
            total += r->height(w);
        }
    }
    f.card(Rect::new_(x, TOP, w, total));

    // Effects: a grid of segments, four to a line.
    float y = TOP;
    Rect c = f.row(x, y, w, effect, RowPlace::First);
    for (size_t first = 0; first < all.size(); first += EFFECT_COLS) {
        const size_t line = first / EFFECT_COLS;
        const size_t end = std::min(first + EFFECT_COLS, all.size());
        std::vector<Segment> items;
        for (size_t k = first; k < end; k++) {
            items.push_back(Segment::named(act::Effect{k}, std::string(tr(EFFECT_NAMES[k])), l.effect == all[k]));
        }
        // A short last line keeps the cell width of the full ones.
        const float cell_w = c.w / static_cast<float>(EFFECT_COLS);
        const Rect r = Rect::new_(c.x, c.y + static_cast<float>(line) * (SEGMENT_H - 1.0f), cell_w * static_cast<float>(items.size()), SEGMENT_H);
        f.segments(r, items);
    }
    y += effect.height(w);

    c = f.row(x, y, w, brightness, RowPlace::Next);
    std::vector<Segment> items;
    for (uint8_t b = 1; b <= protocol::BRIGHTNESS_MAX; b++) {
        items.push_back(Segment::new_(act::Brightness{b}, std::to_string(b), l.brightness == b));
    }
    f.segments(Rect::new_(c.x, c.y, NARROW_CELL * static_cast<float>(items.size()), c.h), items);
    y += brightness.height(w);

    if (has_speed) {
        c = f.row(x, y, w, speed, RowPlace::Next);
        items.clear();
        for (uint8_t sp = 1; sp <= protocol::SPEED_MAX; sp++) {
            items.push_back(Segment::new_(act::Speed{sp}, std::to_string(sp), l.speed == sp));
        }
        f.segments(Rect::new_(c.x, c.y, NARROW_CELL * static_cast<float>(items.size()), c.h), items);
        y += speed.height(w);
    }

    if (l.effect == Effect::Streaming) {
        struct Dir {
            Direction d;
            std::string_view arrow;
            T name;
        };
        constexpr std::array<Dir, 2> DIRS = {{{Direction::Forward, "→", T::DirForward}, {Direction::Reverse, "←", T::DirReverse}}};
        c = f.row(x, y, w, direction, RowPlace::Next);
        items.clear();
        for (const Dir& d : DIRS) {
            items.push_back(Segment::named(act::Direction{d.d}, std::string(d.arrow) + " " + std::string(tr(d.name)), l.direction == d.d));
        }
        f.segments(Rect::new_(c.x, c.y, c.w / 2.0f, c.h), items);
        y += direction.height(w);
    }

    // Colors: one for steady, several for breathing.
    if (has_colors) {
        c = f.row(x, y, w, colors, RowPlace::Next);
        for (size_t i = 0; i < PALETTE.size(); i++) {
            const uint32_t color = PALETTE[i];
            const float cx = c.x + SWATCH_H / 2.0f + static_cast<float>(i) * SWATCH_STEP;
            const bool in_breathing = std::ranges::find(l.breathing, color) != l.breathing.end();
            const Act act_ = multi ? Act{act::Breath{i}} : Act{act::Steady{i}};
            const bool sel = multi ? in_breathing : l.steady == color;
            swatch(f, act_, cx, c.y + SWATCH_H / 2.0f, color, sel);
        }
        y += colors.height(w);
    }

    // Lights off while moving, with the wake-up note as its description.
    c = f.row(x, y, w, dark, RowPlace::Next);
    f.toggle(act::DarkMoving{}, c.x, c.y, v.power.dark_while_moving);
}

// Statistics: the period, six numbers in two strips, the battery chart.
void stats(Frame& f, const View& v) {
    constexpr float PERIOD_CELL = 104.0f;
    constexpr float STRIP_H = 74.0f;
    constexpr size_t STRIP_CELLS = 3;
    std::vector<Segment> periods;
    for (size_t i = 0; i < PERIODS.size(); i++) {
        periods.push_back(Segment::named(act::Period{i}, std::string(tr(PERIODS[i])), v.period == i));
    }
    f.segments(Rect::new_(X0, TOP, PERIOD_CELL * static_cast<float>(periods.size()), SEGMENT_H), periods);

    // "36 m" is a number and its unit; counts have none.
    float y = TOP + SEGMENT_H + PANEL_GAP;
    for (size_t first = 0; first < v.tiles.size(); first += STRIP_CELLS) {
        std::vector<Stat> cells;
        for (size_t k = first; k < std::min(first + STRIP_CELLS, v.tiles.size()); k++) {
            const auto& [label, value] = v.tiles[k];
            auto [number, unit] = split_unit(value);
            cells.push_back(Stat{label, std::move(number), unit, std::string(), std::nullopt});
        }
        stat_strip(f, Rect::new_(X0, y, CW, STRIP_H), cells, Corners::Plain);
        // The strips share the hairline between them.
        y += STRIP_H - 1.0f;
    }

    // The chart follows the selected period.
    constexpr std::array<T, 3> CHART_TITLES = {T::ChartToday, T::ChartTitle, T::ChartAll};
    const T title_ = CHART_TITLES[std::min(v.period, PERIODS.size() - 1)];
    const Rect card = Rect::new_(X0, y + 1.0f + PANEL_GAP, CW, PAGE_H - (y + 1.0f + PANEL_GAP) - 12.0f);
    const Rect body = f.panel(card, tr(title_));
    // History shorter than the period: the axis starts at the first sample.
    if (v.chart_since) {
        f.panel_note(card, fill(tr(T::ChartSince), {*v.chart_since}));
    }

    const Rect plot = Rect::new_(body.x + PANEL_PAD, body.y + PANEL_PAD + 4.0f, body.w - 2.0f * PANEL_PAD - 44.0f,
                                 body.h - 2.0f * PANEL_PAD - 26.0f);
    if (v.chart.size() < 2) {
        const std::string_view msg = tr(T::ChartEmpty);
        f.g.text(msg, plot, Size::Body, Weight::Normal, Align::Center, th().subtle);
        return;
    }

    constexpr std::array<std::pair<float, std::string_view>, 3> GRID = {{{100.0f, "100 %"}, {50.0f, "50 %"}, {0.0f, "0 %"}}};
    for (const auto& [pct, label] : GRID) {
        const float gy = plot.y + plot.h * (1.0f - pct / 100.0f);
        f.g.line(plot.x, gy, plot.x + plot.w, gy, 1.0f, th().border);
        const Rect r = Rect::new_(plot.x + plot.w + 6.0f, gy - 8.0f, 40.0f, 16.0f);
        f.g.text(label, r, Size::Caption, Weight::Normal, Align::Left, th().subtle);
    }

    // Time axis: a tick and a label per day (hours for "today").
    constexpr float LABEL_W = 60.0f;
    for (const auto& [t, label] : v.chart_ticks) {
        const float x = plot.x + t * plot.w;
        f.g.line(x, plot.y + plot.h, x, plot.y + plot.h + 4.0f, 1.0f, th().border);
        const float lx = std::clamp(x - LABEL_W / 2.0f, plot.x - 8.0f, plot.x + plot.w + 8.0f - LABEL_W);
        const Rect r = Rect::new_(lx, plot.y + plot.h + 6.0f, LABEL_W, 16.0f);
        f.g.text(label, r, Size::Caption, Weight::Normal, Align::Center, th().subtle);
    }

    std::vector<std::pair<float, float>> pts;
    for (const auto& [t, pct] : v.chart) {
        pts.push_back({plot.x + t * plot.w, plot.y + plot.h * (1.0f - pct / 100.0f)});
    }
    f.g.polyline(pts, 1.5f, th().acc_fill);
}

// Width of the language select and of a column of its list.
constexpr float LANG_SELECT_W = 190.0f;

// "System" and the languages by their own names, in the order of `Act::Lang`.
std::vector<std::string_view> lang_names() {
    std::vector<std::string_view> names = {tr(T::FollowSystem)};
    for (const i18n::Lang l : i18n::LANG_ALL) {
        names.push_back(i18n::native(l));
    }
    return names;
}

// A select box: the chosen value and a chevron; a press opens its list.
void select_box(Frame& f, Act act_, Rect r, std::string_view label, bool open) {
    const bool hot = f.button(act_, r);
    f.g.fill(r, 0.0f, th().input);
    f.g.stroke(r, 0.0f, 1.0f, hot || open ? th().acc : th().line2);
    f.g.text(label, Rect::new_(r.x + 10.0f, r.y, r.w - 40.0f, r.h), Size::Body, Weight::Normal, Align::Left, th().text);
    glyph(f.g, Glyph::ChevronDown, r.x + r.w - 15.0f, r.y + r.h / 2.0f, th().muted);
}

// The open language list: two columns over the page, above the select
// when there is no room below. A press anywhere else closes it.
void lang_list(Frame& f, const View& v, Rect select) {
    constexpr float ROW = 26.0f;
    constexpr size_t COLS = 2;
    const std::vector<std::string_view> names = lang_names();
    const size_t rows = div_ceil(names.size(), COLS);
    const float w = static_cast<float>(COLS) * LANG_SELECT_W;
    const float h = static_cast<float>(rows) * ROW + 2.0f;
    const float below = select.y + select.h + 2.0f;
    const float y = below + h <= PAGE_H ? below : select.y - h - 2.0f;
    const Rect list = Rect::new_(select.x, y, w, h);

    // Under the list: the whole window closes it.
    f.button(act::LangMenu{}, Rect::new_(0.0f, TITLE_H, WIDTH, HEIGHT - TITLE_H));
    f.g.fill(list, 0.0f, th().panel);
    f.g.stroke(list, 0.0f, 1.0f, th().line2);
    for (size_t i = 0; i < names.size(); i++) {
        // Down the first column, then the second.
        const size_t col = i / rows;
        const size_t row = i % rows;
        const Rect r = Rect::new_(list.x + 1.0f + static_cast<float>(col) * LANG_SELECT_W, list.y + 1.0f + static_cast<float>(row) * ROW,
                                  LANG_SELECT_W - 2.0f, ROW);
        const bool hot = f.button(act::Lang{i}, r);
        const bool selected = v.lang_pick == i;
        if (selected) {
            f.g.fill(r, 0.0f, th().acc_soft);
            f.g.fill(Rect::new_(r.x, r.y, 2.0f, r.h), 0.0f, th().acc_fill);
        } else if (hot) {
            f.g.fill(r, 0.0f, th().sel);
        }
        const Weight weight = selected ? Weight::Semibold : Weight::Normal;
        f.g.text(names[i], Rect::new_(r.x + 12.0f, r.y, r.w - 16.0f, r.h), Size::Body, weight, Align::Left, th().text);
    }
}

// Settings › General: one panel of setting rows (install, start at
// sign-in, update check), then where the app lives while its window is
// closed and where its data is.
void settings(Frame& f, const View& v) {
    constexpr float BTN_H = 28.0f;
    constexpr float BTN_W = 150.0f;
    constexpr float CHECK_H = 22.0f;
    constexpr float ERROR_H = 22.0f;
    const float x = X0;
    const float w = CW;

    const std::string_view title_ = v.installed ? tr(T::Installed) : tr(T::NotInstalled);
    const std::string desc = v.installed ? v.install_dir : fill(tr(T::InstallDesc), {v.install_dir});
    const float error_h = v.error.empty() ? 0.0f : ERROR_H;
    const SettingRow install{title_, desc, BTN_H + error_h};
    // Autostart only points at the installed copy: disabled, and why.
    const std::string auto_desc = v.installed ? std::string(tr(T::AutostartDesc))
                                              : std::string(tr(T::AutostartDesc)) + " " + std::string(tr(T::AutostartLater));
    const SettingRow autostart{tr(T::Autostart), auto_desc, CHECK_H};
    const SettingRow update{tr(T::UpdateAuto), tr(T::UpdateAutoDesc), CHECK_H};
    const SettingRow language{tr(T::Language), "", BTN_H};

    const Rect panel = Rect::new_(x, BODY, w, install.height(w) + autostart.height(w) + update.height(w) + language.height(w));
    f.card(panel);

    float y = BODY;
    Rect c = f.row(x, y, w, install, RowPlace::First);
    const Rect btn = Rect::new_(c.x, c.y, BTN_W, BTN_H);
    if (v.installed) {
        f.push_button(act::Uninstall{}, btn, tr(T::Uninstall), false);
    } else {
        f.push_button(act::Install{}, btn, tr(T::Install), true);
    }
    if (!v.error.empty()) {
        f.g.text(v.error, Rect::new_(c.x + BTN_W + 12.0f, c.y, c.w - BTN_W - 12.0f, BTN_H), Size::Caption, Weight::Normal, Align::Left, th().bad);
    }
    y += install.height(w);

    c = f.row(x, y, w, autostart, RowPlace::Next);
    f.toggle(v.installed ? std::optional<Act>(act::Autostart{}) : std::nullopt, c.x, c.y, v.autostart);
    y += autostart.height(w);

    c = f.row(x, y, w, update, RowPlace::Next);
    // An attached edition has its own release channel: no checks to switch.
    const bool free = !edition::updates_off();
    f.toggle(free ? std::optional<Act>(act::UpdateAuto{}) : std::nullopt, c.x, c.y, free && v.update.auto_);
    y += update.height(w);

    // Language: a select with the languages by their own names.
    c = f.row(x, y, w, language, RowPlace::Next);
    const Rect select = Rect::new_(c.x, c.y, LANG_SELECT_W, BTN_H);
    select_box(f, act::LangMenu{}, select, at(lang_names(), std::min(v.lang_pick, i18n::LANG_ALL.size())), v.lang_menu);

    // Tray behaviour and where data lives.
    const Rect note = Rect::new_(x, panel.y + panel.h + PANEL_GAP, w, 76.0f);
    f.card(note);
    const Rect tray = Rect::new_(note.x + PANEL_PAD, note.y + PANEL_PAD, note.w - 2.0f * PANEL_PAD, 34.0f);
    f.g.text(tr(T::AboutTray), tray, Size::Caption, Weight::Normal, Align::Wrap, th().muted);
    const Rect data = Rect::new_(note.x + PANEL_PAD, note.y + 50.0f, note.w - 2.0f * PANEL_PAD, 18.0f);
    f.g.text(fill(tr(T::DataDir), {v.data_dir}), data, Size::Caption, Weight::Normal, Align::Left, th().muted);

    // Drawn last: the open list lies over the rest of the page.
    if (v.lang_menu) {
        lang_list(f, v, select);
    }
}

void setup_dialog(Frame& f, const View& v) {
    f.g.fill(Rect::new_(0.0f, 0.0f, WIDTH, HEIGHT), 0.0f, th().scrim);

    const Rect d = Rect::new_((WIDTH - 460.0f) / 2.0f, (HEIGHT - 290.0f) / 2.0f, 460.0f, 290.0f);
    f.g.fill(d, RADIUS, th().card_hi);
    f.g.stroke(d, RADIUS, 1.0f, th().border);

    const Rect inner = d.inset(24.0f);
    f.g.text(tr(T::SetupTitle), Rect::new_(inner.x, inner.y, inner.w, 28.0f), Size::Subtitle, Weight::Bold, Align::Left, th().text);
    const std::string text = fill(tr(T::SetupText), {v.install_dir});
    f.g.text(text, Rect::new_(inner.x, inner.y + 38.0f, inner.w, 64.0f), Size::Body, Weight::Normal, Align::Wrap, th().muted);

    const float ty = inner.y + 118.0f;
    f.toggle(act::SetupAutostart{}, inner.x, ty, v.setup_autostart);
    const Rect label = Rect::new_(inner.x + 52.0f, ty - 6.0f, inner.w - 52.0f, 34.0f);
    f.g.text(tr(T::SetupAutostart), label, Size::Body, Weight::Normal, Align::Left, th().text);

    const float by = d.y + d.h - 24.0f - 36.0f;
    f.push_button(act::SetupSkip{}, Rect::new_(d.x + d.w - 24.0f - 128.0f - 10.0f - 120.0f, by, 120.0f, 36.0f), tr(T::JustRun), false);
    f.push_button(act::SetupInstall{}, Rect::new_(d.x + d.w - 24.0f - 128.0f, by, 128.0f, 36.0f), tr(T::Install), true);
}

// The last run ended badly: what the log is for, and a button that
// shows it. Nothing leaves the computer on its own.
void crash_dialog(Frame& f) {
    constexpr float W = 460.0f;
    constexpr float H = 250.0f;
    constexpr float COPY_W = 180.0f;
    constexpr float CLOSE_W = 110.0f;
    f.g.fill(Rect::new_(0.0f, 0.0f, WIDTH, HEIGHT), 0.0f, th().scrim);
    const Rect d = Rect::new_((WIDTH - W) / 2.0f, (HEIGHT - H) / 2.0f, W, H);
    f.g.fill(d, RADIUS, th().card_hi);
    f.g.stroke(d, RADIUS, 1.0f, th().border);

    const Rect inner = d.inset(24.0f);
    f.g.text(tr(T::CrashTitle), Rect::new_(inner.x, inner.y, inner.w, 28.0f), Size::Subtitle, Weight::Bold, Align::Left, th().text);
    const Rect text = Rect::new_(inner.x, inner.y + 38.0f, inner.w, 104.0f);
    f.g.text(tr(T::CrashText), text, Size::Body, Weight::Normal, Align::Wrap, th().muted);

    const float by = d.y + d.h - 24.0f - 36.0f;
    const float right = d.x + d.w - 24.0f;
    f.push_button(act::CloseDialog{}, Rect::new_(right - COPY_W - 10.0f - CLOSE_W, by, CLOSE_W, 36.0f), tr(T::Close), false);
    f.push_button(act::ShowLog{}, Rect::new_(right - COPY_W, by, COPY_W, 36.0f), tr(T::ShowLog), true);
}

// Settings › About: logo, name and version, copyright, license,
// project links, update check, and the way to report a mouse.
void about_page(Frame& f, const View& v) {
    constexpr float H = 296.0f;
    constexpr float LOGO = 32.0f;
    const float top = pro::backup_panel(f, BODY) + PANEL_GAP;
    const Rect panel = Rect::new_(X0, top, CW, H);
    f.card(panel);
    const Rect inner = panel.inset(16.0f);

    logo(f.g, inner.x, inner.y, LOGO);
    const std::string name = to_upper(whisker::APP_NAME);
    const float name_x = inner.x + LOGO + 12.0f;
    f.g.text(name, Rect::new_(name_x, inner.y - 2.0f, 200.0f, 22.0f), Size::Title, Weight::Semibold, Align::Left, th().text);
    const float ver_x = name_x + text_w(name, Size::Title) + 12.0f;
    f.g.text(VERSION, Rect::new_(ver_x, inner.y, 120.0f, 20.0f), Size::Value, Weight::Medium, Align::Left, th().muted);
    f.g.text(tr(T::AboutTagline), Rect::new_(name_x, inner.y + 20.0f, inner.w - LOGO - 12.0f, 18.0f), Size::Caption, Weight::Normal,
             Align::Left, th().muted);

    const float y = inner.y + 58.0f;
    f.g.text(COPYRIGHT, Rect::new_(inner.x, y, inner.w, 18.0f), Size::Caption, Weight::Normal, Align::Left, th().text);
    const std::string license = fill(tr(T::License), {LICENSE});
    f.g.text(license, Rect::new_(inner.x, y + 20.0f, inner.w, 18.0f), Size::Caption, Weight::Normal, Align::Left, th().text);

    // Links go to the web; buttons below are actions.
    constexpr std::string_view SITE = "whisker.emlynix.com";
    constexpr std::string_view REPO = "GitHub";
    const float x = text_link(f, act::OpenWeb{Web::Site}, SITE, inner.x, y + 42.0f);
    f.g.text("·", Rect::new_(x + 6.0f, y + 42.0f, 10.0f, 18.0f), Size::Caption, Weight::Normal, Align::Left, th().muted);
    text_link(f, act::OpenWeb{Web::Repo}, REPO, x + 18.0f, y + 42.0f);

    f.g.fill(Rect::new_(panel.x + 1.0f, y + 72.0f, panel.w - 2.0f, 1.0f), 0.0f, th().line);
    update::about_row(f, v.update, inner.x, y + 86.0f, inner.w);
    const Rect privacy = Rect::new_(inner.x, y + 144.0f, inner.w, 34.0f);
    f.g.text(tr(T::UpdatePrivacy), privacy, Size::Caption, Weight::Normal, Align::Wrap, th().muted);

    const std::string_view report = tr(T::HelpAddMouse);
    const float report_w = text_w(report, Size::Body) + 32.0f;
    f.push_button(act::ReportOpen{}, Rect::new_(inner.x, panel.y + panel.h - 16.0f - 28.0f, report_w, 28.0f), report, false);
}

} // namespace

float text_link(Frame& f, Act act_, std::string_view label, float x, float y) {
    const Rect r = Rect::new_(x, y, text_w(label, Size::Caption) * 1.12f + 4.0f, 18.0f);
    const bool hot = f.button(act_, r);
    const Color c = hot ? th().text : th().accent;
    f.g.text(label, r, Size::Caption, Weight::Semibold, Align::Left, c);
    if (hot) {
        f.g.fill(Rect::new_(r.x, r.y + r.h - 1.0f, r.w - 4.0f, 1.0f), 0.0f, c);
    }
    return r.x + r.w;
}

// ---- appearance ------------------------------------------------------------

namespace {

// Picker tile of a theme in its own colors: a small picture of the
// window (sidebar, three bars for text, line and accent), the name
// below. Selected: an accent border with a second outline inside.
void theme_tile(Frame& f, Act act_, Rect r, const theme::Theme& t, std::string_view name, bool selected) {
    constexpr float PREVIEW_H = 44.0f;
    constexpr float SIDE = 0.24f;
    const bool hot = f.button(act_, r);
    const Rect preview = Rect::new_(r.x, r.y, r.w, PREVIEW_H);
    f.g.fill(preview, 0.0f, t.bg);
    const float side_w = std::round(r.w * SIDE);
    f.g.fill(Rect::new_(r.x, r.y, side_w, PREVIEW_H), 0.0f, t.side);
    f.g.fill(Rect::new_(r.x + side_w, r.y, 1.0f, PREVIEW_H), 0.0f, t.line);
    const float bx = r.x + side_w + 9.0f;
    const float bw = r.w - side_w - 18.0f;
    const std::array<std::pair<Color, float>, 3> bars = {{{t.text, 0.55f}, {t.line2, 0.85f}, {t.acc_fill, 0.4f}}};
    for (size_t k = 0; k < bars.size(); k++) {
        const auto [c, part] = bars[k];
        f.g.fill(Rect::new_(bx, r.y + 10.0f + static_cast<float>(k) * 10.0f, bw * part, 4.0f), 0.0f, c);
    }

    f.g.fill(Rect::new_(r.x, r.y + PREVIEW_H, r.w, r.h - PREVIEW_H), 0.0f, th().input);
    f.g.fill(Rect::new_(r.x, r.y + PREVIEW_H, r.w, 1.0f), 0.0f, th().line);
    const Rect label = Rect::new_(r.x + 8.0f, r.y + PREVIEW_H, r.w - 16.0f, r.h - PREVIEW_H);
    const Weight weight = selected ? Weight::Semibold : Weight::Normal;
    f.g.text(name, label, Size::Caption, weight, Align::Left, th().text);

    f.g.stroke(r, 0.0f, 1.0f, selected || hot ? th().acc : th().line2);
    if (selected) {
        f.g.stroke(r.inset(1.0f), 0.0f, 1.0f, th().acc);
    }
}

// Settings › Appearance: theme tiles and the effects.
void appearance(Frame& f, const View& v) {
    constexpr float TILE_GAP = 8.0f;
    constexpr float TILE_H = 70.0f;

    // Themes: "system" first, shown in the colors it resolves to now.
    const size_t tiles = theme::THEMES.size() + 1;
    const Rect panel = Rect::new_(X0, BODY, CW, PANEL_HEAD + 2.0f * PANEL_PAD + TILE_H);
    const Rect body = f.panel(panel, tr(T::Theme));
    const float tile_w = (body.w - 2.0f * PANEL_PAD - static_cast<float>(tiles - 1) * TILE_GAP) / static_cast<float>(tiles);
    const auto tile = [&](size_t i) {
        return Rect::new_(body.x + PANEL_PAD + static_cast<float>(i) * (tile_w + TILE_GAP), body.y + PANEL_PAD, tile_w, TILE_H);
    };
    theme_tile(f, act::Theme{0}, tile(0), th(), tr(T::FollowSystem), v.theme_pick == 0);
    for (size_t i = 0; i < theme::THEMES.size(); i++) {
        const theme::Theme& t = theme::THEMES[i];
        theme_tile(f, act::Theme{i + 1}, tile(i + 1), t, t.name, v.theme_pick == i + 1);
    }

    // Effects: both on by default; everything stops while minimized.
    constexpr float CHECK_ROW = 26.0f;
    const Rect fx = Rect::new_(X0, panel.y + panel.h + PANEL_GAP, CW, PANEL_HEAD + 2.0f * PANEL_PAD + 2.0f * CHECK_ROW - 4.0f);
    const Rect fx_body = f.panel(fx, tr(T::Effects));
    f.panel_note(fx, tr(T::FxNote));
    struct Fx {
        Act act;
        T label;
        bool on;
    };
    const std::array<Fx, 2> rows = {{{act::FxMotion{}, T::FxMotion, v.fx_motion}, {act::FxTexture{}, T::FxTexture, v.fx_texture}}};
    for (size_t k = 0; k < rows.size(); k++) {
        const float y = fx_body.y + PANEL_PAD + static_cast<float>(k) * CHECK_ROW;
        f.toggle(rows[k].act, fx_body.x + PANEL_PAD, y, rows[k].on);
        const Rect label_r = Rect::new_(fx_body.x + PANEL_PAD + 24.0f, y, fx_body.w - 2.0f * PANEL_PAD - 24.0f, 22.0f);
        f.g.text(tr(rows[k].label), label_r, Size::Body, Weight::Normal, Align::Left, th().text);
    }
}

} // namespace

std::vector<Hit> draw(gfx::Gfx& g, const View& v, std::optional<Act> hot) {
    Frame f{g, hot, {}};
    f.g.clear(th().bg);
    if (v.fx_texture) {
        backdrop(f.g);
    }

    title_bar(f, v);
    if (v.tui) {
        tui::draw(f, v);
    } else {
        sidebar(f, v);
        status_bar(f, v);
        const Rect title_r = Rect::new_(X0, TITLE_Y, CW, 24.0f);
        f.g.text(to_upper(tr(title(v.page))), title_r, Size::Title, Weight::Semibold, Align::Left, th().text);
        f.g.fill(Rect::new_(X0, TITLE_Y + 24.0f + TITLE_RULE.y, TITLE_RULE.w, TITLE_RULE.h), 0.0f, th().acc_fill);
        if (nav(v.page) == Page::Overlay) {
            const float title_w = text_w(to_upper(tr(title(v.page))), Size::Title);
            pro_tag(f, X0 + title_w + 12.0f, TITLE_Y + 4.0f);
        }
        header_status(f, v);
        // Over the title row: never covers controls of the page.
        if (v.banner) {
            device::banner(f, *v.banner);
        }
        // No permission: say so where the mouse is expected.
        const bool hint_page = v.page == Page::Overview || v.page == Page::Mouse;
        if (!v.banner && hint_page && v.access == platform::Access::Denied) {
            device::access_banner(f);
        }

        switch (v.page) {
        case Page::Overview:
            overview(f, v);
            break;
        case Page::Dpi:
            dpi(f, v);
            break;
        case Page::Polling:
            performance(f, v);
            break;
        case Page::Lighting:
            lighting(f, v);
            break;
        case Page::Buttons:
        case Page::Macros:
            f.tabs(tab_labels(BUTTON_TABS), v.page);
            if (v.page == Page::Buttons) {
                buttons::buttons_page(f, v);
            } else {
                buttons::macros_page(f, v);
            }
            break;
        case Page::Stats:
            stats(f, v);
            break;
        case Page::Profiles:
            profiles::page(f, v);
            break;
        case Page::Overlay:
            if (!kit::page(f)) {
                pro::overlay_page(f);
            }
            break;
        case Page::General:
        case Page::Appearance:
        case Page::Mouse:
        case Page::About:
            f.tabs(tab_labels(SETTING_TABS), v.page);
            if (v.page == Page::General) {
                settings(f, v);
            } else if (v.page == Page::Appearance) {
                appearance(f, v);
            } else if (v.page == Page::About) {
                about_page(f, v);
            } else {
                device::device_page(f, v);
            }
            break;
        }
    }

    if (v.toast) {
        toast(f, *v.toast);
    }

    // Modal dialogs: drop hits of the page underneath. Install comes first.
    if (v.picker) {
        f.hits.clear();
        buttons::picker(f, v, *v.picker);
    }
    if (v.dialog == Dialog::Crashed) {
        f.hits.clear();
        crash_dialog(f);
    } else if (v.dialog == Dialog::AssignMacro) {
        f.hits.clear();
        buttons::assign_dialog(f, v);
    } else if (v.dialog == Dialog::Update) {
        f.hits.clear();
        update::update_dialog(f, v.update);
    } else if (v.dialog == Dialog::AppPick) {
        f.hits.clear();
        profiles::app_dialog(f, v);
    }
    if (v.ask_setup) {
        f.hits.clear();
        setup_dialog(f, v);
    } else if (v.detect) {
        f.hits.clear();
        device::detect_dialog(f, *v.detect);
    }
    // Opened from the detect dialog too: on top of it.
    if (v.report && !v.ask_setup) {
        f.hits.clear();
        report::report_dialog(f, *v.report);
    }

    focus_ring(f, v.focus);
    return std::move(f.hits);
}

} // namespace view

#ifdef WHISKER_TESTS
#include "test.hpp"

using namespace view;

namespace {

using Lines = std::pair<std::string, std::optional<std::string>>;
using RateValue = std::pair<std::string, std::string_view>;

} // namespace

TEST_CASE("battery_notes_fit_under_the_bar") {
    // The narrowest battery cell: the Overview strip with all its cells.
    const float w = CW / static_cast<float>(OVERVIEW_CELLS) - 2.0f * STAT_PAD_X;
    for (const i18n::Lang lang : i18n::LANG_ALL) {
        const std::vector<std::string> notes = i18n::with_lang(lang, [] {
            return std::vector<std::string>{std::string(tr(T::Charging)), std::string(tr(T::FullyCharged)),
                                            std::string(tr(T::EtaPending)), fill(tr(T::EtaDays), {"30"}),
                                            fill(tr(T::EtaHours), {"23"})};
        });
        for (const std::string& note : notes) {
            CHECK(wrapped_lines(note, w, Size::Caption) <= STAT_NOTE_LINES);
        }
    }
}

TEST_CASE("long_mouse_name_wraps_in_two_lines") {
    constexpr float W = 124.0f; // sidebar name width
    const auto [first, second] = name_lines("Logitech Marathon Mouse/Performance Plus M705", W, Size::Caption);
    CHECK_EQ(first, "Logitech Marathon");
    CHECK(second == std::optional<std::string>("Mouse/Performance Plus M705"));
    CHECK(text_w(first, Size::Caption) <= W);

    CHECK(name_lines("White Shark Lionel", W, Size::Caption) == Lines("White Shark Lionel", std::nullopt));

    // One unbreakable word: left to the "…" trimming.
    const std::string_view long_ = "Superlongmodelnamewithoutspaces";
    CHECK(name_lines(long_, W, Size::Caption) == Lines(std::string(long_), std::nullopt));
}

TEST_CASE("rate_card_keeps_the_last_measurement") {
    // Before any motion: a hint, not a loading skeleton.
    CHECK(rate_value(std::nullopt) == RateValue(std::string(), tr(T::MoveMouse)));
    CHECK(rate_value(125) == RateValue("125 Hz", tr(T::MeasuredMoving)));
}
#endif
