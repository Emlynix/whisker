// Settings › Mouse tab (hardware info, diagnostics), the "which mouse
// do you use?" dialog and the new-mouse banner.
#include "view/device.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "gfx.hpp"
#include "i18n.hpp"
#include "util.hpp"
#include "view.hpp"
#include "view/internal.hpp"

namespace view::device {

using gfx::Align;
using gfx::Color;
using gfx::Rect;
using gfx::Size;
using gfx::Weight;
using i18n::fill;
using i18n::T;
using i18n::tr;

namespace {

constexpr float ROW = 26.0f;
constexpr float PAD = 20.0f;

Color badge_color(Badge k) {
    switch (k) {
    case Badge::Good:
        return th().good;
    case Badge::Warn:
        return th().warn;
    case Badge::Partial:
        return th().accent;
    case Badge::Muted:
        // Also a text colour (badges): `subtle`, not the decorative `faint`.
        return th().subtle;
    }
    return th().subtle;
}

// Raw status bytes, "Copy for support", and the way to the
// diagnostic log (to read, copy or send it at any time).
void diagnostics(Frame& f, const DeviceView& d, float y) {
    constexpr float BTN_W = 190.0f;
    constexpr float LINK_GAP = 24.0f;
    const Rect card = Rect::new_(X0, y, CW, 56.0f);
    f.card(card);
    const std::string_view caption = tr(T::DevStatus);
    f.caption(caption, card.x + PAD, card.y + 8.0f);
    const float link_x = card.x + PAD + text_w(caption, Size::Label) + LINK_GAP;
    text_link(f, act::ShowLog{}, tr(T::ShowLog), link_x, card.y + 6.0f);
    const bool none = d.status.empty();
    const std::string_view text = none ? tr(T::NotReported) : std::string_view(d.status);
    const Color color = none ? th().subtle : th().text;
    const Rect r = Rect::new_(card.x + PAD, card.y + 26.0f, card.w - 2.0f * PAD - BTN_W - 12.0f, 22.0f);
    f.g.text(text, r, Size::Caption, Weight::Normal, Align::Left, color);
    const Rect btn = Rect::new_(card.x + card.w - PAD - BTN_W + 8.0f, card.y + 10.0f, BTN_W - 8.0f, 36.0f);
    f.push_button(act::CopyDiagnostics{}, btn, tr(T::CopySupport), false);
}

} // namespace

void device_page(Frame& f, const View& v) {
    // Second line of a long model name.
    constexpr float WRAP_H = 18.0f;
    const DeviceView& d = v.device;
    const float value_w = CW - 250.0f;
    // A long model name takes two lines, like in the sidebar.
    std::optional<std::pair<std::string, std::optional<std::string>>> model;
    for (const auto& [c, s] : d.rows) {
        if (c == T::DevModel) {
            model = name_lines(s, value_w, Size::Body);
            break;
        }
    }
    const float extra = model && model->second ? WRAP_H : 0.0f;
    const Rect card = Rect::new_(X0, BODY, CW, ROW * static_cast<float>(d.rows.size()) + 16.0f + extra);
    f.card(card);

    float y = card.y + 8.0f;
    for (const auto& [caption, value] : d.rows) {
        f.caption_in(tr(caption), card.x + PAD, y + 6.0f, 190.0f);
        const Rect r = Rect::new_(card.x + 230.0f, y, value_w, ROW);
        y += ROW;
        if (value.empty()) {
            f.g.text(tr(T::NotReported), r, Size::Body, Weight::Normal, Align::Left, th().subtle);
            continue;
        }
        if (caption == T::DevModel && model && model->second) {
            f.g.text(model->first, r, Size::Body, Weight::Normal, Align::Left, th().text);
            f.g.text(*model->second, Rect::new_(r.x, r.y + WRAP_H, r.w, ROW), Size::Body, Weight::Normal, Align::Left, th().text);
            y += WRAP_H;
            continue;
        }
        f.g.text(value, r, Size::Body, Weight::Normal, Align::Left, th().text);
    }

    y = card.y + card.h + GAP;
    if (d.experimental) {
        const Rect r = Rect::new_(X0, y, CW, 36.0f);
        f.g.text(tr(T::ExperimentalNote), r, Size::Caption, Weight::Normal, Align::Wrap, th().warn);
        y += 42.0f;
    }
    if (d.offline) {
        const Rect r = Rect::new_(X0, y, CW, 18.0f);
        f.g.text(tr(T::DevOffline), r, Size::Caption, Weight::Normal, Align::Left, th().muted);
        y += 26.0f;
    }
    f.push_button(act::ChangeMouse{}, Rect::new_(X0, y, 170.0f, 36.0f), tr(T::ChangeMouse), false);
    const Glyph chevron = v.diagnostics ? Glyph::ChevronDown : Glyph::ChevronRight;
    f.glyph_button(act::Diagnostics{}, Rect::new_(X0 + 180.0f, y, 170.0f, 36.0f), tr(T::Diagnostics), chevron, Place::Trail);
    f.push_button(act::ReportOpen{}, Rect::new_(X0 + 360.0f, y, CW - 360.0f, 36.0f), tr(T::HelpAddMouse), false);
    if (v.diagnostics) {
        diagnostics(f, d, y + 36.0f + 10.0f);
    }
}

// ---- "which mouse" dialog ----------------------------------------------------
//
//  Step 1: detected mice                  Step 2: catalogue
//  +--------------------------------+     +--------------------------------+
//  | Which mouse do you use?        |     | Which mouse do you use?        |
//  | DETECTED                       |     | (No mouse detected. …)         |
//  | (o) White Shark Lionel         |     | BRAND        MODEL             |
//  |     ● Supported · in use       |     | +--------+  +----------------+ |
//  | ( ) Corsair Katar Pro          |     | |● White |  | Lionel        #| |
//  |     ● Experimental             |     | |● Logi… |  | Other …   v   #| |
//  | My mouse isn't listed ›        |     | +--------+  +----------------+ |
//  |                                |     | ● Experimental   Help add …    |
//  |              [Cancel] [Use]    |     | [‹ Back]       [Cancel] [Use]  |
//  +--------------------------------+     +--------------------------------+
//
//  While the mice are still being listed (the first scan of the session):
//  +--------------------------------+
//  | Which mouse do you use?        |
//  | Looking for mice…              |
//  |                        [Cancel]|
//  +--------------------------------+
//
//  Steps 1 and 2 opened from "Change mouse" also note "Refetching HID
//  devices…" in the top right, until the scan they started brings its list.

namespace {

constexpr float DLG_W = 700.0f;
constexpr float DLG_H = 520.0f;
constexpr float DLG_PAD = 24.0f;
constexpr float BTN_H = 36.0f;
constexpr float USE_W = 170.0f;
constexpr float CANCEL_W = 120.0f;
// Room for the chevron and padding of "‹ Back".
constexpr float BACK_PAD = 56.0f;
// Step 1: one detected mouse per two-line row.
constexpr float FOUND_TOP = 68.0f;
constexpr float FOUND_H = 56.0f;
constexpr float FOUND_GAP = 8.0f;
// Detected rows that fit; any more are in the lists.
constexpr size_t FOUND_ROWS = 5;
constexpr float RADIO_R = 9.0f;
// Step 2: lists inside framed boxes.
constexpr float LIST_TOP = 84.0f;
constexpr float LIST_ROW = 30.0f;
constexpr float FRAME_PAD = 6.0f;
constexpr float SCROLL_W = 6.0f;
constexpr float THUMB_MIN = 24.0f;
// "More below" fade over the last visible row, in bands.
constexpr float FADE_H = 28.0f;
constexpr size_t FADE_STEPS = 7;
constexpr float BRAND_W = 220.0f;
constexpr float PANE_GAP = 16.0f;
constexpr float SUPPORT_H = 24.0f;

// Dialog frame and the two list boxes (brands, models).
struct Layout {
    Rect dlg;
    Rect inner;
    Rect brands;
    Rect models;
};

Layout layout() {
    const Rect dlg = Rect::new_((WIDTH - DLG_W) / 2.0f, (HEIGHT - DLG_H) / 2.0f, DLG_W, DLG_H);
    const Rect inner = dlg.inset(DLG_PAD);
    const float top = inner.y + LIST_TOP;
    const float h = static_cast<float>(LIST_ROWS) * LIST_ROW + 2.0f * FRAME_PAD;
    const Rect brands = Rect::new_(inner.x, top, BRAND_W, h);
    const Rect models = Rect::new_(inner.x + BRAND_W + PANE_GAP, top, inner.w - BRAND_W - PANE_GAP, h);
    return Layout{dlg, inner, brands, models};
}

} // namespace

// The list under a pointer position, for the mouse wheel.
std::optional<Pane> detect_pane_at(float x, float y) {
    const Layout l = layout();
    if (l.brands.contains(x, y)) {
        return Pane::Brands;
    }
    if (l.models.contains(x, y)) {
        return Pane::Models;
    }
    return std::nullopt;
}

namespace {

// Detected mouse: radio marker, name, support level ("· in use" on the
// mouse in use). Picked = accent border and soft fill, like tiles.
void found_row(Frame& f, const Found& m, Act act, Rect r, Mark mark) {
    const bool sel = mark == Mark::Current;
    const bool hot = f.button(std::move(act), r);
    const Color bg = sel ? th().accent_soft : hot ? th().hover : th().card;
    f.g.fill(r, R_CTRL, th().card);
    f.g.fill(r, R_CTRL, bg);
    const float bw = sel ? 2.0f : 1.0f;
    const Color bc = sel ? th().accent : th().border;
    f.g.stroke(r, R_CTRL, bw, bc);

    // Radio marker: a ring, filled with a dot when picked.
    const float cx = r.x + 26.0f;
    const float cy = r.y + r.h / 2.0f;
    frame(f.g, cx, cy, RADIO_R, 1.5f, sel ? th().accent : th().subtle);
    if (sel) {
        dot(f.g, cx, cy, RADIO_R / 2.0f, th().accent);
    }

    // Name on top; support dot and level below.
    const float x = r.x + 50.0f;
    const float w = r.w - 66.0f;
    f.g.text(m.title, Rect::new_(x, r.y + 8.0f, w, 20.0f), Size::Body, Weight::Semibold, Align::Left, th().text);
    std::string sub = m.badge;
    if (m.current) {
        sub = sub + " · " + std::string(tr(T::CurrentTag));
    }
    if (m.via) {
        sub = sub + " · " + std::string(tr(*m.via));
    }
    dot(f.g, x + 4.0f, r.y + 39.0f, 3.5f, badge_color(m.kind));
    f.g.text(sub, Rect::new_(x + 14.0f, r.y + 30.0f, w - 14.0f, 18.0f), Size::Caption, Weight::Normal, Align::Left, th().muted);
}

// Accent link, e.g. "My mouse isn't listed". No chevron: the label
// width is only estimated, so a trailing glyph floats off the text.
void more_link(Frame& f, Act act, std::string_view label, float x, float y) {
    constexpr float H = 32.0f;
    constexpr float SLACK = 16.0f;
    const Rect r = Rect::new_(x, y, text_w(label, Size::Body) + SLACK, H);
    const bool hot = f.button(std::move(act), r);
    const Color c = hot ? th().text : th().accent;
    f.g.text(label, r, Size::Body, Weight::Semibold, Align::Left, c);
}

// Step 1: the detected mice as large rows, then the way to the lists.
void found_step(Frame& f, const Detect& d, Rect inner) {
    f.caption_in(tr(T::DetectedCaption), inner.x, inner.y + 44.0f, inner.w);
    float y = inner.y + FOUND_TOP;
    for (size_t i = 0; i < d.found.size() && i < FOUND_ROWS; i++) {
        const Rect r = Rect::new_(inner.x, y, inner.w, FOUND_H);
        found_row(f, d.found[i], act::DetectFound{i}, r, mark_of(d.chip == i));
        y += FOUND_H + FOUND_GAP;
    }
    more_link(f, act::DetectList{}, tr(T::NotListed), inner.x, y);
}

// One list row: selected = soft fill and a left bar; hover = hover fill.
void list_row(Frame& f, Act act, Rect r, bool selected) {
    const bool hot = f.button(std::move(act), r);
    if (selected || hot) {
        f.g.fill(r, R_CTRL, selected ? th().accent_soft : th().hover);
    }
    if (selected) {
        f.g.fill(Rect::new_(r.x, r.y + 7.0f, 3.0f, r.h - 14.0f), 0.0f, th().accent);
    }
}

// List box: card fill and border, so it reads as a scrollable field.
void list_frame(const Frame& f, Rect r) {
    f.g.fill(r, R_CTRL, th().card);
    f.g.stroke(r, R_CTRL, 1.0f, th().border);
}

// Row `k` of a list box scrolled to `top`; keeps the scroll bar clear.
Rect row_rect(Rect area, size_t k, size_t top, size_t count) {
    const float bar = count > LIST_ROWS ? SCROLL_W + FRAME_PAD : 0.0f;
    const float y = area.y + FRAME_PAD + static_cast<float>(k - top) * LIST_ROW;
    return Rect::new_(area.x + FRAME_PAD, y, area.w - 2.0f * FRAME_PAD - bar, LIST_ROW - 2.0f);
}

// Rows follow below the visible ones.
bool more_below(size_t top, size_t count) {
    return top + LIST_ROWS < count;
}

// Scroll thumb in `track`: as long as the visible share, at least
// `THUMB_MIN`, placed by `top`.
Rect thumb(Rect track, size_t top, size_t count) {
    const size_t hidden = util::saturating_sub(count, LIST_ROWS);
    if (hidden == 0) {
        return track;
    }
    const float h = std::max(track.h * static_cast<float>(LIST_ROWS) / static_cast<float>(count), THUMB_MIN);
    const float y = track.y + (track.h - h) * static_cast<float>(std::min(top, hidden)) / static_cast<float>(hidden);
    return Rect::new_(track.x, y, track.w, h);
}

// Scroll bar with a track on a list longer than `LIST_ROWS`; a fade and
// a chevron over the last row while more rows follow.
void scroll_cue(Frame& f, Rect area, size_t top, size_t count) {
    if (count <= LIST_ROWS) {
        return;
    }
    const Rect track = Rect::new_(area.x + area.w - FRAME_PAD - SCROLL_W, area.y + FRAME_PAD, SCROLL_W, area.h - 2.0f * FRAME_PAD);
    f.g.fill(track, 0.0f, th().border);
    f.g.fill(thumb(track, top, count), 0.0f, th().subtle);
    if (!more_below(top, count)) {
        return;
    }

    // Bands of the box colour, more opaque towards the bottom edge.
    const float x = area.x + FRAME_PAD;
    const float bottom = track.y + track.h;
    const float w = track.x - FRAME_PAD - x;
    const float band = FADE_H / static_cast<float>(FADE_STEPS);
    for (size_t i = 0; i < FADE_STEPS; i++) {
        const auto alpha = static_cast<uint8_t>(255 * (i + 1) / (FADE_STEPS + 1));
        const Rect r = Rect::new_(x, bottom - FADE_H + static_cast<float>(i) * band, w, band);
        f.g.fill(r, 0.0f, Color{th().card._0, alpha});
    }
    glyph(f.g, Glyph::ChevronDown, x + w / 2.0f, bottom - 8.0f, th().muted);
}

// Brands with a dot for the best support among their models.
void brand_list(Frame& f, const Detect& d, Rect area) {
    list_frame(f, area);
    const size_t count = d.brands.size();
    for (size_t k = d.brand_top; k < count && k < d.brand_top + LIST_ROWS; k++) {
        const BrandRow& b = d.brands[k];
        const Rect r = row_rect(area, k, d.brand_top, count);
        const bool sel = k == d.brand;
        list_row(f, act::DetectBrand{k}, r, sel);
        dot(f.g, r.x + 16.0f, r.y + r.h / 2.0f, 4.0f, badge_color(b.kind));
        const Weight weight = sel ? Weight::Semibold : Weight::Normal;
        const Rect label = Rect::new_(r.x + 28.0f, r.y, r.w - 34.0f, r.h);
        f.g.text(b.name, label, Size::Body, weight, Align::Left, sel ? th().text : th().muted);
    }
    scroll_cue(f, area, d.brand_top, count);
}

// Models of the selected brand with a support dot, like the brands;
// the picked model's support in words shows below.
void model_list(Frame& f, const Detect& d, Rect area) {
    list_frame(f, area);
    const size_t count = d.models.size();
    for (size_t k = d.model_top; k < count && k < d.model_top + LIST_ROWS; k++) {
        const DetectRow& m = d.models[k];
        const Rect r = row_rect(area, k, d.model_top, count);
        const bool sel = k == d.model;
        list_row(f, act::DetectSel{k}, r, sel);
        dot(f.g, r.x + 16.0f, r.y + r.h / 2.0f, 4.0f, badge_color(m.kind));
        const Weight weight = sel ? Weight::Semibold : Weight::Normal;
        const Rect name = Rect::new_(r.x + 28.0f, r.y, r.w - 34.0f, r.h);
        f.g.text(m.title, name, Size::Body, weight, Align::Left, sel ? th().text : th().muted);
    }
    scroll_cue(f, area, d.model_top, count);
}

// "Mouse missing or experimental? Help add your mouse", right-aligned;
// the question is left out when it does not fit.
void report_hint(Frame& f, Rect r) {
    constexpr Size SIZE = Size::Caption;
    const std::string_view link = tr(T::HelpAddMouse);
    const float link_w = std::min(text_w(link, SIZE) + 20.0f, r.w);
    const Rect lr = Rect::new_(r.x + r.w - link_w, r.y, link_w, r.h);
    const bool hot = f.button(act::ReportOpen{}, lr);
    if (hot) {
        f.g.fill(lr, R_CTRL, th().hover);
    }
    f.g.text(link, Rect::new_(lr.x + 8.0f, lr.y, lr.w - 16.0f, lr.h), SIZE, Weight::Semibold, Align::Right, th().accent);

    const std::string_view hint = tr(T::MissingMouse);
    const float room = r.w - link_w;
    if (text_w(hint, SIZE) > room) {
        return;
    }
    f.g.text(hint, Rect::new_(r.x, r.y, room, r.h), SIZE, Weight::Normal, Align::Right, th().muted);
}

// The picked model's support level; for auto-detect, experimental and
// "other" entries also a way to get the mouse supported.
void support_line(Frame& f, const Detect& d, Rect r) {
    constexpr Size SIZE = Size::Caption;
    if (d.model >= d.models.size()) {
        return;
    }
    const DetectRow& m = d.models[d.model];
    const Color color = badge_color(m.kind);
    dot(f.g, r.x + 4.0f, r.y + r.h / 2.0f, 4.0f, color);
    const float badge_w = text_w(m.badge, SIZE) + 12.0f;
    f.g.text(m.badge, Rect::new_(r.x + 14.0f, r.y, badge_w, r.h), SIZE, Weight::Semibold, Align::Left, color);
    if (m.kind != Badge::Warn && m.kind != Badge::Muted) {
        return;
    }
    const float x = r.x + 14.0f + badge_w + 12.0f;
    report_hint(f, Rect::new_(x, r.y, r.x + r.w - x, r.h));
}

// Step 2: brand and model lists, the picked model's support below.
void list_step(Frame& f, const Detect& d, const Layout& l) {
    const Rect inner = l.inner;
    if (d.found.empty()) {
        const Rect r = Rect::new_(inner.x, inner.y + 36.0f, inner.w, 18.0f);
        f.g.text(tr(T::NoMouse), r, Size::Caption, Weight::Normal, Align::Left, th().muted);
    }
    f.caption_in(tr(T::BrandCaption), l.brands.x, l.brands.y - 22.0f, l.brands.w);
    f.caption_in(tr(T::ModelCaption), l.models.x, l.models.y - 22.0f, l.models.w);
    brand_list(f, d, l.brands);
    model_list(f, d, l.models);
    if (d.keys) {
        // Which list the arrow keys move in.
        constexpr float OFF = 3.0f;
        const Rect r = d.pane == Pane::Brands ? l.brands : l.models;
        const Rect ring = Rect::new_(r.x - OFF, r.y - OFF, r.w + 2.0f * OFF, r.h + 2.0f * OFF);
        f.g.stroke(ring, R_CTRL + OFF, 2.0f, th().accent);
    }
    const float y = l.models.y + l.models.h + 10.0f;
    support_line(f, d, Rect::new_(inner.x, y, inner.w, SUPPORT_H));
}

// Top right, where the "Help add your mouse" dialog shows its step: the
// rows are the last list and the one "Change mouse" started is on its way.
void refetch_note(Frame& f, const Detect& d, Rect inner) {
    if (!d.refetching) {
        return;
    }
    const std::string_view label = tr(T::DetectRefetching);
    const float w = text_w(label, Size::Caption);
    f.g.text(label, Rect::new_(inner.x + inner.w - w, inner.y + 4.0f, w, 20.0f), Size::Caption, Weight::Normal, Align::Right, th().muted);
}

// While the first list of mice is on its thread: the caption the "Help add
// your mouse" dialog shows in the same situation, and nothing but Cancel.
void searching_step(Frame& f, Rect inner) {
    f.g.text(tr(T::ReportFinding), Rect::new_(inner.x, inner.y + 44.0f, inner.w, 22.0f), Size::Body, Weight::Normal, Align::Left, th().muted);
    const float by = inner.y + inner.h - BTN_H;
    f.push_button(act::DetectCancel{}, Rect::new_(inner.x + inner.w - CANCEL_W, by, CANCEL_W, BTN_H), tr(T::Cancel), true);
}

// Buttons: "‹ Back" on step 2 when step 1 exists; Cancel, Use.
void buttons(Frame& f, const Detect& d, Rect inner) {
    const float by = inner.y + inner.h - BTN_H;
    if (d.step == DetectStep::List && !d.found.empty()) {
        const std::string_view label = tr(T::BackToDetected);
        const Rect back = Rect::new_(inner.x, by, text_w(label, Size::Body) + BACK_PAD, BTN_H);
        f.glyph_button(act::DetectBack{}, back, label, Glyph::ChevronLeft, Place::Lead);
    }
    const Rect use_btn = Rect::new_(inner.x + inner.w - USE_W, by, USE_W, BTN_H);
    f.push_button(act::DetectCancel{}, Rect::new_(use_btn.x - 10.0f - CANCEL_W, by, CANCEL_W, BTN_H), tr(T::Cancel), false);
    // Step 1 needs a pick first.
    if (d.step == DetectStep::Found && !d.chip) {
        f.dead_button(use_btn, tr(T::UseMouse));
        return;
    }
    f.push_button(act::DetectUse{}, use_btn, tr(T::UseMouse), true);
}

} // namespace

void detect_dialog(Frame& f, const Detect& d) {
    const Layout l = layout();
    f.g.fill(Rect::new_(0.0f, 0.0f, WIDTH, HEIGHT), 0.0f, th().scrim);
    f.g.fill(l.dlg, RADIUS, th().card_hi);
    f.g.stroke(l.dlg, RADIUS, 1.0f, th().border);

    const Rect inner = l.inner;
    f.g.text(tr(T::DetectTitle), Rect::new_(inner.x, inner.y, inner.w, 28.0f), Size::Subtitle, Weight::Bold, Align::Left, th().text);
    switch (d.step) {
    case DetectStep::Searching:
        searching_step(f, inner);
        break;
    case DetectStep::Found:
        found_step(f, d, inner);
        refetch_note(f, d, inner);
        buttons(f, d, inner);
        break;
    case DetectStep::List:
        list_step(f, d, l);
        refetch_note(f, d, inner);
        buttons(f, d, inner);
        break;
    }
}

// New-mouse offer over the title row: mouse icon, name with its support
// badge, "Not now" and "Switch".
void banner(Frame& f, const Banner& b) {
    constexpr float BAR_TOP = 12.0f;
    constexpr float H = 48.0f;
    constexpr float BAR_BTN_H = 32.0f;
    constexpr float BTN_GAP = 8.0f;
    const Rect r = Rect::new_(X0, BAR_TOP, CW, H);
    f.g.fill(r, RADIUS, th().card_hi);
    f.g.stroke(r, RADIUS, 1.0f, th().accent);
    icon(f.g, Page::Buttons, r.x + 14.0f, r.y + (H - 20.0f) / 2.0f, th().accent);

    // Buttons from the right: Switch (primary), then Not now.
    const float by = r.y + (H - BAR_BTN_H) / 2.0f;
    const float switch_w = text_w(tr(T::SwitchMouse), Size::Body) + 32.0f;
    const float later_w = text_w(tr(T::NotNow), Size::Body) + 32.0f;
    const Rect switch_ = Rect::new_(r.x + r.w - 8.0f - switch_w, by, switch_w, BAR_BTN_H);
    const Rect later = Rect::new_(switch_.x - BTN_GAP - later_w, by, later_w, BAR_BTN_H);
    f.push_button(act::BannerDismiss{}, later, tr(T::NotNow), false);
    f.push_button(act::BannerSwitch{}, switch_, tr(T::SwitchMouse), true);

    // Text: what was connected on top, its support badge below.
    const float text_x = r.x + 44.0f;
    const float room = later.x - 12.0f - text_x;
    const std::string title = fill(tr(T::NewMouseBanner), {b.name});
    f.g.text(title, Rect::new_(text_x, r.y + 5.0f, room, 20.0f), Size::Body, Weight::Semibold, Align::Left, th().text);
    f.g.text(b.badge, Rect::new_(text_x, r.y + 25.0f, room, 18.0f), Size::Caption, Weight::Semibold, Align::Left, badge_color(b.kind));
}

// "Whisker needs permission to access the mouse  [Copy command]" over
// the title row, in the warning colour.
void access_banner(Frame& f) {
    constexpr float BAR_TOP = 12.0f;
    constexpr float H = 48.0f;
    constexpr float BAR_BTN_H = 32.0f;
    // Room for the semibold label, measured at normal weight.
    constexpr float BTN_PAD = 48.0f;
    const Rect r = Rect::new_(X0, BAR_TOP, CW, H);
    f.g.fill(r, RADIUS, th().card_hi);
    f.g.stroke(r, RADIUS, 1.0f, th().warn);

    const float btn_w = text_w(tr(T::CopyCommand), Size::Body) + BTN_PAD;
    const Rect btn = Rect::new_(r.x + r.w - 8.0f - btn_w, r.y + (H - BAR_BTN_H) / 2.0f, btn_w, BAR_BTN_H);
    f.push_button(act::CopyCommand{}, btn, tr(T::CopyCommand), true);

    // What is missing on top, what to do below; no icon: the text needs the room.
    const float text_x = r.x + 16.0f;
    const float room = btn.x - 12.0f - text_x;
    f.g.text(tr(T::AccessNeeded), Rect::new_(text_x, r.y + 5.0f, room, 20.0f), Size::Body, Weight::Semibold, Align::Left, th().text);
    f.g.text(tr(T::AccessSteps), Rect::new_(text_x, r.y + 25.0f, room, 18.0f), Size::Caption, Weight::Normal, Align::Left, th().muted);
}

} // namespace view::device

#ifdef WHISKER_TESTS
#include "test.hpp"

namespace {

using namespace view::device;
using gfx::Rect;

TEST_CASE("scroll_cue_follows_hidden_rows") {
    CHECK(!more_below(0, LIST_ROWS));
    CHECK(more_below(0, LIST_ROWS + 1));
    CHECK(!more_below(1, LIST_ROWS + 1));

    // Thumb at the top, at the bottom, never shorter than THUMB_MIN.
    const Rect track = Rect::new_(0.0f, 10.0f, SCROLL_W, 200.0f);
    const size_t count = LIST_ROWS * 10;
    Rect t = thumb(track, 0, count);
    CHECK((std::pair(t.y, t.h) == std::pair(10.0f, THUMB_MIN)));
    t = thumb(track, count - LIST_ROWS, count);
    CHECK_EQ(t.y + t.h, 210.0f);
    // Nothing hidden: full track.
    CHECK_EQ(thumb(track, 0, LIST_ROWS).h, 200.0f);
}

} // namespace
#endif
