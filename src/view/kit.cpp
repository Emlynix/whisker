// Drawing kit of an attached edition (`crate::edition`): the controls
// of the pages, handed out through a narrow public face. A page drawn
// with it looks like the built-in ones and cannot reach the rest of
// the view.
//
//  edition page  ->  Ui (this file)  ->  Frame (private)  ->  Gfx
//  control id u16 ->  Act::Ext(id)   ->  hit of the frame
#include "view/kit.hpp"

#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "edition.hpp"
#include "gfx.hpp"
#include "view/internal.hpp"

namespace view::kit {

using gfx::Align;
using gfx::Color;
using gfx::Rect;
using gfx::Size;
using gfx::Weight;

namespace {

// Space kept free above the status bar.
constexpr float BOTTOM_PAD = 12.0f;

SettingRow inner(const Row& r) {
    return SettingRow{.title = r.title, .desc = r.desc, .control_h = r.control_h};
}

} // namespace

Palette palette() {
    const theme::Theme& t = th();
    return Palette{
        .bg = t.bg,
        .panel = t.panel,
        .sel = t.sel,
        .line = t.line,
        .line2 = t.line2,
        .text = t.text,
        .muted = t.muted,
        .acc = t.acc,
        .acc_fill = t.acc_fill,
        .acc_on = t.acc_on,
        .acc_soft = t.acc_soft,
        .input = t.input,
        .track = t.track,
        .ok = t.ok,
        .warn = t.warn,
        .bad = t.bad,
    };
}

float text_w(std::string_view text, Size size) {
    return view::text_w(text, size);
}

float Row::height(float w) const {
    return inner(*this).height(w);
}

Rect Ui::area() const {
    return Rect::new_(X0, TOP, CW, PAGE_H - TOP - BOTTOM_PAD);
}

bool Ui::hit(uint16_t id, Rect r) {
    return f_->button(act::Ext{id}, r);
}

void Ui::text(std::string_view s, Rect r, Size size, Weight weight, Align align, Color c) {
    f_->g.text(s, r, size, weight, align, c);
}

void Ui::fill(Rect r, Color c) {
    f_->g.fill(r, 0.0f, c);
}

void Ui::stroke(Rect r, Color c) {
    f_->g.stroke(r, 0.0f, 1.0f, c);
}

void Ui::polyline(std::span<const std::pair<float, float>> pts, float width, Color c) {
    f_->g.polyline(pts, width, c);
}

void Ui::card(Rect r) {
    f_->card(r);
}

Rect Ui::panel(Rect r, std::string_view title) {
    return f_->panel(r, title);
}

void Ui::panel_note(Rect r, std::string_view note) {
    f_->panel_note(r, note);
}

Rect Ui::row(float x, float y, float w, const Row& row, Order order) {
    const RowPlace place = order == Order::First ? RowPlace::First : RowPlace::Next;
    return f_->row(x, y, w, inner(row), place);
}

void Ui::segments(Rect r, std::span<const Choice> items) {
    std::vector<Segment> cells;
    cells.reserve(items.size());
    for (const Choice& c : items) {
        cells.push_back(Segment::new_(act::Ext{c.id}, c.label, c.selected));
    }
    f_->segments(r, cells);
}

void Ui::check(uint16_t id, float x, float y, float w, std::string_view label, Mark mark) {
    pro::check_box(*f_, act::Ext{id}, x, y, w, label, mark == Mark::On, true);
}

void Ui::button(uint16_t id, Rect r, std::string_view label, Rank rank) {
    f_->push_button(act::Ext{id}, r, label, rank == Rank::Primary);
}

void Ui::dead_button(Rect r, std::string_view label) {
    f_->dead_button(r, label);
}

float Ui::link(uint16_t id, std::string_view label, float x, float y) {
    return text_link(*f_, act::Ext{id}, label, x, y);
}

float Ui::key_cap(float x, float y, std::string_view label) {
    return pro::key_cap(*f_, x, y, label);
}

float Ui::pro_tag(float x, float y) {
    return view::pro_tag(*f_, x, y);
}

bool page(Frame& f) {
    return edition::with([&](edition::Edition& e) {
               Ui ui(f);
               e.page(ui);
           })
        .has_value();
}

} // namespace view::kit
