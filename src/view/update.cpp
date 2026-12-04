// New version: status bar notice, the update dialog, the About row and
// the Settings switch.
//
//  status bar:  ● Version 0.9.1 is available            ● Connected · 80 %
//  +--------------------------------------------------+
//  | Update available                                 |
//  | [logo] Whisker 0.9.1                 2026-11-20  |
//  |        Installed: 0.9.0                          |
//  | What's new                    Full release notes |
//  | +----------------------------------------------+ |
//  | | notes, plain text, at most NOTE_ROWS lines   | |
//  | +----------------------------------------------+ |
//  | Downloading and verifying… / error               |
//  | [Skip this version]             [Later] [Update] |
//  +--------------------------------------------------+
#include "view/update.hpp"

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "edition.hpp"
#include "gfx.hpp"
#include "i18n.hpp"
#include "whisker.hpp"
#include "util.hpp"
#include "view/internal.hpp"

namespace view::update {

using gfx::Align;
using gfx::Rect;
using gfx::Size;
using gfx::Weight;
using i18n::fill;
using i18n::T;
using i18n::tr;

namespace {

constexpr float DLG_W = 520.0f;
constexpr float DLG_H = 440.0f;
constexpr float PAD = 24.0f;
constexpr float BTN_H = 36.0f;
constexpr float BTN_GAP = 10.0f;
constexpr float LINE_H = 17.0f;
// Width the changelog wraps at (area minus its padding).
constexpr float NOTE_W = DLG_W - 2.0f * PAD - 24.0f;
constexpr std::string_view ELLIPSIS = "…";

// Rust `str::trim_end` (ASCII whitespace is enough here).
std::string_view trim_end(std::string_view s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
        s.remove_suffix(1);
    }
    return s;
}

// Changelog wrapped at the dialog width; runs of blank lines collapse
// to one, overlong words break anywhere.
std::vector<std::string> wrap_notes(std::string_view notes) {
    const auto fits = [](std::string_view s) { return text_w(s, Size::Caption) <= NOTE_W; };
    std::vector<std::string> lines;
    for (std::string_view para : util::split(util::trim(notes), '\n')) {
        para = trim_end(para);
        if (para.empty()) {
            if (!lines.empty() && !lines.back().empty()) {
                lines.emplace_back();
            }
            continue;
        }
        std::string line;
        for (std::string_view word : util::split(para, ' ')) {
            std::string joined = line.empty() ? std::string(word) : line + " " + std::string(word);
            if (fits(joined)) {
                line = std::move(joined);
                continue;
            }
            if (!line.empty()) {
                lines.push_back(std::exchange(line, std::string()));
            }
            // A word wider than the area (or CJK text): by characters.
            for (size_t i = 0; i < word.size();) {
                const size_t from = i;
                utf8::next(word, i);
                const std::string_view ch = word.substr(from, i - from);
                if (!fits(line + std::string(ch))) {
                    lines.push_back(std::exchange(line, std::string()));
                }
                line.append(ch);
            }
        }
        lines.push_back(std::move(line));
    }
    return lines;
}

// "Full release notes", right-aligned in `r`; opens the release page.
void full_notes(Frame& f, Rect r) {
    const std::string_view label = tr(T::FullNotes);
    const float w = std::min(text_w(label, Size::Caption) + 8.0f, r.w);
    const Rect link = Rect::new_(r.x + r.w - w, r.y, w, r.h);
    const bool hot = f.button(act::UpdatePage{}, link);
    const gfx::Color c = hot ? th().text : th().accent;
    f.g.text(label, link, Size::Caption, Weight::Semibold, Align::Right, c);
}

// Buttons right-aligned from `right`; the last one is primary.
void button_row(Frame& f, float right, float y, const std::vector<std::pair<Act, std::string_view>>& items) {
    float x = right;
    for (size_t k = items.size(); k-- > 0;) {
        const auto& [act, label] = items[k];
        const float w = text_w(label, Size::Body) + 36.0f;
        x -= w;
        f.push_button(act, Rect::new_(x, y, w, BTN_H), label, k == items.size() - 1);
        x -= BTN_GAP;
    }
}

} // namespace

UpdateView UpdateView::new_(bool auto_, Install install) {
    return UpdateView{
        .auto_ = auto_,
        .probe = Probe::Idle,
        .offer = std::nullopt,
        .notice = false,
        .step = Step::Ready,
        .install = install,
    };
}

std::vector<std::string> note_lines(std::string_view notes) {
    std::vector<std::string> lines = wrap_notes(notes);
    if (lines.size() > NOTE_ROWS) {
        lines.resize(NOTE_ROWS);
        if (!lines.empty()) {
            lines.back().append(ELLIPSIS);
        }
    }
    return lines;
}

bool notes_cut(std::string_view notes) {
    return wrap_notes(notes).size() > NOTE_ROWS;
}

void status_notice(Frame& f, const UpdateView& u) {
    // Right end of the status bar; the connection is on the left.
    constexpr float PAD = 12.0f;
    if (!u.offer || !u.notice) {
        return;
    }
    const Offer& o = *u.offer;
    const std::string text = fill(tr(T::UpdateAvailable), {o.version});
    const float w = text_w(text, Size::Caption) + 2.0f * PAD;
    const Rect area = Rect::new_(WIDTH - w, PAGE_H + 1.0f, w, STATUS_H - 1.0f);
    if (f.button(act::UpdateShow{}, area)) {
        f.g.fill(area, 0.0f, th().sel);
    }
    const Rect label = Rect::new_(area.x, area.y, area.w - PAD, area.h);
    f.g.text(text, label, Size::Caption, Weight::Semibold, Align::Right, th().acc);
}

void about_row(Frame& f, const UpdateView& u, float x, float y, float w) {
    constexpr float H = 32.0f;
    constexpr float GAP_ = 6.0f;
    constexpr float RESULT_H = 18.0f;
    const std::string_view label = tr(T::UpdateCheck);
    const float bw = text_w(label, Size::Body) + 36.0f;
    const Rect b = Rect::new_(x, y, bw, H);
    // An attached edition has its own release channel: nothing to ask here.
    if (u.probe == Probe::Checking || edition::updates_off()) {
        f.dead_button(b, label);
    } else {
        f.push_button(act::UpdateCheck{}, b, label, false);
    }

    const Rect r = Rect::new_(x, y + H + GAP_, w, RESULT_H);
    std::string_view text;
    gfx::Color color;
    switch (u.probe) {
    case Probe::Idle:
        return;
    case Probe::Checking:
        text = tr(T::UpdateChecking);
        color = th().muted;
        break;
    case Probe::Current:
        text = tr(T::UpToDate);
        color = th().good;
        break;
    case Probe::Failed:
        text = tr(T::UpdateCheckFailed);
        color = th().bad;
        break;
    case Probe::Available: {
        if (!u.offer) {
            return;
        }
        // Opens the dialog, like the status bar notice.
        const std::string offer = fill(tr(T::UpdateAvailable), {u.offer->version});
        const Rect link = Rect::new_(r.x, r.y, std::min(text_w(offer, Size::Caption) + 4.0f, r.w), r.h);
        const bool hot = f.button(act::UpdateShow{}, link);
        const gfx::Color c = hot ? th().text : th().accent;
        f.g.text(offer, link, Size::Caption, Weight::Semibold, Align::Left, c);
        return;
    }
    }
    f.g.text(text, r, Size::Caption, Weight::Normal, Align::Left, color);
}

void settings_card(Frame& f, const UpdateView& u, Rect card) {
    f.card(card);
    const Rect title = Rect::new_(card.x + 18.0f, card.y + 14.0f, card.w - 100.0f, 22.0f);
    f.g.text(tr(T::UpdateAuto), title, Size::Large, Weight::Semibold, Align::Left, th().text);
    const Rect desc = Rect::new_(card.x + 18.0f, card.y + 40.0f, card.w - 100.0f, 34.0f);
    f.g.text(tr(T::UpdateAutoDesc), desc, Size::Caption, Weight::Normal, Align::Wrap, th().muted);
    f.toggle(act::UpdateAuto{}, card.x + card.w - 58.0f, card.y + (card.h - 22.0f) / 2.0f, u.auto_);
}

void update_dialog(Frame& f, const UpdateView& u) {
    if (!u.offer) {
        return;
    }
    const Offer& o = *u.offer;
    f.g.fill(Rect::new_(0.0f, 0.0f, WIDTH, HEIGHT), 0.0f, th().scrim);
    const Rect d = Rect::new_((WIDTH - DLG_W) / 2.0f, (HEIGHT - DLG_H) / 2.0f, DLG_W, DLG_H);
    f.g.fill(d, RADIUS, th().card_hi);
    f.g.stroke(d, RADIUS, 1.0f, th().border);

    const Rect inner = d.inset(PAD);
    f.caption_in(tr(T::UpdateTitle), inner.x, inner.y, inner.w);
    logo(f.g, inner.x, inner.y + 28.0f, 32.0f);
    const std::string name = std::string(APP_NAME) + " " + o.version;
    const Rect name_r = Rect::new_(inner.x + 40.0f, inner.y + 26.0f, inner.w - 160.0f, 30.0f);
    f.g.text(name, name_r, Size::Subtitle, Weight::Bold, Align::Left, th().text);
    const Rect date_r = Rect::new_(inner.x + inner.w - 120.0f, inner.y + 32.0f, 120.0f, 20.0f);
    f.g.text(o.date, date_r, Size::Caption, Weight::Normal, Align::Right, th().muted);
    const std::string installed = fill(tr(T::UpdateInstalled), {VERSION});
    f.g.text(installed, Rect::new_(name_r.x, inner.y + 56.0f, name_r.w, 18.0f), Size::Caption, Weight::Normal, Align::Left, th().muted);

    // Changelog: plain text, pre-wrapped; the rest on the release page.
    f.caption_in(tr(T::UpdateNotes), inner.x, inner.y + 92.0f, inner.w);
    if (o.cut) {
        full_notes(f, Rect::new_(inner.x, inner.y + 88.0f, inner.w, 22.0f));
    }
    const Rect area = Rect::new_(inner.x, inner.y + 114.0f, inner.w, static_cast<float>(NOTE_ROWS) * LINE_H + 16.0f);
    f.g.fill(area, R_CTRL, th().card);
    f.g.stroke(area, R_CTRL, 1.0f, th().border);
    for (size_t k = 0; k < o.notes.size() && k < NOTE_ROWS; k++) {
        const Rect lr = Rect::new_(area.x + 12.0f, area.y + 8.0f + static_cast<float>(k) * LINE_H, area.w - 24.0f, LINE_H);
        f.g.text(o.notes[k], lr, Size::Caption, Weight::Normal, Align::Left, th().text);
    }

    const Rect status = Rect::new_(inner.x, area.y + area.h + 8.0f, inner.w, 36.0f);
    if (u.step == Step::Downloading) {
        f.g.text(tr(T::UpdateDownloading), status, Size::Caption, Weight::Normal, Align::Wrap, th().muted);
    } else if (u.step == Step::Failed) {
        f.g.text(tr(T::UpdateFailed), status, Size::Caption, Weight::Normal, Align::Wrap, th().bad);
    }

    const float by = d.y + d.h - PAD - BTN_H;
    const float right = inner.x + inner.w;
    const std::string_view skip = tr(T::UpdateSkip);
    const Rect skip_r = Rect::new_(inner.x, by, text_w(skip, Size::Body) + 36.0f, BTN_H);
    const std::pair<Act, std::string_view> install = u.install == Install::InPlace
                                                         ? std::pair<Act, std::string_view>{act::UpdateInstall{}, tr(T::UpdateNow)}
                                                         : std::pair<Act, std::string_view>{act::UpdatePage{}, tr(T::UpdatePage)};
    switch (u.step) {
    case Step::Ready:
        f.push_button(act::UpdateSkip{}, skip_r, skip, false);
        button_row(f, right, by, {{act::UpdateLater{}, tr(T::UpdateLater)}, install});
        return;
    case Step::Downloading: {
        // Later hides the dialog; the download goes on.
        f.dead_button(skip_r, skip);
        const std::string_view now = tr(T::UpdateNow);
        const float now_w = text_w(now, Size::Body) + 36.0f;
        f.dead_button(Rect::new_(right - now_w, by, now_w, BTN_H), now);
        button_row(f, right - now_w - BTN_GAP, by, {{act::UpdateLater{}, tr(T::UpdateLater)}});
        return;
    }
    case Step::Failed:
        button_row(f, right, by, {{act::CloseDialog{}, tr(T::Close)}, {act::UpdatePage{}, tr(T::UpdatePage)}});
        return;
    }
}

} // namespace view::update

#ifdef WHISKER_TESTS
#include "test.hpp"

using namespace view::update;

namespace {

// Rust `s.repeat(n)`.
std::string repeat(std::string_view s, size_t n) {
    std::string out;
    for (size_t i = 0; i < n; i++) {
        out.append(s);
    }
    return out;
}

// Rust `s.trim_end_matches(p)`.
std::string_view trim_end_matches(std::string_view s, std::string_view p) {
    while (!p.empty() && s.ends_with(p)) {
        s.remove_suffix(p.size());
    }
    return s;
}

} // namespace

TEST_CASE("notes_wrap_and_cap") {
    std::vector<std::string> lines = note_lines("Short line.\n\n\n\n- second");
    CHECK((lines == std::vector<std::string>{"Short line.", "", "- second"}));

    const std::string long_ = repeat("word ", 200);
    lines = note_lines(long_);
    CHECK_EQ(lines.size(), NOTE_ROWS);
    CHECK(std::all_of(lines.begin(), lines.end(), [](const std::string& l) {
        return view::text_w(trim_end_matches(l, ELLIPSIS), gfx::Size::Caption) <= NOTE_W;
    }));
    CHECK(lines.back().ends_with(ELLIPSIS));

    // No spaces (CJK, a long URL): broken by characters.
    lines = note_lines(repeat("字", 100));
    CHECK((lines.size() > 1 && std::all_of(lines.begin(), lines.end(), [](const std::string& l) {
        return view::text_w(l, gfx::Size::Caption) <= NOTE_W;
    })));
    CHECK(note_lines("").empty());
}

TEST_CASE("cut_notes_are_flagged") {
    CHECK(!notes_cut("Short line.\n\n- second"));
    CHECK(notes_cut(repeat("word ", 200)));
    // Exactly full: nothing cut.
    CHECK(!notes_cut(repeat("line\n", NOTE_ROWS)));
}
#endif
