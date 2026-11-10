// "Help add your mouse" dialog: pick a connected mouse, read it, show the
// report; optional guided checks for experimental drivers.
//
//  +--------------------------------------------------------------+
//  | Help add your mouse                           Step 1 of 3    |
//  | Whisker reads what the mouse reports about itself …          |
//  | CONNECTED MICE                                               |
//  |  ▌ Acme Glide          1234:5678 · USB                       |
//  |    SSCYPL Receiver     248A:5B2F · USB · current             |
//  |                                  [Cancel] [Read details]     |
//  +--------------------------------------------------------------+
//   step 3: report text (scrolls) · [Close] [Check settings] [Copy] [Open GitHub issue]
//   check:  question, value · [Cancel checks] [Skip] [No] [Yes]
#include "view/report.hpp"

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "gfx.hpp"
#include "i18n.hpp"
#include "util.hpp"
#include "view/internal.hpp"

namespace view::report {

using gfx::Align;
using gfx::Rect;
using gfx::Size;
using gfx::Weight;
using i18n::fill;
using i18n::T;
using i18n::tr;

namespace {

constexpr float DLG_W = 720.0f;
constexpr float DLG_H = 500.0f;
constexpr float PAD = 24.0f;
constexpr float BTN_H = 36.0f;
constexpr float ROW_H = 40.0f;
constexpr float LINE_H = 17.0f;
constexpr float BTN_GAP = 10.0f;

Rect dialog_rect() {
    return Rect::new_((WIDTH - DLG_W) / 2.0f, (HEIGHT - DLG_H) / 2.0f, DLG_W, DLG_H);
}

// Button width for its label.
float btn_w(std::string_view label) {
    return text_w(label, Size::Body) + 36.0f;
}

// Buttons right-aligned from the right edge; the last one is primary.
void button_row(Frame& f, float right, float y, const std::vector<std::pair<Act, std::string_view>>& items) {
    float x = right;
    for (size_t k = items.size(); k-- > 0;) {
        const auto& [act, label] = items[k];
        const float w = btn_w(label);
        x -= w;
        f.push_button(act, Rect::new_(x, y, w, BTN_H), label, k == items.size() - 1);
        x -= BTN_GAP;
    }
}

// Step 1: intro and the connected mice.
void pick(Frame& f, const ReportView& r, Rect body, float right, float by) {
    f.g.text(tr(T::ReportIntro), Rect::new_(body.x, body.y, body.w, 40.0f), Size::Body, Weight::Normal, Align::Wrap, th().muted);
    f.caption_in(tr(T::ReportPickCaption), body.x, body.y + 56.0f, body.w);

    const float top = body.y + 78.0f;
    if (r.rows.empty()) {
        f.g.text(tr(T::ReportNoMouse), Rect::new_(body.x, top, body.w, 40.0f), Size::Body, Weight::Normal, Align::Wrap, th().muted);
        button_row(f, right, by, {{act::ReportClose{}, tr(T::Cancel)}, {act::ReportOpen{}, tr(T::SearchAgain)}});
        return;
    }
    // Longer lists follow the selection (arrow keys, wheel).
    const size_t first = util::saturating_sub(r.sel, PICK_ROWS - 1);
    for (size_t k = first; k < r.rows.size() && k < first + PICK_ROWS; k++) {
        const PickRow& row = r.rows[k];
        const Rect rr = Rect::new_(body.x, top + static_cast<float>(k - first) * ROW_H, body.w, ROW_H - 4.0f);
        const bool sel = k == r.sel;
        const bool hot = f.button(act::ReportSel{k}, rr);
        if (sel || hot) {
            f.g.fill(rr, R_CTRL, sel ? th().accent_soft : th().hover);
        }
        if (sel) {
            f.g.fill(Rect::new_(rr.x, rr.y + 9.0f, 3.0f, rr.h - 18.0f), 1.5f, th().accent);
        }
        const Weight weight = sel ? Weight::Semibold : Weight::Normal;
        const float half = (rr.w - 28.0f) / 2.0f;
        f.g.text(row.title, Rect::new_(rr.x + 14.0f, rr.y, half, rr.h), Size::Body, weight, Align::Left, th().text);
        f.g.text(row.sub, Rect::new_(rr.x + 14.0f + half, rr.y, half, rr.h), Size::Caption, Weight::Normal, Align::Right, th().muted);
    }
    button_row(f, right, by, {{act::ReportClose{}, tr(T::Cancel)}, {act::ReportRead{}, tr(T::ReportRead)}});
}

// Thin bar on the right of a report longer than the area.
void scroll_bar(Frame& f, Rect area, size_t top, size_t count) {
    if (count <= REPORT_ROWS) {
        return;
    }
    const Rect track = Rect::new_(area.x + area.w - 6.0f, area.y + 6.0f, 3.0f, area.h - 12.0f);
    const float h = track.h * static_cast<float>(REPORT_ROWS) / static_cast<float>(count);
    const float y = track.y + (track.h - h) * static_cast<float>(top) / static_cast<float>(count - REPORT_ROWS);
    f.g.fill(Rect::new_(track.x, y, track.w, h), 1.5f, th().subtle);
}

// Step 3: the report text, scrollable, and what to do with it.
void result(Frame& f, const ReportView& r, Rect body, float right, float by) {
    f.caption_in(tr(T::ReportCaption), body.x, body.y, body.w);
    const Rect area = Rect::new_(body.x, body.y + 22.0f, body.w, static_cast<float>(REPORT_ROWS) * LINE_H + 16.0f);
    f.g.fill(area, R_CTRL, th().card);
    f.g.stroke(area, R_CTRL, 1.0f, th().border);
    for (size_t k = 0; k < REPORT_ROWS && r.top + k < r.lines.size(); k++) {
        const Rect lr = Rect::new_(area.x + 12.0f, area.y + 8.0f + static_cast<float>(k) * LINE_H, area.w - 24.0f, LINE_H);
        f.g.text(r.lines[r.top + k], lr, Size::Caption, Weight::Normal, Align::Left, th().text);
    }
    scroll_bar(f, area, r.top, r.lines.size());
    if (!r.note.empty()) {
        const Rect nr = Rect::new_(body.x, area.y + area.h + 6.0f, body.w, 18.0f);
        f.g.text(r.note, nr, Size::Caption, Weight::Semibold, Align::Left, th().good);
    }

    std::vector<std::pair<Act, std::string_view>> items = {{act::ReportClose{}, tr(T::Close)}};
    if (r.can_check) {
        items.emplace_back(act::ReportCheck{}, tr(T::ReportCheck));
    }
    items.emplace_back(act::ReportCopy{}, tr(T::Copy));
    items.emplace_back(act::ReportIssue{}, tr(T::ReportIssue));
    button_row(f, right, by, items);
}

// A guided check: what changed, the question, the answers.
void check(Frame& f, const ReportView& r, Rect body, float right, float by) {
    if (!r.check) {
        return;
    }
    const CheckView& c = *r.check;
    f.g.text(tr(T::CheckIntro), Rect::new_(body.x, body.y, body.w, 40.0f), Size::Body, Weight::Normal, Align::Wrap, th().muted);
    const Rect card = Rect::new_(body.x, body.y + 56.0f, body.w, 176.0f);
    f.card(card);
    const Rect inner = card.inset(20.0f);
    f.caption_in(c.title, inner.x, inner.y, inner.w);
    f.g.text(c.question, Rect::new_(inner.x, inner.y + 24.0f, inner.w, 74.0f), Size::Large, Weight::Semibold, Align::Wrap, th().text);
    f.g.text(c.value, Rect::new_(inner.x, inner.y + 106.0f, inner.w, 22.0f), Size::Body, Weight::Normal, Align::Left, th().accent);

    const std::string_view cancel = tr(T::CheckCancel);
    f.push_button(act::ReportCancelChecks{}, Rect::new_(body.x, by, btn_w(cancel), BTN_H), cancel, false);
    const std::pair<Act, std::string_view> skip = {act::ReportAnswer{Answer::Skip}, tr(T::Skip)};
    switch (c.ask) {
    case Ask::YesNo:
        button_row(f, right, by, {skip, {act::ReportAnswer{Answer::No}, tr(T::No)}, {act::ReportAnswer{Answer::Yes}, tr(T::Yes)}});
        return;
    case Ask::Measure:
        button_row(f, right, by, {skip, {act::ReportAnswer{Answer::Done}, tr(T::Done)}});
        return;
    }
}

} // namespace

void report_dialog(Frame& f, const ReportView& r) {
    const Rect d = dialog_rect();
    f.g.fill(Rect::new_(0.0f, 0.0f, WIDTH, HEIGHT), 0.0f, th().scrim);
    f.g.fill(d, RADIUS, th().card_hi);
    f.g.stroke(d, RADIUS, 1.0f, th().border);

    const Rect inner = d.inset(PAD);
    f.g.text(tr(T::HelpAddMouse), Rect::new_(inner.x, inner.y, inner.w - 160.0f, 28.0f), Size::Subtitle, Weight::Bold, Align::Left, th().text);
    int step = 1;
    if (r.step == Step::Reading) {
        step = 2;
    } else if (r.step == Step::Result || r.step == Step::Check) {
        step = 3;
    }
    const std::string of = fill(tr(T::StepOf), {std::to_string(step), "3"});
    f.g.text(of, Rect::new_(inner.x + inner.w - 160.0f, inner.y + 4.0f, 160.0f, 20.0f), Size::Caption, Weight::Normal, Align::Right, th().muted);

    const Rect body = Rect::new_(inner.x, inner.y + 40.0f, inner.w, inner.h - 40.0f - BTN_H - 16.0f);
    const float by = d.y + d.h - PAD - BTN_H;
    const float right = inner.x + inner.w;
    switch (r.step) {
    case Step::Finding:
    case Step::Reading: {
        const T t = r.step == Step::Finding ? T::ReportFinding : T::ReportReading;
        f.g.text(tr(t), Rect::new_(body.x, body.y, body.w, 22.0f), Size::Body, Weight::Normal, Align::Left, th().muted);
        button_row(f, right, by, {{act::ReportClose{}, tr(T::Cancel)}});
        return;
    }
    case Step::Pick:
        pick(f, r, body, right, by);
        return;
    case Step::Result:
        result(f, r, body, right, by);
        return;
    case Step::Check:
        check(f, r, body, right, by);
        return;
    }
}

bool report_at(float x, float y) {
    return dialog_rect().contains(x, y);
}

} // namespace view::report
