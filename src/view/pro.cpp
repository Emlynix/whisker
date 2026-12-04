// Pages of the PRO version, as mock-ups: the open app shows that
// Whisker Pro has them, behind a veil that leaves the layout to guess
// and no text to read. The real pages live in the private Pro build.
//
// Texts here are English and fixed on purpose: they are placeholders,
// translated when the feature behind them exists.
//
//  PROFILES                               OVERLAY [PRO]
//  (the free page, `view::profiles`)      [x] Show overlay in games
//                                         +- preview --------------------+
//                                         +- Style / Shows / Position ---+
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "gfx.hpp"
#include "i18n.hpp"
#include "util.hpp"
#include "view/internal.hpp"

namespace view::pro {

using gfx::Align;
using gfx::Color;
using gfx::Rect;
using gfx::Size;
using gfx::Weight;
using i18n::T;
using i18n::tr;

namespace {

constexpr float BTN_H = 28.0f;
constexpr float CHECK = 14.0f;

// Mock controls are numbered only so each has its own hover.
Act mock(uint8_t id) {
    return act::Mock{id};
}

// Covers a mock-up drawn in `area` with a grid of bars of `ground`, so
// only a dot of every cell shows through: shapes, no readable text.
// The controls under it, added since `hits`, take no press.
//
//  ███ ███ ███
//  ███ ███ ███      BAR wide bars, GAP between them
//
//  ███ ███ ███
void veil(Frame& f, Rect area, Color ground, size_t hits) {
    constexpr float BAR = 2.0f;
    constexpr float GAP = 2.0f;
    if (f.hits.size() > hits) {
        f.hits.resize(hits);
    }
    float x = area.x;
    while (x < area.x + area.w) {
        f.g.fill(Rect::new_(x, area.y, std::min(BAR, area.x + area.w - x), area.h), 0.0f, ground);
        x += BAR + GAP;
    }
    float y = area.y;
    while (y < area.y + area.h) {
        f.g.fill(Rect::new_(area.x, y, area.w, std::min(BAR, area.y + area.h - y)), 0.0f, ground);
        y += BAR + GAP;
    }
}

// A checkbox with its label; pressing it does nothing.
void check(Frame& f, uint8_t id, float x, float y, float w, std::string_view label, bool on, bool live) {
    check_box(f, mock(id), x, y, w, label, on, live);
}

} // namespace

void check_box(Frame& f, Act act, float x, float y, float w, std::string_view label, bool on, bool live) {
    constexpr uint8_t DIMMED = 0x73;
    const uint8_t alpha = live ? 0xff : DIMMED;
    const Rect r = Rect::new_(x, y, w, 22.0f);
    const bool hot = live && f.button(act, r);
    const Rect b = Rect::new_(x, y + (22.0f - CHECK) / 2.0f, CHECK, CHECK);
    if (on) {
        f.g.fill(b, 0.0f, Color{th().acc_fill._0, alpha});
        glyph(f.g, Glyph::Check, b.x + CHECK / 2.0f, b.y + CHECK / 2.0f, Color{th().acc_on._0, alpha});
    } else {
        f.g.fill(b, 0.0f, Color{th().input._0, alpha});
        f.g.stroke(b, 0.0f, 1.0f, Color{hot ? th().acc._0 : th().line2._0, alpha});
    }
    const Color ink = live ? th().text : th().muted;
    f.g.text(label, Rect::new_(x + CHECK + 10.0f, y, w - CHECK - 10.0f, 22.0f), Size::Body, Weight::Normal, Align::Left, Color{ink._0, alpha});
}

float key_cap(Frame& f, float x, float y, std::string_view label) {
    const float w = text_w(label, Size::Key) + 12.0f;
    const Rect r = Rect::new_(x, y, w, 20.0f);
    f.g.fill(r, 0.0f, th().input);
    f.g.stroke(r, 0.0f, 1.0f, th().line2);
    f.g.fill(Rect::new_(r.x, r.y + r.h - 2.0f, r.w, 2.0f), 0.0f, th().line2);
    f.g.text(label, Rect::new_(r.x, r.y - 1.0f, r.w, r.h), Size::Key, Weight::Semibold, Align::Center, th().text);
    return w;
}

void overlay_page(Frame& f) {
    constexpr float PREVIEW_H = 84.0f;
    constexpr Color PREVIEW_BG = Color::rgb(0x1c2026);
    constexpr Color PREVIEW_INK = Color::rgb(0xededed);
    constexpr float CELL_H = 28.0f;
    constexpr std::array<std::pair<std::string_view, bool>, 6> SHOWS = {{
        {"Clicks per second", true},
        {"Polling rate", true},
        {"Battery", true},
        {"DPI", true},
        {"Acceleration graph", false},
        {"Speed graph", false},
    }};
    float y = TOP;
    const size_t hits = f.hits.size();

    // One row above the preview: the switch and the hotkey.
    check(f, 40, X0, y, 260.0f, "Show overlay in games", true, true);
    constexpr std::string_view KEY = "Ctrl+Shift+O";
    const float key_w = text_w(KEY, Size::Key) + 12.0f;
    key_cap(f, X0 + CW - key_w, y + 1.0f, KEY);
    f.g.text("Toggle in game", Rect::new_(X0, y, CW - key_w - 8.0f, 22.0f), Size::Caption, Weight::Normal, Align::Right, th().muted);
    y += 22.0f + 10.0f;

    // The overlay as it would sit in a game: one line, top right.
    const Rect preview = Rect::new_(X0, y, CW, PREVIEW_H);
    f.g.fill(preview, 0.0f, PREVIEW_BG);
    f.g.stroke(preview, 0.0f, 1.0f, th().line2);
    const std::string_view sample = "7 CPS · 500 Hz · 78 % · 2400 DPI";
    f.g.text(sample, Rect::new_(preview.x, preview.y + 10.0f, preview.w - 12.0f, 18.0f), Size::Fine, Weight::Semibold, Align::Right, PREVIEW_INK);
    const Rect caption = Rect::new_(preview.x + 12.0f, preview.y + PREVIEW_H - 24.0f, 300.0f, 16.0f);
    f.g.text("Preview · sample data", caption, Size::Caption, Weight::Normal, Align::Left, Color{PREVIEW_INK._0, 0x8c});
    y += PREVIEW_H + PANEL_GAP;

    const SettingRow style = {.title = "Style", .desc = "Minimal is one line, like an FPS counter.", .control_h = SEGMENT_H};
    const SettingRow shows = {.title = "Shows", .desc = "In this order. Drag to reorder.", .control_h = CELL_H * 3.0f};
    const SettingRow place = {.title = "Position and size", .desc = "", .control_h = 50.0f};
    const Rect panel = Rect::new_(X0, y, CW, style.height(CW) + shows.height(CW) + place.height(CW));
    f.card(panel);

    Rect c = f.row(panel.x, y, CW, style, RowPlace::First);
    std::vector<Segment> styles;
    constexpr std::array<std::string_view, 3> STYLE_NAMES = {"Minimal", "Compact", "Full"};
    for (size_t k = 0; k < STYLE_NAMES.size(); k++) {
        styles.push_back(Segment::new_(mock(static_cast<uint8_t>(50 + k)), std::string(STYLE_NAMES[k]), k == 0));
    }
    f.segments(c, styles);
    y += style.height(CW);

    // What the overlay shows: a bordered two-column list.
    c = f.row(panel.x, y, CW, shows, RowPlace::Next);
    f.g.stroke(Rect::new_(c.x, c.y, c.w, CELL_H * 3.0f), 0.0f, 1.0f, th().line);
    f.g.fill(Rect::new_(c.x + c.w / 2.0f, c.y, 1.0f, CELL_H * 3.0f), 0.0f, th().line);
    for (size_t k = 0; k < SHOWS.size(); k++) {
        const auto [name, on] = SHOWS[k];
        const float col = static_cast<float>(k % 2), row = static_cast<float>(k / 2);
        const float cx = c.x + col * c.w / 2.0f, cy = c.y + row * CELL_H;
        if (row > 0.0f) {
            f.g.fill(Rect::new_(cx, cy, c.w / 2.0f, 1.0f), 0.0f, th().line);
        }
        // Drag handle: two columns of three dots.
        for (int dot = 0; dot < 6; dot++) {
            const float dx = static_cast<float>(dot % 2) * 4.0f, dy = static_cast<float>(dot / 2) * 4.0f;
            f.g.fill(Rect::new_(cx + 8.0f + dx, cy + 9.0f + dy, 2.0f, 2.0f), 0.0f, th().line2);
        }
        check(f, static_cast<uint8_t>(60 + k), cx + 24.0f, cy + 3.0f, c.w / 2.0f - 30.0f, name, on, true);
    }
    y += shows.height(CW);

    // Corner of the screen and scale.
    c = f.row(panel.x, y, CW, place, RowPlace::Next);
    constexpr float CORNER = 22.0f;
    constexpr float SCALE_CELL = 58.0f;
    constexpr size_t SELECTED_CORNER = 1;
    f.g.stroke(Rect::new_(c.x, c.y, 2.0f * CORNER + 9.0f, 2.0f * CORNER + 9.0f), 0.0f, 1.0f, th().line2);
    for (size_t k = 0; k < 4; k++) {
        const Rect r = Rect::new_(c.x + 3.0f + static_cast<float>(k % 2) * (CORNER + 3.0f), c.y + 3.0f + static_cast<float>(k / 2) * (CORNER + 3.0f),
                                  CORNER, CORNER);
        const bool hot = f.button(mock(static_cast<uint8_t>(70 + k)), r);
        if (k == SELECTED_CORNER) {
            f.g.fill(r, 0.0f, th().acc_fill);
        } else {
            f.g.fill(r, 0.0f, hot ? th().sel : th().input);
            f.g.stroke(r, 0.0f, 1.0f, th().line2);
        }
    }
    std::vector<Segment> scales;
    constexpr std::array<int, 4> SCALES = {100, 125, 150, 200};
    for (size_t k = 0; k < SCALES.size(); k++) {
        scales.push_back(Segment::new_(mock(static_cast<uint8_t>(80 + k)), util::format("%d %%", SCALES[k]), k == 1));
    }
    f.segments(Rect::new_(c.x + 2.0f * CORNER + 9.0f + 16.0f, c.y + 10.0f, SCALE_CELL * 4.0f, SEGMENT_H), scales);

    // Veiled, with the reason in a plate over the middle.
    constexpr float PLATE_H = 44.0f;
    const Rect page = Rect::new_(X0, TOP, CW, panel.y + panel.h - TOP);
    veil(f, page, th().bg, hits);
    const std::string_view note = tr(T::ProOnly);
    const float plate_w = text_w(note, Size::Body) + 2.0f * PANEL_PAD + 40.0f;
    const Rect plate = Rect::new_(page.x + (page.w - plate_w) / 2.0f, page.y + (page.h - PLATE_H) / 2.0f, plate_w, PLATE_H);
    f.card(plate);
    const float tag_w = pro_tag(f, plate.x + PANEL_PAD, plate.y + (PLATE_H - 16.0f) / 2.0f);
    f.g.text(note, Rect::new_(plate.x + PANEL_PAD + tag_w + 10.0f, plate.y, plate.w, PLATE_H), Size::Body, Weight::Normal, Align::Left, th().text);
}

float backup_panel(Frame& f, float y) {
    constexpr std::string_view TITLE = "Backup & sync";
    constexpr float ROW = 40.0f;
    const Rect panel = Rect::new_(X0, y, CW, PANEL_HEAD + ROW);
    const Rect body = f.panel(panel, TITLE);
    pro_tag(f, panel.x + PANEL_PAD + text_w(TITLE, Size::Body) + 10.0f, panel.y + (PANEL_HEAD - 16.0f) / 2.0f);
    f.panel_note(panel, tr(T::ProOnly));
    const size_t hits = f.hits.size();

    check(f, 130, body.x + PANEL_PAD, body.y + (ROW - 22.0f) / 2.0f, 200.0f, "Sync automatically", false, true);
    // Buttons from the right: the file ones, then "Sync now".
    float right = body.x + body.w - PANEL_PAD;
    constexpr std::array<std::string_view, 3> LABELS = {"Import…", "Export…", "Sync now"};
    for (size_t k = 0; k < LABELS.size(); k++) {
        const float w = text_w(LABELS[k], Size::Body) + 26.0f;
        right -= w;
        f.push_button(mock(static_cast<uint8_t>(131 + k)), Rect::new_(right, body.y + (ROW - BTN_H) / 2.0f, w, BTN_H), LABELS[k], false);
        right -= 6.0f;
    }
    veil(f, Rect::new_(body.x + 1.0f, body.y, body.w - 2.0f, body.h - 1.0f), th().panel, hits);
    return panel.y + panel.h;
}

} // namespace view::pro
