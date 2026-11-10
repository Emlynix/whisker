// Screens. `draw` paints the whole UI from a `View` snapshot and returns
// the clickable areas (`Hit`) of that frame; the window layer turns mouse
// input on them into `Act`s for the controller. Immediate mode: no widget
// objects, a frame is just a function of state.
//
//  +-----------+----------------------------------------+
//  | Whisker   |  Title                  [status chip]  |
//  |  mouse    |  Tab | Tab   (Buttons, Settings only)  |
//  |  nav x6   |  page content (cards)                  |
//  |           |                                        |
//  | Settings  |                                        |
//  | [status]  |            [toast · Undo]              |
//  | v0.9.0    |                                        |
//  +-----------+----------------------------------------+
//    210 px          content x = 234 .. 796
#include "view.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "devices.hpp"
#include "i18n.hpp"
#include "main.hpp"
#include "protocol.hpp"
#include "store.hpp"
#include "theme.hpp"
#include "util.hpp"
#include "view/internal.hpp"

namespace view {

using gfx::Align;
using gfx::Color;
using gfx::Rect;
using gfx::Size;
using gfx::Weight;
using i18n::fill;
using i18n::T;
using i18n::tr;

namespace {

constexpr float SIDE_W = 210.0f;
// Corner radius of inner parts (skeletons, hover areas).
constexpr float R_INNER = 4.0f;

constexpr uint8_t LOW = 20;
constexpr uint8_t MID = 50;

// Sidebar order; Settings (`General`) is pinned at the bottom.
constexpr std::array<Page, 6> NAV = {Page::Overview, Page::Dpi, Page::Polling, Page::Lighting, Page::Buttons, Page::Stats};
constexpr std::array<std::pair<Page, T>, 2> BUTTON_TABS = {{{Page::Buttons, T::PageButtons}, {Page::Macros, T::PageMacros}}};
constexpr std::array<std::pair<Page, T>, 3> SETTING_TABS = {
    {{Page::General, T::TabGeneral}, {Page::Appearance, T::PageAppearance}, {Page::Mouse, T::TabMouse}}};

// Rust `Page::title`.
T title(Page self) {
    switch (nav(self)) {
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
    default:
        return T::PageSettings;
    }
}

// The page sends settings to the mouse (offline banner, sync chip).
bool configures(Page self) {
    return self == Page::Dpi || self == Page::Polling || self == Page::Lighting || self == Page::Buttons ||
           self == Page::Macros;
}

// Leaves room under the header for a future profile switcher.
constexpr float NAV_TOP = 116.0f;
constexpr float NAV_STEP = 40.0f;

constexpr std::string_view COPYRIGHT = "© 2026 Emlynix s.r.o.";
constexpr std::string_view LICENSE = "GPL-3.0-or-later";

constexpr std::array<T, 8> EFFECT_NAMES = {
    T::EffOff, T::EffStreaming, T::EffBreathing, T::EffSteady, T::EffNeon, T::EffSnake, T::EffColorful, T::EffWave,
};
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

bool is_space(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

// Rust `str::trim_end` / `trim_start` (ASCII whitespace is enough here).
std::string_view trim_end(std::string_view s) {
    while (!s.empty() && is_space(s.back())) {
        s.remove_suffix(1);
    }
    return s;
}

std::string_view trim_start(std::string_view s) {
    while (!s.empty() && is_space(s.front())) {
        s.remove_prefix(1);
    }
    return s;
}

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

// Look of a `choice`: short ones are pill chips, taller ones tiles.
enum class Shape {
    Chip,
    Tile,
};

// Rust `Shape::TILE_MIN_H`.
constexpr float TILE_MIN_H = 44.0f;

// Rust `Shape::of`.
Shape shape_of(Rect r) {
    return r.h >= TILE_MIN_H ? Shape::Tile : Shape::Chip;
}

// Rust `Shape::radius`.
float shape_radius(Shape self, Rect r) {
    if (self == Shape::Chip) {
        return r.h / 2.0f;
    }
    return R_CTRL;
}

// "Selected" mark: a 16 px accent disc with a check, centered just inside
// a tile's top-right corner so it stays clear of centered text.
void check_badge(const gfx::Gfx& g, Rect r) {
    constexpr float R = 8.0f;
    constexpr float INSET = 6.0f;
    const float cx = r.x + r.w - INSET;
    const float cy = r.y + INSET;
    g.circle(cx, cy, R, th().accent);
    glyph(g, Glyph::Check, cx, cy, th().on_accent);
}

// Placeholder bar while a value from the mouse is still on its way.
void skeleton(const gfx::Gfx& g, Rect r) {
    g.fill(r, R_INNER, th().border);
}

// Rough text width in em: a Latin glyph is ~0.56 em, CJK ~1 em.
float ems(std::string_view text) {
    float sum = 0.0f;
    for (size_t i = 0; i < text.size();) {
        const char32_t c = utf8::next(text, i);
        sum += static_cast<uint32_t>(c) < 0x2E80 ? 0.56f : 1.0f;
    }
    return sum;
}

} // namespace

// ---- Page ------------------------------------------------------------------

Page nav(Page page) {
    switch (page) {
    case Page::Macros:
        return Page::Buttons;
    case Page::Appearance:
    case Page::Mouse:
        return Page::General;
    default:
        return page;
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
    case Page::Buttons:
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
    surface(r, th().card);
}

void Frame::surface(Rect r, Color c) const {
    if (th().dark) {
        g.fill(r, RADIUS, c);
        g.stroke(r, RADIUS, 1.0f, th().border);
        return;
    }
    constexpr Color SHADOW = Color{0x000000, 0x0f};
    g.fill(Rect::new_(r.x, r.y + 1.0f, r.w, r.h), RADIUS, SHADOW);
    g.fill(r, RADIUS, c);
}

void Frame::caption(std::string_view s, float x, float y) {
    caption_in(s, x, y, 300.0f);
}

void Frame::caption_in(std::string_view s, float x, float y, float w) {
    g.text(s, Rect::new_(x, y, w, 16.0f), Size::Label, Weight::Semibold, Align::Left, th().muted);
}

void Frame::bar(Rect r, uint8_t pct, Color c) const {
    g.fill(r, r.h / 2.0f, th().border);
    const float w = r.w * static_cast<float>(std::min<uint8_t>(pct, 100)) / 100.0f;
    if (w > 0.0f) {
        g.fill(Rect::new_(r.x, r.y, std::max(w, r.h), r.h), r.h / 2.0f, c);
    }
}

void Frame::toggle(std::optional<Act> act, float x, float y, bool on) {
    const Rect r = Rect::new_(x, y, 40.0f, 22.0f);
    const bool is_hot = act.has_value() && button(*act, r);
    const bool dim = !act.has_value();

    if (on) {
        const Color c = dim ? th().faint : is_hot ? th().accent_hover : th().accent;
        g.fill(r, 11.0f, c);
        g.circle(x + 29.0f, y + 11.0f, 7.0f, th().on_accent);
        return;
    }
    // Disabled: fainter outline and knob.
    const Color edge = dim ? th().border : th().faint;
    const Color knob = dim ? th().faint : th().muted;
    g.fill(r, 11.0f, is_hot ? th().hover : th().card);
    g.stroke(r, 11.0f, 1.5f, edge);
    g.circle(x + 11.0f, y + 11.0f, 6.0f, knob);
}

void Frame::push_button(Act act, Rect r, std::string_view label, bool primary) {
    const bool is_hot = button(act, r);
    const Rect label_r = Rect::new_(r.x + 8.0f, r.y, r.w - 16.0f, r.h);
    if (primary) {
        g.fill(r, R_CTRL, is_hot ? th().accent_hover : th().accent);
        g.text(label, label_r, Size::Body, Weight::Semibold, Align::Center, th().on_accent);
        return;
    }
    g.fill(r, R_CTRL, is_hot ? th().hover : th().card);
    g.stroke(r, R_CTRL, 1.0f, th().border);
    g.text(label, label_r, Size::Body, Weight::Semibold, Align::Center, th().text);
}

void Frame::glyph_button(Act act, Rect r, std::string_view label, Glyph gl, Place place) {
    constexpr float GLYPH_W = 16.0f;
    const bool is_hot = button(act, r);
    g.fill(r, R_CTRL, is_hot ? th().hover : th().card);
    g.stroke(r, R_CTRL, 1.0f, th().border);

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
    g.stroke(r, R_CTRL, 1.0f, th().border);
    g.text(label, Rect::new_(r.x + 8.0f, r.y, r.w - 16.0f, r.h), Size::Body, Weight::Semibold, Align::Center, th().faint);
}

void Frame::tabs(std::span<const std::pair<Page, T>> items, Page current) {
    constexpr float PAD = 12.0f;
    const float y = TOP;
    g.fill(Rect::new_(X0, y + TAB_H - 1.0f, CW, 1.0f), 0.0f, th().border);

    float x = X0;
    for (const auto& [page, key] : items) {
        const std::string_view label = tr(key);
        const Rect r = Rect::new_(x, y, text_w(label, Size::Body) + 2.0f * PAD, TAB_H);
        const bool is_hot = button(act::Nav{page}, r);
        const bool sel = page == current;
        const Color color = sel || is_hot ? th().text : th().muted;
        const Weight weight = sel ? Weight::Semibold : Weight::Normal;
        g.text(label, Rect::new_(r.x, r.y, r.w, r.h - 4.0f), Size::Body, weight, Align::Center, color);
        if (sel) {
            g.fill(Rect::new_(r.x + 4.0f, r.y + r.h - 3.0f, r.w - 8.0f, 3.0f), 1.5f, th().accent);
        }
        x += r.w + 4.0f;
    }
}

void Frame::choice(Act act, Rect r, std::string_view title_, std::string_view sub, bool selected) {
    const bool is_hot = button(act, r);
    const Shape shape = shape_of(r);
    const float radius = shape_radius(shape, r);
    const Color bg = selected ? th().accent_soft : is_hot ? th().hover : th().card;
    g.fill(r, radius, th().card);
    g.fill(r, radius, bg);
    const float bw = selected ? 2.0f : 1.0f;
    const Color bc = selected ? th().accent : th().border;
    g.stroke(r, radius, bw, bc);
    if (selected && shape == Shape::Tile) {
        check_badge(g, r);
    }

    const Color color = selected ? th().text : th().muted;
    const float x = r.x + 6.0f;
    const float w = r.w - 12.0f;
    if (sub.empty()) {
        g.text(title_, Rect::new_(x, r.y, w, r.h), Size::Body, Weight::Semibold, Align::Center, color);
        return;
    }
    // Compact tiles (< 56 px) keep body type so the two lines don't touch.
    const bool compact = r.h < 56.0f;
    const Size title_size = compact ? Size::Body : Size::Large;
    const float pad = compact ? 3.0f : 6.0f;
    const Rect top = Rect::new_(x, r.y + pad, w, r.h / 2.0f - pad + 2.0f);
    const Rect bottom = Rect::new_(x, r.y + r.h / 2.0f + 2.0f, w, r.h / 2.0f - pad - 2.0f);
    g.text(title_, top, title_size, Weight::Semibold, Align::Center, color);
    g.text(sub, bottom, Size::Caption, Weight::Normal, Align::Center, th().subtle);
}

// ---- shared helpers ----------------------------------------------------------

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
    return ems(text) * gfx::size::px(size);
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

// ---- icons (24-unit drawings on a 20 px grid at x, y) ------------------------

namespace {

constexpr float ICON_PX = 20.0f;
constexpr float ICON_SCALE = ICON_PX / 24.0f;
constexpr float ICON_STROKE = 1.5f;

} // namespace

void icon(const gfx::Gfx& g, Page page, float x, float y, Color c) {
    const float s = ICON_SCALE;
    const auto p = [&](float a, float b) { return std::pair{x + a * s, y + b * s}; };
    const float w = ICON_STROKE;

    switch (page) {
    case Page::Overview: {
        constexpr std::array<std::pair<float, float>, 4> cells = {{{4.0f, 4.0f}, {13.0f, 4.0f}, {4.0f, 13.0f}, {13.0f, 13.0f}}};
        for (const auto& [a, b] : cells) {
            const auto [px, py] = p(a, b);
            g.stroke(Rect::new_(px, py, 7.0f * s, 7.0f * s), 1.0f, w, c);
        }
        return;
    }
    case Page::Dpi: {
        const auto [cx, cy] = p(12.0f, 12.0f);
        g.ring(cx, cy, 4.0f * s, w, c);
        constexpr std::array<std::array<float, 4>, 4> ticks = {{
            {12.0f, 2.0f, 12.0f, 6.0f},
            {12.0f, 18.0f, 12.0f, 22.0f},
            {2.0f, 12.0f, 6.0f, 12.0f},
            {18.0f, 12.0f, 22.0f, 12.0f},
        }};
        for (const auto& [a, b, d, e] : ticks) {
            const auto [x0, y0] = p(a, b);
            const auto [x1, y1] = p(d, e);
            g.line(x0, y0, x1, y1, w, c);
        }
        return;
    }
    case Page::Polling: {
        constexpr std::array<std::pair<float, float>, 6> wave = {
            {{2.0f, 12.0f}, {7.0f, 12.0f}, {9.0f, 6.0f}, {13.0f, 18.0f}, {15.0f, 12.0f}, {22.0f, 12.0f}}};
        std::vector<std::pair<float, float>> pts;
        for (const auto& [a, b] : wave) {
            pts.push_back(p(a, b));
        }
        g.polyline(pts, w, c);
        return;
    }
    case Page::Lighting: {
        // Sun: lighting.
        const auto [cx, cy] = p(12.0f, 12.0f);
        g.ring(cx, cy, 4.5f * s, w, c);
        for (int k = 0; k < 8; k++) {
            // Rust `std::f32::consts::FRAC_PI_4`.
            const float a = static_cast<float>(k) * (std::numbers::pi_v<float> / 4.0f);
            const float x0 = cx + std::cos(a) * 7.5f * s;
            const float y0 = cy + std::sin(a) * 7.5f * s;
            const float x1 = cx + std::cos(a) * 10.0f * s;
            const float y1 = cy + std::sin(a) * 10.0f * s;
            g.line(x0, y0, x1, y1, w, c);
        }
        return;
    }
    case Page::Buttons: {
        // Mouse outline: buttons.
        const auto [x0, y0] = p(7.0f, 3.0f);
        g.stroke(Rect::new_(x0, y0, 10.0f * s, 18.0f * s), 5.0f * s, w, c);
        const auto [lx, ly0] = p(12.0f, 4.0f);
        const float ly1 = p(12.0f, 10.0f).second;
        g.line(lx, ly0, lx, ly1, w, c);
        return;
    }
    case Page::Stats: {
        constexpr std::array<std::pair<float, float>, 3> bars = {{{5.0f, 11.0f}, {12.0f, 5.0f}, {19.0f, 14.0f}}};
        for (const auto& [a, top] : bars) {
            const auto [x0, y0] = p(a, top);
            const float y1 = p(a, 20.0f).second;
            g.line(x0, y0, x0, y1, w + 0.5f, c);
        }
        return;
    }
    default: {
        // Two sliders: a track broken around its knob.
        constexpr float KNOB = 3.0f;
        constexpr std::array<std::pair<float, float>, 2> sliders = {{{7.0f, 16.0f}, {17.0f, 8.0f}}};
        for (const auto& [b, knob] : sliders) {
            const auto [x0, y0] = p(3.0f, b);
            const float x1 = p(21.0f, b).first;
            const auto [kx, ky] = p(knob, b);
            const float gap = (KNOB + 1.5f) * s;
            g.line(x0, y0, kx - gap, y0, w, c);
            g.line(kx + gap, y0, x1, y0, w, c);
            g.ring(kx, ky, KNOB * s, w, c);
        }
        return;
    }
    }
}

namespace {

// Circled "i" (About), on the same 20 px grid as `icon`.
void info_icon(const gfx::Gfx& g, float x, float y, Color c) {
    constexpr float S = ICON_SCALE;
    const float cx = x + 12.0f * S;
    const float cy = y + 12.0f * S;
    g.ring(cx, cy, 9.0f * S, ICON_STROKE, c);
    g.circle(cx, cy - 4.0f * S, 1.3f, c);
    g.line(cx, cy - 1.0f * S, cx, cy + 5.0f * S, ICON_STROKE, c);
}

} // namespace

// The app's mouse with whiskers, matching the exe icon.
void mouse_logo(const gfx::Gfx& g, float x, float y) {
    g.stroke(Rect::new_(x, y, 18.0f, 27.0f), 9.0f, 2.0f, th().accent);
    g.line(x + 9.0f, y + 1.0f, x + 9.0f, y + 10.0f, 2.0f, th().accent);

    // Pink nose on top.
    constexpr Color NOSE = Color::rgb(0xff8fa8);
    g.circle(x + 9.0f, y + 0.5f, 3.0f, NOSE);

    // Three short whiskers per side, from beside the nose, slanting up and out.
    constexpr float LEN = 6.0f;
    const float cx = x + 9.0f;
    const float wy = y + 2.5f;
    constexpr std::array<std::array<float, 3>, 3> whiskers = {{{0.0f, 0.0f, 2.6f}, {1.8f, 0.6f, 1.5f}, {3.6f, 1.4f, 0.5f}}};
    for (const float side : {-1.0f, 1.0f}) {
        for (const auto& [oy, inset, rise] : whiskers) {
            const float x0 = cx + side * (6.5f + inset);
            g.line(x0, wy + oy, x0 + side * LEN, wy + oy - rise, 1.1f, th().text);
        }
    }
}

namespace {

// ---- sidebar -------------------------------------------------------------

// Sidebar entry: a page, or About (opens its dialog).
namespace nav_ {

struct Page {
    view::Page page;
};

struct About {};

} // namespace nav_

using Nav = std::variant<nav_::Page, nav_::About>;

// Sidebar entry: icon, name; the current one gets a tint and a left bar.
void nav_item(Frame& f, Nav item, Rect r, Mark mark) {
    const nav_::Page* page = std::get_if<nav_::Page>(&item);
    const Act act = page ? Act{act::Nav{page->page}} : Act{act::About{}};
    const std::string_view label = page ? tr(title(page->page)) : tr(T::About);
    const bool sel = mark == Mark::Current;
    const bool hot = f.button(act, r);
    if (sel || hot) {
        f.g.fill(r, R_CTRL, sel ? th().accent_soft : th().hover);
    }
    if (sel) {
        f.g.fill(Rect::new_(r.x, r.y + 7.0f, 3.0f, r.h - 14.0f), 1.5f, th().accent);
    }
    const Color c = sel ? th().accent : th().muted;
    if (page) {
        icon(f.g, page->page, r.x + 10.0f, r.y + 8.0f, c);
    } else {
        info_icon(f.g, r.x + 10.0f, r.y + 8.0f, c);
    }
    const Rect text_r = Rect::new_(r.x + 42.0f, r.y, r.w - 42.0f, r.h);
    const Weight weight = sel ? Weight::Semibold : Weight::Normal;
    f.g.text(label, text_r, Size::Body, weight, Align::Left, sel ? th().text : th().muted);
}

void sidebar(Frame& f, const View& v) {
    // Same background as the title bar and page, split by a 1 px line.
    f.g.fill(Rect::new_(SIDE_W - 1.0f, 0.0f, 1.0f, HEIGHT), 0.0f, th().border);

    constexpr float BOTTOM = HEIGHT - 14.0f;
    constexpr float ITEM_H = NAV_STEP - 4.0f;

    // Logo and name open About; the mouse name opens its details.
    // Kept above the mouse name, so its focus ring leaves that line free.
    // Logo and name share one centre line, the name as tall as the logo.
    constexpr float LOGO_X = 24.0f;
    constexpr float LOGO_Y = 18.0f;
    constexpr float LOGO_H = 27.0f;
    const Rect brand = Rect::new_(14.0f, LOGO_Y - 6.0f, SIDE_W - 28.0f, LOGO_H + 12.0f);
    bool hot = f.button(act::About{}, brand);
    mouse_logo(f.g, LOGO_X, LOGO_Y);
    Color name_c = hot ? th().accent : th().text;
    const Rect title_r = Rect::new_(LOGO_X + 32.0f, LOGO_Y + LOGO_H / 2.0f - 18.0f, 140.0f, 36.0f);
    f.g.text(APP_NAME, title_r, Size::Title, Weight::Bold, Align::Left, name_c);

    // Mouse name under the logo, flush with the nav icons; a click opens
    // the "which mouse" dialog. Long names take two lines.
    constexpr float LINE_H = 16.0f;
    const float name_w = SIDE_W - LOGO_X - 20.0f;
    const auto [first, second] = name_lines(v.device_name, name_w, Size::Caption);
    const float lines = second.has_value() ? 2.0f : 1.0f;
    const Rect sub = Rect::new_(LOGO_X, LOGO_Y + LOGO_H + 14.0f, name_w, LINE_H * lines);
    const Rect pick = Rect::new_(sub.x - 6.0f, sub.y - 4.0f, sub.w + 12.0f, sub.h + 8.0f);
    hot = f.button(act::ChangeMouse{}, pick);
    if (hot) {
        f.g.fill(pick, R_INNER, th().hover);
    }
    name_c = hot ? th().text : th().subtle;
    f.g.text(first, Rect::new_(sub.x, sub.y, name_w, LINE_H), Size::Caption, Weight::Normal, Align::Left, name_c);
    if (second) {
        f.g.text(*second, Rect::new_(sub.x, sub.y + LINE_H, name_w, LINE_H), Size::Caption, Weight::Normal, Align::Left, name_c);
    }

    const std::vector<Page> pages = nav_pages(v.caps);
    for (size_t k = 0; k < pages.size(); k++) {
        const Page page = pages[k];
        const Rect r = Rect::new_(14.0f, NAV_TOP + static_cast<float>(k) * NAV_STEP, SIDE_W - 28.0f, NAV_STEP - 4.0f);
        nav_item(f, nav_::Page{page}, r, mark_of(nav(v.page) == page));
    }

    // Pinned at the bottom: Settings, then About right under it.
    const Rect about = Rect::new_(14.0f, BOTTOM - ITEM_H, SIDE_W - 28.0f, ITEM_H);
    // About opens a dialog, never a page: hover only, no current-page bar.
    nav_item(f, nav_::About{}, about, Mark::Other);
    const Rect r = Rect::new_(14.0f, about.y - NAV_STEP, SIDE_W - 28.0f, ITEM_H);
    nav_item(f, nav_::Page{Page::General}, r, mark_of(nav(v.page) == Page::General));
}

// "Connected · 55 % ●" (⚡ while charging): green, warn colour when the
// battery runs low, muted "Disconnected ●" offline.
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

// Status row under the cards: a new version on the left, connection and
// battery on the right (a click opens Settings › Mouse).
void status_bar(Frame& f, const View& v) {
    update::status_notice(f, v.update);
    if (!(v.caps.battery || v.has_battery)) {
        return;
    }
    // Text right-aligned, dot after it at the cards' edge: no width
    // estimate decides where the text ends (fonts differ per OS).
    constexpr float DOT_R = 3.5f;
    const auto [text, c] = status_text(v);
    const float right = X0 + CW;
    const float y = PAGE_H + STATUS_H / 2.0f;
    const float area_w = text_w(text, Size::Caption) + 28.0f;
    const Rect area = Rect::new_(right - area_w + 6.0f, PAGE_H + 3.0f, area_w, STATUS_H - 6.0f);
    if (f.button(act::Nav{Page::Mouse}, area)) {
        f.g.fill(area, R_INNER, th().hover);
    }
    f.g.circle(right - DOT_R, y, DOT_R, c);
    const Rect label = Rect::new_(X0 + CW / 2.0f, y - 8.0f, CW / 2.0f - 2.0f * DOT_R - 6.0f, 16.0f);
    f.g.text(text, label, Size::Caption, Weight::Normal, Align::Right, c);
}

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
    constexpr float WIDTH_ = 2.0f;
    const float d = OFFSET + WIDTH_;
    const Rect r = Rect::new_(h.rect.x - d, h.rect.y - d, h.rect.w + 2.0f * d, h.rect.h + 2.0f * d);
    f.g.stroke(r, R_CTRL + d, WIDTH_, th().accent);
}

// Right side of the title row: offline note on pages that configure the
// mouse, otherwise whether the last change reached it.
void header_status(Frame& f, const View& v) {
    constexpr float H = 28.0f;
    constexpr float MAX_W = 380.0f;
    const bool offline = configures(v.page) && !v.connected;
    std::string_view text;
    Color dot;
    uint8_t alpha = 255;
    if (offline) {
        text = tr(T::OfflineBanner);
        dot = th().warn;
    } else if (std::holds_alternative<sync::Waiting>(v.sync)) {
        text = tr(T::SyncWaiting);
        dot = th().subtle;
    } else if (const auto* saved = std::get_if<sync::Saved>(&v.sync)) {
        text = tr(T::SyncSaved);
        dot = th().good;
        alpha = saved->alpha;
    } else {
        return;
    }
    const float w = std::min(text_w(text, Size::Caption) + 52.0f, MAX_W);
    const Rect r = Rect::new_(X0 + CW - w, 22.0f, w, H);
    f.g.fill(r, H / 2.0f, Color{th().card._0, alpha});
    f.g.stroke(r, H / 2.0f, 1.0f, Color{th().border._0, alpha});
    f.g.circle(r.x + 15.0f, r.y + H / 2.0f, 4.0f, Color{dot._0, alpha});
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

// ---- pages ---------------------------------------------------------------

// Value not known yet (no answer from the mouse, no measurement).
constexpr std::string_view UNKNOWN = "—";

// Rust `format!("{hz} Hz")`.
std::string hz_text(uint32_t hz) {
    return std::to_string(hz) + " Hz";
}

// Caption, big value, note; an `UNKNOWN` value shows a skeleton bar.
void stat_card(Frame& f, Rect r, std::string_view label, std::string_view value, std::string_view note) {
    f.card(r);
    f.caption_in(label, r.x + 16.0f, r.y + 16.0f, r.w - 32.0f);
    const Rect value_r = Rect::new_(r.x + 16.0f, r.y + 34.0f, r.w - 32.0f, 36.0f);
    if (value == UNKNOWN) {
        skeleton(f.g, Rect::new_(value_r.x, value_r.y + 8.0f, 88.0f, 22.0f));
    } else {
        f.g.text(value, value_r, Size::Title, Weight::Bold, Align::Left, th().text);
    }
    f.g.text(note, Rect::new_(r.x + 16.0f, r.y + 74.0f, r.w - 32.0f, 32.0f), Size::Caption, Weight::Normal, Align::Wrap, th().muted);
}

std::string measured(const View& v) {
    return v.measured ? hz_text(*v.measured) : std::string(UNKNOWN);
}

// Measured rate card: (value, note); no value until the mouse moved.
std::pair<std::string, std::string_view> rate_value(std::optional<uint32_t> last) {
    if (last) {
        return {hz_text(*last), tr(T::MeasuredMoving)};
    }
    return {std::string(), tr(T::MoveMouse)};
}

// "POLLING RATE  125 Hz  Measured while moving", or a muted "Move the
// mouse" before the first measurement (no skeleton: nothing is loading).
void rate_card(Frame& f, Rect r, std::optional<uint32_t> last) {
    const auto [value, note] = rate_value(last);
    if (!value.empty()) {
        stat_card(f, r, tr(T::PollingRate), value, note);
        return;
    }
    f.card(r);
    f.caption_in(tr(T::PollingRate), r.x + 16.0f, r.y + 16.0f, r.w - 32.0f);
    const Rect hint = Rect::new_(r.x + 16.0f, r.y + 34.0f, r.w - 32.0f, 36.0f);
    f.g.text(note, hint, Size::Large, Weight::Normal, Align::Left, th().muted);
}

// "Name · FW 1.77", or the name alone when both don't fit `width`.
std::string device_text(std::string_view name, std::string_view fw, float width) {
    std::string full = std::string(name) + " · FW " + std::string(fw);
    if (fw.empty() || text_w(full, Size::Body) > width) {
        return std::string(name);
    }
    return full;
}

// Compact mouse line, e.g. "White Shark Lionel · FW 1.77      Details ›";
// opens Settings › Mouse.
void device_line(Frame& f, const View& v, float y) {
    constexpr float H = 40.0f;
    const Rect r = Rect::new_(X0, y, CW, H);
    const bool hot = f.button(act::Nav{Page::Mouse}, r);
    f.surface(r, hot ? th().hover : th().card);

    const std::string_view details = tr(T::Details);
    const Color link_c = hot ? th().accent_hover : th().accent;
    const float link_w = text_w(details, Size::Body) + 20.0f;
    const Rect left = Rect::new_(r.x + 18.0f, r.y, r.w - 52.0f - link_w, H);
    const std::string text = device_text(v.device_name, v.device.firmware, left.w);
    f.g.text(text, left, Size::Body, Weight::Normal, Align::Left, th().muted);
    const Rect right = Rect::new_(r.x + r.w - 34.0f - link_w, r.y, link_w, H);
    f.g.text(details, right, Size::Body, Weight::Semibold, Align::Right, link_c);
    glyph(f.g, Glyph::ChevronRight, r.x + r.w - 24.0f, r.y + H / 2.0f, link_c);
}

// Overview for a mouse without a driver: model and today's statistics.
void overview_basic(Frame& f, const View& v) {
    const Rect card = Rect::new_(X0, TOP, CW, 96.0f);
    f.card(card);
    f.caption(tr(T::DevModel), card.x + 20.0f, card.y + 20.0f);
    f.g.text(v.device_name, Rect::new_(card.x + 20.0f, card.y + 40.0f, card.w - 240.0f, 36.0f), Size::Subtitle, Weight::Bold, Align::Left, th().text);

    // Bluetooth battery, when Windows reports one.
    if (v.connected && v.has_battery) {
        const Color tint = battery_color(v);
        f.caption(tr(T::Battery), card.x + card.w - 200.0f, card.y + 20.0f);
        const Rect pct = Rect::new_(card.x + card.w - 200.0f, card.y + 36.0f, 180.0f, 30.0f);
        f.g.text(battery_text(v), pct, Size::Subtitle, Weight::Bold, Align::Left, tint);
        f.bar(Rect::new_(card.x + card.w - 200.0f, card.y + 70.0f, 180.0f, 8.0f), v.battery, tint);
    }

    const float w = (CW - GAP) / 2.0f;
    const float y = card.y + card.h + GAP;
    const std::string today = fill(tr(T::ClicksMoved), {v.today_distance});
    stat_card(f, Rect::new_(X0, y, w, 110.0f), tr(T::Today), v.today_clicks, today);
    rate_card(f, Rect::new_(X0 + w + GAP, y, w, 110.0f), v.last_rate);
    device_line(f, v, y + 110.0f + GAP);
}

// Active DPI card of the Overview: (value, note).
std::pair<std::string, std::string> dpi_value(const View& v, bool stages) {
    if (!stages) {
        const BasicView& b = v.basic;
        std::string stage_note;
        if (b.stage && b.stages) {
            stage_note = fill(tr(T::StageOf), {std::to_string(*b.stage), std::to_string(*b.stages)});
        }
        if (b.dpi) {
            return {std::to_string(*b.dpi), stage_note};
        }
        if (b.stage && b.stages) {
            return {std::to_string(*b.stage) + " / " + std::to_string(*b.stages), stage_note};
        }
        return {std::string(UNKNOWN), std::string()};
    }
    if (v.active >= v.stages.size()) {
        return {std::string(UNKNOWN), std::string()};
    }
    const auto enabled = std::count_if(v.stages.begin(), v.stages.end(), [](const StageView& s) { return s.enabled; });
    const std::string note = fill(tr(T::StageOf), {std::to_string(v.active + 1), std::to_string(enabled)});
    return {std::to_string(v.stages[v.active].dpi), note};
}

void overview(Frame& f, const View& v) {
    if (!v.caps.battery) {
        overview_basic(f, v);
        return;
    }
    const Color tint = battery_color(v);

    // Hero: battery level, bar and note, the mouse drawing on the right.
    constexpr float ART_W = 52.0f;
    constexpr float ART_H = 78.0f;
    constexpr float SIDE_PAD = 20.0f;
    const Rect card = Rect::new_(X0, TOP, CW, 118.0f);
    f.card(card);
    f.caption(tr(T::Battery), card.x + SIDE_PAD, card.y + 22.0f);
    const bool shown = v.connected && v.has_battery;
    if (shown) {
        const Rect big = Rect::new_(card.x + SIDE_PAD, card.y + 40.0f, 170.0f, 56.0f);
        f.g.text(battery_text(v), big, Size::Hero, Weight::Bold, Align::Left, tint);
    } else {
        skeleton(f.g, Rect::new_(card.x + SIDE_PAD, card.y + 52.0f, 120.0f, 34.0f));
    }
    const Rect art_r = Rect::new_(card.x + card.w - SIDE_PAD - ART_W, card.y + (card.h - ART_H) / 2.0f, ART_W, ART_H);
    art::mouse(f, art_r, art::marks::None{});

    const std::string_view note = shown ? battery_hint(v) : std::string_view(v.link);
    const float bar_w = card.w - 200.0f - 2.0f * SIDE_PAD - ART_W;
    f.bar(Rect::new_(card.x + 200.0f, card.y + 46.0f, bar_w, 10.0f), shown ? v.battery : uint8_t{0}, tint);
    f.g.text(note, Rect::new_(card.x + 200.0f, card.y + 64.0f, bar_w, 40.0f), Size::Body, Weight::Normal, Align::Wrap, th().muted);

    // No DPI card for a mouse that neither sets nor reports DPI (M705).
    const bool dpi_card = v.caps.dpi != devices::DpiUi::None || v.basic.dpi.has_value() || v.basic.stage.has_value();
    const float cards = dpi_card ? 3.0f : 2.0f;
    const float w = (CW - (cards - 1.0f) * GAP) / cards;
    const float y = TOP + 118.0f + GAP;
    const bool stages = v.caps.dpi == devices::DpiUi::Stages;
    const auto [dpi_text, dpi_note] = dpi_value(v, stages);
    float x = X0;
    if (dpi_card) {
        stat_card(f, Rect::new_(x, y, w, 110.0f), tr(T::ActiveDpi), dpi_text, dpi_note);
        x += w + GAP;
    }
    std::string hz;
    if (stages) {
        hz = hz_text(at(RATES, v.polling));
    } else {
        hz = v.basic.rate ? hz_text(*v.basic.rate) : std::string(UNKNOWN);
    }
    if (v.caps.polling) {
        // Only a real measurement is worth a line.
        const std::string rate_note = v.measured ? fill(tr(T::MeasuredValue), {hz_text(*v.measured)}) : std::string();
        stat_card(f, Rect::new_(x, y, w, 110.0f), tr(T::PollingRate), hz, rate_note);
    } else {
        // The mouse doesn't report its rate: show what Raw Input measures.
        rate_card(f, Rect::new_(x, y, w, 110.0f), v.last_rate);
    }
    const std::string today = fill(tr(T::ClicksMoved), {v.today_distance});
    stat_card(f, Rect::new_(x + w + GAP, y, w, 110.0f), tr(T::Today), v.today_clicks, today);

    // Quick DPI switch: one chip per enabled stage.
    float next_y = y + 110.0f + GAP;
    if (stages) {
        const Rect quick = Rect::new_(X0, next_y, CW, 96.0f);
        f.card(quick);
        f.caption(tr(T::QuickDpi), quick.x + 20.0f, quick.y + 16.0f);
        float cx = quick.x + 20.0f;
        for (size_t i = 0; i < v.stages.size(); i++) {
            const StageView& s = v.stages[i];
            if (!s.enabled) {
                continue;
            }
            f.choice(act::Activate{i}, Rect::new_(cx, quick.y + 40.0f, 80.0f, 38.0f), std::to_string(s.dpi), "", i == v.active);
            cx += 88.0f;
        }
        next_y += quick.h + GAP;
    }
    device_line(f, v, next_y);
}

// One DPI value for driver-based mice: big number and a slider.
void dpi_single(Frame& f, const View& v) {
    const Rect card = Rect::new_(X0, TOP, CW, 140.0f);
    f.card(card);
    f.caption(tr(T::ActiveDpi), card.x + 20.0f, card.y + 18.0f);
    if (v.basic.dpi) {
        f.g.text(std::to_string(*v.basic.dpi) + " DPI", Rect::new_(card.x + 20.0f, card.y + 36.0f, card.w - 40.0f, 44.0f), Size::Title, Weight::Bold, Align::Left, th().text);
    } else {
        skeleton(f.g, Rect::new_(card.x + 20.0f, card.y + 44.0f, 140.0f, 28.0f));
    }

    const std::vector<uint32_t>& vals = v.basic.values;
    if (vals.size() < 2) {
        return;
    }
    const float x0 = card.x + 30.0f;
    const float x1 = card.x + card.w - 30.0f;
    const float cy = card.y + 106.0f;
    size_t idx = 0;
    if (v.basic.dpi) {
        const uint32_t d = *v.basic.dpi;
        const auto it = std::find_if(vals.begin(), vals.end(), [d](uint32_t x) { return x >= d; });
        idx = it == vals.end() ? 0 : static_cast<size_t>(it - vals.begin());
    }
    const float kx = x0 + (x1 - x0) * static_cast<float>(idx) / static_cast<float>(vals.size() - 1);
    f.g.fill(Rect::new_(x0, cy - 2.0f, x1 - x0, 4.0f), 2.0f, th().border);
    f.g.fill(Rect::new_(x0, cy - 2.0f, kx - x0, 4.0f), 2.0f, th().accent);
    f.g.circle(kx, cy, 9.0f, th().card_hi);
    f.g.circle(kx, cy, 6.5f, th().accent);
    const Rect area = Rect::new_(x0 - 10.0f, cy - 16.0f, x1 - x0 + 20.0f, 32.0f);
    f.hits.push_back(Hit{act::BasicDpi{}, area, kind::Slider{x0, x1, vals.size()}});

    const Rect ends = Rect::new_(x0, cy + 10.0f, x1 - x0, 18.0f);
    f.g.text(std::to_string(vals[0]), ends, Size::Caption, Weight::Normal, Align::Left, th().subtle);
    f.g.text(std::to_string(vals[vals.size() - 1]), ends, Size::Caption, Weight::Normal, Align::Right, th().subtle);
}

void dpi(Frame& f, const View& v) {
    if (v.caps.dpi == devices::DpiUi::Single) {
        dpi_single(f, v);
        return;
    }
    constexpr float ROW = 52.0f;
    constexpr float HEAD = 34.0f;
    // Column x offsets: active radio, cycle switch, color dot, slider.
    constexpr float COL_CYCLE = 84.0f;
    constexpr float COL_COLOR = 162.0f;
    constexpr float COL_DPI = 222.0f;
    const Rect card = Rect::new_(X0, TOP, CW, HEAD + ROW * static_cast<float>(v.stages.size()) + 8.0f);
    f.card(card);

    // Column headers instead of help sentences.
    const float hy = card.y + 14.0f;
    f.caption_in(tr(T::ColActive), card.x + 16.0f, hy, COL_CYCLE - 20.0f);
    f.caption_in(tr(T::ColCycle), card.x + COL_CYCLE, hy, COL_COLOR - COL_CYCLE - 4.0f);
    f.caption_in(tr(T::ColorCaption), card.x + COL_COLOR, hy, COL_DPI - COL_COLOR - 4.0f);
    f.caption_in("DPI", card.x + COL_DPI, hy, 60.0f);

    for (size_t i = 0; i < v.stages.size(); i++) {
        const StageView& s = v.stages[i];
        const float y = card.y + HEAD + static_cast<float>(i) * ROW;
        const bool active = i == v.active;
        if (active) {
            f.g.fill(Rect::new_(card.x + 8.0f, y, card.w - 16.0f, ROW), R_CTRL, th().card_hi);
        }
        const float cy = y + ROW / 2.0f;

        // Active-stage radio; only enabled stages can be made active.
        const Rect radio = Rect::new_(card.x + 16.0f, y + 10.0f, 32.0f, 32.0f);
        if (s.enabled) {
            f.button(act::Activate{i}, radio);
        }
        f.g.ring(card.x + 30.0f, cy, 8.0f, 2.0f, active ? th().accent : th().faint);
        if (active) {
            f.g.circle(card.x + 30.0f, cy, 4.0f, th().accent);
        }

        const Color num_c = s.enabled ? th().text : th().faint;
        f.g.text(std::to_string(i + 1), Rect::new_(card.x + 50.0f, y, 16.0f, ROW), Size::Body, Weight::Semibold, Align::Left, num_c);

        // The active stage can't be switched off (note under the card).
        const std::optional<Act> toggle_act = active ? std::nullopt : std::optional<Act>(act::Toggle{i});
        f.toggle(toggle_act, card.x + COL_CYCLE, cy - 11.0f, s.enabled);

        // Indicator color; click cycles through the palette.
        const float dx = card.x + COL_COLOR + 12.0f;
        const Color dot = Color::rgb(at(v.dpi_colors, i));
        const bool hot = f.button(act::DpiColor{i}, Rect::new_(dx - 12.0f, cy - 12.0f, 24.0f, 24.0f));
        if (hot) {
            f.g.ring(dx, cy, 10.0f, 1.5f, th().muted);
        }
        f.g.circle(dx, cy, 7.0f, dot);
        f.g.ring(dx, cy, 7.0f, 1.0f, th().border);

        // Slider.
        const float x0 = card.x + COL_DPI + 8.0f;
        const float x1 = card.x + card.w - 120.0f;
        const float t = static_cast<float>(s.index) / static_cast<float>(std::max<size_t>(v.steps - 1, 1));
        const float kx = x0 + (x1 - x0) * t;
        const Color track_c = s.enabled ? th().accent : th().faint;
        f.g.fill(Rect::new_(x0, cy - 2.0f, x1 - x0, 4.0f), 2.0f, th().border);
        f.g.fill(Rect::new_(x0, cy - 2.0f, kx - x0, 4.0f), 2.0f, track_c);
        f.g.circle(kx, cy, 9.0f, th().card_hi);
        f.g.circle(kx, cy, 6.5f, track_c);
        if (s.enabled) {
            const Rect area = Rect::new_(x0 - 10.0f, y + 6.0f, x1 - x0 + 20.0f, ROW - 12.0f);
            f.hits.push_back(Hit{act::Slider{i}, area, kind::Slider{x0, x1, v.steps}});
        }

        const Rect label = Rect::new_(card.x + card.w - 108.0f, y, 92.0f, ROW);
        f.g.text(std::to_string(s.dpi) + " DPI", label, Size::Large, Weight::Semibold, Align::Right, num_c);
    }

    // Why the active stage's switch is greyed out.
    const Rect r = Rect::new_(X0, card.y + card.h + 12.0f, CW, 36.0f);
    f.g.text(tr(T::ActiveLocked), r, Size::Caption, Weight::Normal, Align::Wrap, th().muted);
}

void performance(Frame& f, const View& v) {
    constexpr float TILE_Y = TOP + 22.0f;
    constexpr float TILE_H = 56.0f;
    f.caption(tr(T::PollingRate), X0, TOP);
    if (v.caps.extras) {
        const float w = (CW - 3.0f * 12.0f) / 4.0f;
        for (size_t i = 0; i < RATES.size(); i++) {
            const uint32_t hz = RATES[i];
            const Rect r = Rect::new_(X0 + static_cast<float>(i) * (w + 12.0f), TILE_Y, w, TILE_H);
            f.choice(act::Polling{i}, r, hz_text(hz), std::to_string(1000 / hz) + " ms", v.polling == i);
        }
    } else {
        // Rates the mouse reported, e.g. 125 / 250 / 500 / 1000 Hz.
        const float n = static_cast<float>(std::max<size_t>(v.basic.rates.size(), 1));
        const float w = (CW - (n - 1.0f) * 12.0f) / n;
        for (size_t i = 0; i < v.basic.rates.size(); i++) {
            const uint32_t hz = v.basic.rates[i];
            const Rect r = Rect::new_(X0 + static_cast<float>(i) * (w + 12.0f), TILE_Y, w, TILE_H);
            const float period = 1000.0f / static_cast<float>(hz);
            const std::string ms = replace(util::format("%.1f ms", static_cast<double>(period)), ".0 ", " ");
            f.choice(act::BasicRate{hz}, r, hz_text(hz), ms, v.basic.rate == hz);
        }
    }

    // Measured rate: one line, then how to measure it.
    const float y = TILE_Y + TILE_H + 10.0f;
    const std::string line = fill(tr(T::MeasuredValue), {measured(v)});
    f.g.text(line, Rect::new_(X0, y, CW, 20.0f), Size::Body, Weight::Semibold, Align::Left, th().text);
    const Rect hint = Rect::new_(X0, y + 22.0f, CW, 32.0f);
    f.g.text(tr(T::PollingHelp), hint, Size::Caption, Weight::Normal, Align::Wrap, th().muted);

    if (!v.caps.extras) {
        return;
    }

    // Debounce.
    const Rect card = Rect::new_(X0, hint.y + hint.h + GAP, CW, 112.0f);
    f.card(card);
    f.caption(tr(T::Debounce), card.x + 20.0f, card.y + 16.0f);
    const Rect help = Rect::new_(card.x + 20.0f, card.y + 34.0f, card.w - 40.0f, 32.0f);
    f.g.text(tr(T::DebounceHelp), help, Size::Caption, Weight::Normal, Align::Wrap, th().muted);
    for (size_t i = 0; i < store::DEBOUNCE_CHOICES.size(); i++) {
        const uint8_t ms = store::DEBOUNCE_CHOICES[i];
        const Rect r = Rect::new_(card.x + 20.0f + static_cast<float>(i) * 86.0f, card.y + 68.0f, 78.0f, 32.0f);
        f.choice(act::Debounce{i}, r, std::to_string(ms) + " ms", "", v.debounce == ms);
    }

    // Lift-off distance and sleep timer.
    const Rect card2 = Rect::new_(X0, card.y + card.h + GAP, CW, 84.0f);
    f.card(card2);
    f.caption_in(tr(T::LiftOff), card2.x + 20.0f, card2.y + 14.0f, 186.0f);
    constexpr std::array<protocol::Lod, 2> lods = {protocol::Lod::Mm1, protocol::Lod::Mm2};
    for (size_t k = 0; k < lods.size(); k++) {
        const protocol::Lod lod = lods[k];
        const Rect r = Rect::new_(card2.x + 20.0f + static_cast<float>(k) * 70.0f, card2.y + 38.0f, 62.0f, 32.0f);
        f.choice(act::Lod{lod}, r, std::to_string(static_cast<uint8_t>(lod)) + " mm", "", v.lod == lod);
    }
    const float sx = card2.x + 222.0f;
    const std::string minutes = fill(tr(T::Minutes), {""});
    const std::string caption = std::string(tr(T::SleepAfter)) + " (" + std::string(util::trim(minutes)) + ")";
    f.caption_in(caption, sx, card2.y + 14.0f, card2.w - 242.0f);
    for (size_t i = 0; i < store::SLEEP_CHOICES.size(); i++) {
        const uint8_t m = store::SLEEP_CHOICES[i];
        const Rect r = Rect::new_(sx + static_cast<float>(i) * 40.0f, card2.y + 38.0f, 36.0f, 32.0f);
        f.choice(act::Sleep{i}, r, std::to_string(m), "", v.power.sleep_min == m);
    }
}

// Color swatch; `selected` draws a ring around it.
void swatch(Frame& f, Act act, float cx, float cy, uint32_t color, bool selected) {
    const bool hot = f.button(act, Rect::new_(cx - 15.0f, cy - 15.0f, 30.0f, 30.0f));
    if (selected || hot) {
        f.g.ring(cx, cy, 14.5f, 2.0f, selected ? th().text : th().muted);
    }
    f.g.circle(cx, cy, 11.0f, Color::rgb(color));
    f.g.ring(cx, cy, 11.0f, 1.0f, th().border);
}

// Pill chip with an arrow glyph before its label, e.g. "→ Forward".
void direction_chip(Frame& f, Act act, Rect r, Glyph arrow, std::string_view label, bool selected) {
    constexpr float GLYPH_W = 16.0f;
    f.choice(act, r, "", "", selected);
    const Color c = selected ? th().text : th().muted;
    const float label_w = std::min(text_w(label, Size::Body), r.w - GLYPH_W - 24.0f);
    const float x = r.x + (r.w - label_w - GLYPH_W - 6.0f) / 2.0f;
    glyph(f.g, arrow, x + GLYPH_W / 2.0f, r.y + r.h / 2.0f, c);
    const Rect label_r = Rect::new_(x + GLYPH_W + 6.0f, r.y, label_w + 8.0f, r.h);
    f.g.text(label, label_r, Size::Body, Weight::Semibold, Align::Left, c);
}

// A streaming direction chip: value, arrow, name.
struct DirChip {
    protocol::Direction d;
    Glyph arrow;
    T name;
};

void lighting(Frame& f, const View& v) {
    constexpr float PAD = 20.0f;
    const protocol::Lighting& l = v.lighting;

    // Effect picker: 4 x 2 chips.
    const Rect card = Rect::new_(X0, TOP, CW, 132.0f);
    f.card(card);
    f.caption(tr(T::EffectCaption), card.x + PAD, card.y + 14.0f);
    const float w = (CW - 2.0f * PAD - 3.0f * 8.0f) / 4.0f;
    for (size_t i = 0; i < protocol::effect::ALL.size(); i++) {
        const float row = static_cast<float>(i / 4);
        const float col = static_cast<float>(i % 4);
        const Rect r = Rect::new_(card.x + PAD + col * (w + 8.0f), card.y + 36.0f + row * 44.0f, w, 36.0f);
        f.choice(act::Effect{i}, r, tr(at(EFFECT_NAMES, i)), "", l.effect == protocol::effect::ALL[i]);
    }

    // Brightness, speed, direction.
    const Rect card2 = Rect::new_(X0, card.y + card.h + GAP, CW, 84.0f);
    f.card(card2);
    constexpr float CHIP = 32.0f;
    constexpr float CHIP_STEP = CHIP + 6.0f;
    const auto chip = [&](size_t i, float x) {
        return Rect::new_(x + static_cast<float>(i) * CHIP_STEP, card2.y + 38.0f, CHIP, CHIP);
    };
    float x = card2.x + PAD;
    f.caption_in(tr(T::Brightness), x, card2.y + 14.0f, 4.0f * CHIP_STEP);
    for (uint8_t b = 1; b <= protocol::BRIGHTNESS_MAX; b++) {
        f.choice(act::Brightness{b}, chip(static_cast<size_t>(b) - 1, x), std::to_string(b), "", l.brightness == b);
    }
    x = card2.x + PAD + 164.0f;
    if (protocol::effect::has_speed(l.effect)) {
        f.caption_in(tr(T::Speed), x, card2.y + 14.0f, 3.0f * CHIP_STEP + 8.0f);
        for (uint8_t sp = 1; sp <= protocol::SPEED_MAX; sp++) {
            f.choice(act::Speed{sp}, chip(static_cast<size_t>(sp) - 1, x), std::to_string(sp), "", l.speed == sp);
        }
    }
    x = card2.x + PAD + 288.0f;
    if (l.effect == protocol::Effect::Streaming) {
        const float dw = card2.x + card2.w - PAD - x;
        f.caption_in(tr(T::DirectionCaption), x, card2.y + 14.0f, dw);
        constexpr std::array<DirChip, 2> dirs = {{
            {protocol::Direction::Forward, Glyph::ArrowRight, T::DirForward},
            {protocol::Direction::Reverse, Glyph::ArrowLeft, T::DirReverse},
        }};
        const float chip_w = (dw - 8.0f) / 2.0f;
        for (size_t k = 0; k < dirs.size(); k++) {
            const DirChip& d = dirs[k];
            const Rect r = Rect::new_(x + static_cast<float>(k) * (chip_w + 8.0f), card2.y + 38.0f, chip_w, CHIP);
            direction_chip(f, act::Direction{d.d}, r, d.arrow, tr(d.name), l.direction == d.d);
        }
    }

    // Colors: one for steady, several for breathing.
    float y = card2.y + card2.h + GAP;
    if (l.effect == protocol::Effect::Steady || l.effect == protocol::Effect::Breathing) {
        const Rect colors = Rect::new_(X0, y, CW, 84.0f);
        f.card(colors);
        const bool multi = l.effect == protocol::Effect::Breathing;
        f.caption(tr(multi ? T::ColorsCaption : T::ColorCaption), colors.x + PAD, colors.y + 14.0f);
        for (size_t i = 0; i < PALETTE.size(); i++) {
            const uint32_t c = PALETTE[i];
            const float cx = colors.x + PAD + 15.0f + static_cast<float>(i) * 40.0f;
            const Act act = multi ? Act{act::Breath{i}} : Act{act::Steady{i}};
            const bool sel = multi ? std::find(l.breathing.begin(), l.breathing.end(), c) != l.breathing.end() : l.steady == c;
            swatch(f, act, cx, colors.y + 54.0f, c, sel);
        }
        y = colors.y + colors.h + GAP;
    }

    // Lights off while moving, plus the wake-up note.
    const Rect dark = Rect::new_(X0, y, CW, 56.0f);
    f.card(dark);
    const Rect label = Rect::new_(dark.x + PAD, dark.y, dark.w - 100.0f, dark.h);
    f.g.text(tr(T::DarkMoving), label, Size::Body, Weight::Semibold, Align::Left, th().text);
    f.toggle(act::DarkMoving{}, dark.x + dark.w - 58.0f, dark.y + 17.0f, v.power.dark_while_moving);
    const Rect note = Rect::new_(X0, dark.y + dark.h + 10.0f, CW, 34.0f);
    f.g.text(tr(T::LightingNote), note, Size::Caption, Weight::Normal, Align::Wrap, th().muted);
}

void stats(Frame& f, const View& v) {
    for (size_t i = 0; i < PERIODS.size(); i++) {
        const Rect r = Rect::new_(X0 + static_cast<float>(i) * 104.0f, TOP, 96.0f, 36.0f);
        f.choice(act::Period{i}, r, tr(PERIODS[i]), "", v.period == i);
    }

    const float w = (CW - 2.0f * GAP) / 3.0f;
    for (size_t i = 0; i < v.tiles.size(); i++) {
        const auto& [label, value] = v.tiles[i];
        const float row = static_cast<float>(i / 3);
        const float col = static_cast<float>(i % 3);
        const Rect r = Rect::new_(X0 + col * (w + GAP), TOP + 48.0f + row * (78.0f + 12.0f), w, 78.0f);
        f.card(r);
        f.caption(label, r.x + 14.0f, r.y + 14.0f);
        f.g.text(value, Rect::new_(r.x + 14.0f, r.y + 32.0f, r.w - 28.0f, 34.0f), Size::Subtitle, Weight::Bold, Align::Left, th().text);
    }

    const Rect card = Rect::new_(X0, TOP + 48.0f + 2.0f * 90.0f, CW, PAGE_H - (TOP + 48.0f + 180.0f) - 4.0f);
    f.card(card);
    // The chart follows the selected period.
    constexpr std::array<T, 3> titles = {T::ChartToday, T::ChartTitle, T::ChartAll};
    const T chart_title = titles[std::min(v.period, PERIODS.size() - 1)];
    f.caption(tr(chart_title), card.x + 16.0f, card.y + 14.0f);
    // History shorter than the period: the axis starts at the first sample.
    if (v.chart_since) {
        const Rect r = Rect::new_(card.x + card.w / 2.0f, card.y + 12.0f, card.w / 2.0f - 16.0f, 20.0f);
        f.g.text(fill(tr(T::ChartSince), {*v.chart_since}), r, Size::Caption, Weight::Normal, Align::Right, th().subtle);
    }

    const Rect plot = Rect::new_(card.x + 16.0f, card.y + 40.0f, card.w - 64.0f, card.h - 72.0f);
    if (v.chart.size() < 2) {
        const std::string_view msg = tr(T::ChartEmpty);
        f.g.text(msg, plot, Size::Body, Weight::Normal, Align::Center, th().subtle);
        return;
    }

    constexpr std::array<std::pair<float, std::string_view>, 3> grid = {{{100.0f, "100 %"}, {50.0f, "50 %"}, {0.0f, "0 %"}}};
    for (const auto& [pct, label] : grid) {
        const float y = plot.y + plot.h * (1.0f - pct / 100.0f);
        f.g.line(plot.x, y, plot.x + plot.w, y, 1.0f, th().border);
        const Rect r = Rect::new_(plot.x + plot.w + 6.0f, y - 8.0f, 40.0f, 16.0f);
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
        pts.emplace_back(plot.x + t * plot.w, plot.y + plot.h * (1.0f - pct / 100.0f));
    }
    f.g.polyline(pts, 2.0f, th().accent);
}

void settings(Frame& f, const View& v) {
    const Rect card = Rect::new_(X0, BODY, CW, 104.0f);
    f.card(card);
    const std::string_view install_title = v.installed ? tr(T::Installed) : tr(T::NotInstalled);
    f.g.text(install_title, Rect::new_(card.x + 18.0f, card.y + 16.0f, 380.0f, 22.0f), Size::Large, Weight::Semibold, Align::Left, th().text);
    const std::string desc = v.installed ? v.install_dir : fill(tr(T::InstallDesc), {v.install_dir});
    f.g.text(desc, Rect::new_(card.x + 18.0f, card.y + 42.0f, 390.0f, 34.0f), Size::Caption, Weight::Normal, Align::Wrap, th().muted);
    if (!v.error.empty()) {
        f.g.text(v.error, Rect::new_(card.x + 18.0f, card.y + 78.0f, 390.0f, 20.0f), Size::Caption, Weight::Normal, Align::Left, th().bad);
    }
    const Rect btn = Rect::new_(card.x + card.w - 150.0f, card.y + 34.0f, 132.0f, 36.0f);
    if (v.installed) {
        f.push_button(act::Uninstall{}, btn, tr(T::Uninstall), false);
    } else {
        f.push_button(act::Install{}, btn, tr(T::Install), true);
    }

    // Autostart only points at the installed copy: disabled, and why.
    constexpr float LATER_H = 14.0f;
    const float later = v.installed ? 0.0f : LATER_H;
    const Rect autostart = Rect::new_(X0, card.y + card.h + GAP, CW, 76.0f + later);
    f.card(autostart);
    const Rect auto_title = Rect::new_(autostart.x + 18.0f, autostart.y + 16.0f, 400.0f, 22.0f);
    f.g.text(tr(T::Autostart), auto_title, Size::Large, Weight::Semibold, Align::Left, th().text);
    const Rect auto_desc = Rect::new_(autostart.x + 18.0f, autostart.y + 40.0f, 420.0f, 20.0f);
    f.g.text(tr(T::AutostartDesc), auto_desc, Size::Caption, Weight::Normal, Align::Left, th().muted);
    if (!v.installed) {
        const Rect r = Rect::new_(auto_desc.x, auto_desc.y + 18.0f, auto_desc.w, 18.0f);
        f.g.text(tr(T::AutostartLater), r, Size::Caption, Weight::Normal, Align::Left, th().subtle);
    }
    const std::optional<Act> auto_act = v.installed ? std::optional<Act>(act::Autostart{}) : std::nullopt;
    f.toggle(auto_act, autostart.x + autostart.w - 58.0f, autostart.y + (autostart.h - 22.0f) / 2.0f, v.autostart);

    const Rect updates = Rect::new_(X0, autostart.y + autostart.h + GAP, CW, 88.0f);
    update::settings_card(f, v.update, updates);

    // Tray behaviour and where data lives (About has its own dialog); the
    // folder sits right below room for two lines of tray text.
    const Rect about = Rect::new_(X0, updates.y + updates.h + GAP, CW, 76.0f);
    f.card(about);
    const Rect tray = Rect::new_(about.x + 18.0f, about.y + 14.0f, about.w - 36.0f, 34.0f);
    f.g.text(tr(T::AboutTray), tray, Size::Caption, Weight::Normal, Align::Wrap, th().muted);
    const Rect data = Rect::new_(about.x + 18.0f, about.y + 50.0f, about.w - 36.0f, 18.0f);
    f.g.text(fill(tr(T::DataDir), {v.data_dir}), data, Size::Caption, Weight::Normal, Align::Left, th().subtle);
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

// Accent text that opens `act`, underlined on hover; returns its right edge.
float text_link(Frame& f, Act act, std::string_view label, float x, float y) {
    const Rect r = Rect::new_(x, y, text_w(label, Size::Caption) + 4.0f, 18.0f);
    const bool hot = f.button(act, r);
    const Color c = hot ? th().text : th().accent;
    f.g.text(label, r, Size::Caption, Weight::Semibold, Align::Left, c);
    if (hot) {
        f.g.fill(Rect::new_(r.x, r.y + r.h - 1.0f, r.w - 4.0f, 1.0f), 0.0f, c);
    }
    return r.x + r.w;
}

// About: logo, name and version, copyright, license, project links,
// update check.
void about_dialog(Frame& f, const View& v) {
    constexpr float W = 480.0f;
    constexpr float H = 376.0f;
    f.g.fill(Rect::new_(0.0f, 0.0f, WIDTH, HEIGHT), 0.0f, th().scrim);
    const Rect d = Rect::new_((WIDTH - W) / 2.0f, (HEIGHT - H) / 2.0f, W, H);
    f.g.fill(d, RADIUS, th().card_hi);
    f.g.stroke(d, RADIUS, 1.0f, th().border);

    const Rect inner = d.inset(24.0f);
    f.caption(to_upper(tr(T::About)), inner.x, inner.y);
    mouse_logo(f.g, inner.x + 4.0f, inner.y + 34.0f);
    const Rect name = Rect::new_(inner.x + 40.0f, inner.y + 28.0f, inner.w - 40.0f, 30.0f);
    f.g.text(APP_NAME, name, Size::Subtitle, Weight::Bold, Align::Left, th().text);
    const Rect ver = Rect::new_(name.x + text_w(APP_NAME, Size::Subtitle) + 10.0f, name.y + 2.0f, 120.0f, 26.0f);
    f.g.text(VERSION, ver, Size::Large, Weight::Normal, Align::Left, th().muted);
    const Rect tag = Rect::new_(name.x, name.y + 30.0f, name.w, 18.0f);
    f.g.text(tr(T::AboutTagline), tag, Size::Caption, Weight::Normal, Align::Left, th().muted);

    const float y = inner.y + 98.0f;
    f.g.text(COPYRIGHT, Rect::new_(inner.x, y, inner.w, 18.0f), Size::Caption, Weight::Normal, Align::Left, th().text);
    const std::string license = fill(tr(T::License), {LICENSE});
    f.g.text(license, Rect::new_(inner.x, y + 20.0f, inner.w, 18.0f), Size::Caption, Weight::Normal, Align::Left, th().text);

    // Links go to the web; buttons below are actions.
    constexpr std::string_view SITE = "whisker.emlynix.com";
    constexpr std::string_view REPO = "GitHub";
    const float x = text_link(f, act::OpenWeb{Web::Site}, SITE, inner.x, y + 42.0f);
    f.g.text("·", Rect::new_(x + 6.0f, y + 42.0f, 10.0f, 18.0f), Size::Caption, Weight::Normal, Align::Left, th().muted);
    text_link(f, act::OpenWeb{Web::Repo}, REPO, x + 18.0f, y + 42.0f);
    update::about_row(f, v.update, inner.x, y + 74.0f, inner.w);
    const Rect privacy = Rect::new_(inner.x, y + 136.0f, inner.w, 34.0f);
    f.g.text(tr(T::UpdatePrivacy), privacy, Size::Caption, Weight::Normal, Align::Wrap, th().subtle);

    const float by = d.y + d.h - 24.0f - 36.0f;
    const std::string_view report = tr(T::HelpAddMouse);
    const float report_w = text_w(report, Size::Body) + 32.0f;
    f.push_button(act::ReportOpen{}, Rect::new_(inner.x, by, report_w, 36.0f), report, false);
    f.push_button(act::CloseDialog{}, Rect::new_(d.x + d.w - 24.0f - 110.0f, by, 110.0f, 36.0f), tr(T::Close), true);
}

// ---- appearance ------------------------------------------------------------

// Picker tile showing a theme's own colors: card, three swatches, name.
void theme_tile(Frame& f, Act act, Rect r, const theme::Theme& t, std::string_view name, bool selected) {
    const bool hot = f.button(act, r);
    f.g.fill(r, R_CTRL, t.bg);
    const float bw = selected ? 2.0f : hot ? 1.5f : 1.0f;
    const Color bc = selected ? th().accent : hot ? th().muted : th().border;
    f.g.stroke(r, R_CTRL, bw, bc);
    if (selected) {
        check_badge(f.g, r);
    }

    const std::array<Color, 3> dots = {t.card, t.accent, t.text};
    for (size_t k = 0; k < dots.size(); k++) {
        f.g.circle(r.x + 16.0f + static_cast<float>(k) * 14.0f, r.y + 18.0f, 5.5f, dots[k]);
    }
    const Rect label = Rect::new_(r.x + 10.0f, r.y + 30.0f, r.w - 20.0f, 22.0f);
    f.g.text(name, label, Size::Caption, Weight::Semibold, Align::Left, t.text);
}

// Rust `usize::div_ceil`.
constexpr size_t div_ceil(size_t a, size_t b) {
    return (a + b - 1) / b;
}

void appearance(Frame& f, const View& v) {
    constexpr size_t COLS = 5;
    constexpr float PAD = 20.0f;
    constexpr float CELL_GAP = 10.0f;
    const float cell_w = (CW - 2.0f * PAD - static_cast<float>(COLS - 1) * CELL_GAP) / static_cast<float>(COLS);
    const auto cell = [&](size_t i, float y0, float h) {
        const float row = static_cast<float>(i / COLS);
        const float col = static_cast<float>(i % COLS);
        return Rect::new_(X0 + PAD + col * (cell_w + CELL_GAP), y0 + row * (h + CELL_GAP), cell_w, h);
    };

    // Themes: "system" first, shown with the light/dark pair it switches between.
    constexpr float TILE_H = 58.0f;
    const float theme_rows = static_cast<float>(div_ceil(theme::THEMES.size() + 1, COLS));
    const Rect card = Rect::new_(X0, BODY, CW, 44.0f + theme_rows * (TILE_H + CELL_GAP) + 6.0f);
    f.card(card);
    f.caption(tr(T::Theme), card.x + PAD, card.y + 16.0f);

    const Rect sys = cell(0, card.y + 40.0f, TILE_H);
    theme_tile(f, act::Theme{0}, sys, th(), tr(T::FollowSystem), v.theme_pick == 0);
    for (size_t i = 0; i < theme::THEMES.size(); i++) {
        const theme::Theme& t = theme::THEMES[i];
        const Rect r = cell(i + 1, card.y + 40.0f, TILE_H);
        theme_tile(f, act::Theme{i + 1}, r, t, t.name, v.theme_pick == i + 1);
    }

    // Languages: native names, "system" first.
    constexpr float LANG_H = 34.0f;
    const float y = card.y + card.h + GAP;
    const float lang_rows = static_cast<float>(div_ceil(i18n::LANG_ALL.size() + 1, COLS));
    const Rect langs = Rect::new_(X0, y, CW, 44.0f + lang_rows * (LANG_H + CELL_GAP) + 6.0f);
    f.card(langs);
    f.caption(tr(T::Language), langs.x + PAD, langs.y + 16.0f);

    f.choice(act::Lang{0}, cell(0, langs.y + 40.0f, LANG_H), tr(T::FollowSystem), "", v.lang_pick == 0);
    for (size_t i = 0; i < i18n::LANG_ALL.size(); i++) {
        const Rect r = cell(i + 1, langs.y + 40.0f, LANG_H);
        f.choice(act::Lang{i + 1}, r, i18n::native(i18n::LANG_ALL[i]), "", v.lang_pick == i + 1);
    }
}

} // namespace

std::vector<Hit> draw(gfx::Gfx& g, const View& v, std::optional<Act> hot) {
    Frame f{g, hot, {}};
    f.g.clear(th().bg);

    sidebar(f, v);
    status_bar(f, v);
    const Rect title_r = Rect::new_(X0, 18.0f, CW, 36.0f);
    f.g.text(tr(title(v.page)), title_r, Size::Title, Weight::Semibold, Align::Left, th().text);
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
        f.tabs(BUTTON_TABS, v.page);
        if (v.page == Page::Buttons) {
            buttons::buttons_page(f, v);
        } else {
            buttons::macros_page(f, v);
        }
        break;
    case Page::Stats:
        stats(f, v);
        break;
    case Page::General:
    case Page::Appearance:
    case Page::Mouse:
        f.tabs(SETTING_TABS, v.page);
        if (v.page == Page::General) {
            settings(f, v);
        } else if (v.page == Page::Appearance) {
            appearance(f, v);
        } else {
            device::device_page(f, v);
        }
        break;
    }

    if (v.toast) {
        toast(f, *v.toast);
    }

    // Modal dialogs: drop hits of the page underneath. Install comes first.
    if (v.picker) {
        f.hits.clear();
        buttons::picker(f, v, *v.picker);
    }
    if (v.dialog == Dialog::About) {
        f.hits.clear();
        about_dialog(f, v);
    } else if (v.dialog == Dialog::AssignMacro) {
        f.hits.clear();
        buttons::assign_dialog(f, v);
    } else if (v.dialog == Dialog::Update) {
        f.hits.clear();
        update::update_dialog(f, v.update);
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

TEST(long_mouse_name_wraps_in_two_lines) {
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

TEST(device_line_drops_firmware_that_does_not_fit) {
    constexpr float W = 400.0f;
    constexpr std::string_view M705 = "Logitech Marathon Mouse/Performance Plus M705";
    CHECK_EQ(device_text("White Shark Lionel", "1.77", W), "White Shark Lionel · FW 1.77");
    CHECK_EQ(device_text(M705, "RQM 17.01 build 0019", W), M705);
    CHECK_EQ(device_text(M705, "", W), M705);
}

TEST(rate_card_keeps_the_last_measurement) {
    // Before any motion: a hint, not a loading skeleton.
    CHECK(rate_value(std::nullopt) == RateValue(std::string(), tr(T::MoveMouse)));
    CHECK(rate_value(125) == RateValue("125 Hz", tr(T::MeasuredMoving)));
}
#endif
