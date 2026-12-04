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
//   step 3: report text (scrolls), "Check settings" link above it
//           [Close]                       [Copy] [Open GitHub issue] [Send]
//   log:    the diagnostic log in the same view · [Close]  [Copy] [Send]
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
// Space between the text area's border and its lines.
constexpr float TEXT_PAD = 12.0f;
// `text_w` is an estimate: lines are wrapped a little early, so the
// platform never cuts one off.
constexpr float WRAP_MARGIN = 0.9f;

// Rust `s.lines()`: split at `\n`, a trailing `\r` dropped, no empty last line.
std::vector<std::string_view> lines(std::string_view s) {
    std::vector<std::string_view> out;
    while (!s.empty()) {
        const size_t at = s.find('\n');
        std::string_view line = s.substr(0, at);
        s = at == std::string_view::npos ? std::string_view{} : s.substr(at + 1);
        if (line.ends_with('\r')) {
            line.remove_suffix(1);
        }
        out.push_back(line);
    }
    return out;
}

// Rust `s.trim_end()` (ASCII whitespace is enough for report text).
std::string_view trim_end(std::string_view s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
        s.remove_suffix(1);
    }
    return s;
}

// `line` in pieces that fit, broken after a space where there is one.
template <class F>
std::vector<std::string> wrap(std::string_view line, const F& fits) {
    std::vector<std::string> out;
    std::string_view rest = line;
    while (!fits(rest)) {
        // Longest start that fits; one character at least, to move on.
        size_t end = 0;
        if (!rest.empty()) {
            utf8::next(rest, end);
        }
        for (size_t at = 0; at < rest.size();) {
            size_t next = at;
            utf8::next(rest, next);
            if (!fits(rest.substr(0, next))) {
                break;
            }
            end = next;
            at = next;
        }
        if (end >= rest.size()) {
            break;
        }
        // A word that ends right here stays whole; else back to the last space.
        size_t cut = end;
        if (rest.substr(end).starts_with(' ')) {
            cut = end + 1;
        } else {
            const size_t space = rest.substr(0, end).rfind(' ');
            if (space != std::string_view::npos && space > 0) {
                cut = space + 1;
            }
        }
        out.emplace_back(trim_end(rest.substr(0, cut)));
        rest = rest.substr(cut);
    }
    out.emplace_back(rest);
    return out;
}

} // namespace

std::vector<std::string> report_lines(std::string_view text) {
    const float room = (DLG_W - 2.0f * PAD - 2.0f * TEXT_PAD) * WRAP_MARGIN;
    const auto fits = [room](std::string_view s) { return text_w(s, Size::Caption) <= room; };
    std::vector<std::string> out;
    for (const std::string_view l : lines(text)) {
        for (std::string& piece : wrap(l, fits)) {
            out.push_back(std::move(piece));
        }
    }
    return out;
}

namespace {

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
            f.g.fill(Rect::new_(rr.x, rr.y + 9.0f, 3.0f, rr.h - 18.0f), 0.0f, th().accent);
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
    f.g.fill(Rect::new_(track.x, y, track.w, h), 0.0f, th().subtle);
}

// Under the text. Once sent: the report id, to stay (it is what the
// user quotes later), with a link that copies it; other notes move to
// the right. Before that: the last note, else where "Send" takes the text.
void status_line(Frame& f, const ReportView& r, Rect nr) {
    const gfx::Color color = r.note_bad ? th().bad : th().good;
    if (!r.sent) {
        if (r.note.empty()) {
            f.g.text(tr(T::SendHint), nr, Size::Caption, Weight::Normal, Align::Left, th().muted);
        } else {
            f.g.text(r.note, nr, Size::Caption, Weight::Semibold, Align::Left, color);
        }
        return;
    }

    const std::string sent = fill(tr(T::Sent), {*r.sent});
    f.g.text(sent, nr, Size::Caption, Weight::Semibold, Align::Left, th().good);
    text_link(f, act::ReportCopyId{}, tr(T::CopyId), nr.x + text_w(sent, Size::Caption) + 14.0f, nr.y);
    f.g.text(r.note, nr, Size::Caption, Weight::Semibold, Align::Right, color);
}

// Step 3: the report text, scrollable, and what to do with it.
void result(Frame& f, const ReportView& r, Rect body, float right, float by) {
    const T caption = r.kind == Kind::Log ? T::LogCaption : T::ReportCaption;
    f.caption_in(tr(caption), body.x, body.y, body.w);
    // Beside the caption: the button row is for what happens to the text.
    // Not while sending: the checks would change the text under way.
    if (r.can_check && r.sending != Sending::Busy) {
        const std::string_view label = tr(T::ReportCheck);
        text_link(f, act::ReportCheck{}, label, right - text_w(label, Size::Caption) - 4.0f, body.y - 2.0f);
    }
    const Rect area = Rect::new_(body.x, body.y + 22.0f, body.w, static_cast<float>(REPORT_ROWS) * LINE_H + 16.0f);
    f.g.fill(area, R_CTRL, th().card);
    f.g.stroke(area, R_CTRL, 1.0f, th().border);
    for (size_t k = 0; k < REPORT_ROWS && r.top + k < r.lines.size(); k++) {
        const Rect lr = Rect::new_(area.x + TEXT_PAD, area.y + 8.0f + static_cast<float>(k) * LINE_H, area.w - 2.0f * TEXT_PAD, LINE_H);
        f.g.text(r.lines[r.top + k], lr, Size::Caption, Weight::Normal, Align::Left, th().text);
    }
    scroll_bar(f, area, r.top, r.lines.size());
    status_line(f, r, Rect::new_(body.x, area.y + area.h + 6.0f, body.w, 18.0f));

    const std::string_view close = tr(T::Close);
    f.push_button(act::ReportClose{}, Rect::new_(body.x, by, btn_w(close), BTN_H), close, false);
    std::vector<std::pair<Act, std::string_view>> items = {{act::ReportCopy{}, tr(T::Copy)}};
    if (r.kind == Kind::Mouse) {
        items.emplace_back(act::ReportIssue{}, tr(T::ReportIssue));
    }
    // Last, so it is the primary button; gone once the text was sent.
    if (r.sending == Sending::Ready) {
        items.emplace_back(act::ReportSend{}, tr(T::Send));
    }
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
    // The log is also opened from Diagnostics, with no crash behind it.
    const T title = r.kind == Kind::Log ? T::Diagnostics : T::HelpAddMouse;
    f.g.text(tr(title), Rect::new_(inner.x, inner.y, inner.w - 160.0f, 28.0f), Size::Subtitle, Weight::Bold, Align::Left, th().text);
    int step = 1;
    if (r.step == Step::Reading) {
        step = 2;
    } else if (r.step == Step::Result || r.step == Step::Check) {
        step = 3;
    }
    // The log has no steps before it.
    if (r.kind == Kind::Mouse) {
        const std::string of = fill(tr(T::StepOf), {std::to_string(step), "3"});
        f.g.text(of, Rect::new_(inner.x + inner.w - 160.0f, inner.y + 4.0f, 160.0f, 20.0f), Size::Caption, Weight::Normal, Align::Right, th().muted);
    }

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

#ifdef WHISKER_TESTS
#include "test.hpp"

namespace {

using namespace view::report;
using Lines = std::vector<std::string>;

// Ten characters fit.
bool ten(std::string_view s) {
    return utf8::count(s) <= 10;
}

// Rust `v.concat()`.
std::string concat(const Lines& v) {
    std::string out;
    for (const std::string& s : v) {
        out += s;
    }
    return out;
}

// Rust `s.replace(' ', "")`.
std::string no_spaces(std::string_view s) {
    std::string out;
    for (const char c : s) {
        if (c != ' ') {
            out.push_back(c);
        }
    }
    return out;
}

TEST_CASE("long_lines_wrap_so_all_of_the_text_is_seen") {
    CHECK((wrap("short", ten) == Lines{"short"}));
    CHECK((wrap("", ten) == Lines{""}));
    // After a space where there is one.
    CHECK((wrap("mice in 38 ms: none", ten) == Lines{"mice in 38", "ms: none"}));
    // No space: cut where it must be.
    CHECK((wrap("0123456789ABCDEF", ten) == Lines{"0123456789", "ABCDEF"}));
    // Nothing is lost.
    const std::string_view line = "features (index:id): 00:0000, 01:0001, 02:0003";
    CHECK_EQ(no_spaces(concat(wrap(line, ten))), no_spaces(line));
}

TEST_CASE("wrapping_ends_even_when_nothing_fits") {
    CHECK((wrap("ab", [](std::string_view) { return false; }) == Lines{"a", "b"}));
}

TEST_CASE("report_lines_keep_short_lines_and_blank_ones") {
    CHECK((report_lines("### Title\n\n- one") == Lines{"### Title", "", "- one"}));
    const std::string long_(400, 'x');
    CHECK(report_lines(long_).size() > 1);
}

} // namespace
#endif
