// Profiles: the list with its buttons, and the switch on Overview.
//
//  PROFILES
//  A profile holds the button layout and the macros. …
//  +- Profiles ------- [New][Duplicate][Rename][Delete] -+
//  | Name              Buttons    Macros                 |
//  |▌Default           2          1               Active |
//  | FPS               —          —                      |
//  | White Shark Lionel      [Export][Export all][Import…] |
//  +- Automatic switching ------ Otherwise the profile… -+
//  | [x] Switch by active app  [Choose app…][Remove app]  |
//
// The list is the chosen mouse's own: the foot names the mouse and holds
// the file buttons. A press on a row makes its profile the active one. "Rename" turns the
// active row's name into a field; the controller feeds it the keys.
// "Choose app…" opens the programs seen in focus lately: the picked one
// puts the active profile to work whenever it is in focus.
#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "gfx.hpp"
#include "i18n.hpp"
#include "store.hpp"
#include "view/internal.hpp"

namespace view::profiles {

using gfx::Align;
using gfx::Rect;
using gfx::Size;
using gfx::Weight;
using i18n::T;
using i18n::tr;
using store::PROFILE_MAX;

namespace {

constexpr float BTN_H = 28.0f;
constexpr float TABLE_ROW = 29.0f;
// Row under the list: the mouse's name and the file buttons.
constexpr float FOOT_H = 36.0f;
// Two lines of the note under the page title.
constexpr float NOTE_H = 40.0f;
// Left edge of the name, app, buttons and macros columns, as parts of the width.
constexpr std::array<float, 4> COLS = {0.0f, 0.36f, 0.63f, 0.76f};
// The field a name is typed into.
constexpr float FIELD_W = 230.0f;
constexpr float FIELD_PAD = 6.0f;
// Most profiles in one row of the Overview switch: names stay readable.
constexpr size_t SWITCH_ROW = 4;
constexpr float SWITCH_GAP = 6.0f;

// Rust `cond.then_some(act)`.
std::optional<Act> then_some(bool cond, Act act) {
    if (!cond) {
        return std::nullopt;
    }
    return act;
}

// A header button; without an act it is shown as unavailable.
void head_button(Frame& f, std::optional<Act> act, Rect r, std::string_view label, bool primary) {
    if (!act) {
        f.g.stroke(r, 0.0f, 1.0f, th().line);
        f.g.text(label, Rect::new_(r.x + 8.0f, r.y, r.w - 16.0f, r.h), Size::Body, Weight::Semibold, Align::Center, th().faint);
        return;
    }
    f.push_button(*act, r, label, primary);
}

// "2", or a dash for none.
std::string count(size_t n) {
    if (n == 0) {
        return "—";
    }
    return std::to_string(n);
}

// The name of the active row while it is typed: a field with a caret,
// the old name behind it until the first key.
void name_field(Frame& f, Rect r, std::string_view typed, std::string_view old) {
    constexpr float CARET_W = 1.0f;
    f.g.fill(r, 0.0f, th().input);
    f.g.stroke(r, 0.0f, 1.0f, th().acc);
    const Rect text = Rect::new_(r.x + FIELD_PAD, r.y, r.w - 2.0f * FIELD_PAD, r.h);
    if (typed.empty()) {
        f.g.text(old, text, Size::Body, Weight::Normal, Align::Left, th().faint);
    } else {
        f.g.text(typed, text, Size::Body, Weight::Semibold, Align::Left, th().text);
    }
    const float caret_x = std::min(text.x + text_w(typed, Size::Body), text.x + text.w);
    f.g.fill(Rect::new_(caret_x + 1.0f, r.y + 5.0f, CARET_W, r.h - 10.0f), 0.0f, th().acc);
}

template <class ColX>
void row(Frame& f, const View& v, size_t i, const ProfileRow& p, Rect r, const ColX& col_x) {
    const bool active = i == v.profile;
    const bool hot = f.button(act::Profile{i}, r);
    f.g.fill(Rect::new_(r.x + 1.0f, r.y, r.w - 2.0f, 1.0f), 0.0f, th().line);
    if (active) {
        f.g.fill(Rect::new_(r.x + 1.0f, r.y + 1.0f, r.w - 2.0f, r.h - 1.0f), 0.0f, th().acc_soft);
        f.g.fill(Rect::new_(r.x, r.y, 2.0f, r.h), 0.0f, th().acc_fill);
    } else if (hot) {
        f.g.fill(Rect::new_(r.x + 1.0f, r.y + 1.0f, r.w - 2.0f, r.h - 1.0f), 0.0f, th().sel);
    }

    // The active row while it is renamed: the field and how to end it.
    if (v.rename && active) {
        name_field(f, Rect::new_(col_x(0) - FIELD_PAD, r.y + 3.0f, FIELD_W, r.h - 5.0f), *v.rename, p.name);
        const Rect hint = Rect::new_(col_x(1), r.y, r.x + r.w - PANEL_PAD - col_x(1), r.h);
        f.g.text(tr(T::RenameHint), hint, Size::Caption, Weight::Normal, Align::Left, th().muted);
        return;
    }
    const Weight weight = active ? Weight::Semibold : Weight::Normal;
    f.g.text(p.name, Rect::new_(col_x(0), r.y, col_x(1) - col_x(0) - 8.0f, r.h), Size::Body, weight, Align::Left, th().text);
    const std::string_view app = p.app.empty() ? std::string_view("—") : std::string_view(p.app);
    f.g.text(app, Rect::new_(col_x(1), r.y, col_x(2) - col_x(1) - 8.0f, r.h), Size::Body, Weight::Normal, Align::Left, th().muted);
    for (const auto& [k, n] : {std::pair{size_t{2}, p.remapped}, std::pair{size_t{3}, p.macros}}) {
        f.g.text(count(n), Rect::new_(col_x(k), r.y, 80.0f, r.h), Size::Value, Weight::Normal, Align::Left, th().muted);
    }
    if (active) {
        const Rect tag = Rect::new_(r.x, r.y, r.w - PANEL_PAD, r.h);
        f.g.text(tr(T::ProfileActive), tag, Size::Caption, Weight::Semibold, Align::Right, th().acc);
    }
}

// Profiles that follow the app in focus: the switch, and the app of the
// active profile.
void auto_switch(Frame& f, const View& v, float y) {
    const Rect panel = Rect::new_(X0, y, CW, PANEL_HEAD + BTN_H + 2.0f * PANEL_PAD);
    const Rect body = f.panel(panel, tr(T::AutoSwitch));
    f.panel_note(panel, tr(v.auto_known ? T::AutoNote : T::AutoUnknown));

    const float row_y = body.y + PANEL_PAD;
    // From the right: the app of the active profile.
    const bool has_app = v.profile < v.profiles.size() && !v.profiles[v.profile].app.empty();
    float right = body.x + body.w - PANEL_PAD;
    const std::array<std::pair<T, std::optional<Act>>, 2> buttons = {{
        {T::AppClear, then_some(has_app, act::AppClear{})},
        {T::AppChoose, then_some(v.auto_known, act::AppChoose{})},
    }};
    for (const auto& [label, act] : buttons) {
        const float w = text_w(tr(label), Size::Body) + 26.0f;
        right -= w;
        head_button(f, act, Rect::new_(right, row_y, w, BTN_H), tr(label), false);
        right -= 6.0f;
    }
    // The switch takes what is left: a long label is cut, never under the buttons.
    const float check_x = body.x + PANEL_PAD;
    pro::check_box(f, act::AutoSwitch{}, check_x, row_y + (BTN_H - 22.0f) / 2.0f, right - 6.0f - check_x, tr(T::AutoSwitchOn), v.auto_profiles,
                   v.auto_known);
}

} // namespace

void page(Frame& f, const View& v) {
    f.g.text(tr(T::ProfileNote), Rect::new_(X0, TOP - 4.0f, CW, NOTE_H - 6.0f), Size::Caption, Weight::Normal, Align::Wrap, th().muted);
    const float y = TOP + NOTE_H;

    const float table_h = TABLE_ROW * static_cast<float>(v.profiles.size() + 1);
    const Rect panel = Rect::new_(X0, y, CW, PANEL_HEAD + table_h + FOOT_H);
    const Rect body = f.panel(panel, tr(T::PageProfiles));
    // Header buttons, right to left; "New" is the panel's primary one.
    const bool room = v.profiles.size() < PROFILE_MAX;
    const std::array<std::tuple<T, std::optional<Act>, bool>, 4> buttons = {{
        {T::ProfileDelete, then_some(v.profiles.size() > 1, act::ProfileDelete{}), false},
        {T::ProfileRename, act::ProfileRename{}, false},
        {T::ProfileDuplicate, then_some(room, act::ProfileDuplicate{}), false},
        {T::ProfileNew, then_some(room, act::ProfileNew{}), true},
    }};
    float right = panel.x + panel.w - PANEL_PAD;
    for (const auto& [label, act, primary] : buttons) {
        const float w = text_w(tr(label), Size::Body) + 26.0f;
        right -= w;
        head_button(f, act, Rect::new_(right, panel.y + 4.0f, w, BTN_H), tr(label), primary);
        right -= 6.0f;
    }

    auto col_x = [&](size_t k) { return body.x + PANEL_PAD + (body.w - 2.0f * PANEL_PAD) * COLS[k]; };
    constexpr std::array<T, 4> HEADS = {T::ColName, T::ColApp, T::PageButtons, T::PageMacros};
    for (size_t k = 0; k < HEADS.size(); k++) {
        f.g.text(tr(HEADS[k]), Rect::new_(col_x(k), body.y, 160.0f, TABLE_ROW), Size::Caption, Weight::Normal, Align::Left, th().muted);
    }
    for (size_t i = 0; i < v.profiles.size(); i++) {
        const Rect r = Rect::new_(body.x, body.y + static_cast<float>(i + 1) * TABLE_ROW, body.w, TABLE_ROW);
        row(f, v, i, v.profiles[i], r, col_x);
    }

    // Foot: whose profiles these are, and the file buttons from the right.
    const Rect foot = Rect::new_(body.x, body.y + table_h, body.w, FOOT_H);
    f.g.fill(Rect::new_(foot.x + 1.0f, foot.y, foot.w - 2.0f, 1.0f), 0.0f, th().line);
    right = foot.x + foot.w - PANEL_PAD;
    const std::array<std::pair<T, Act>, 3> files = {{
        {T::ProfileImport, act::ProfileImport{}},
        {T::ProfileExportAll, act::ProfileExportAll{}},
        {T::ProfileExport, act::ProfileExport{}},
    }};
    for (const auto& [label, act] : files) {
        const float w = text_w(tr(label), Size::Body) + 26.0f;
        right -= w;
        f.push_button(act, Rect::new_(right, foot.y + (FOOT_H - BTN_H) / 2.0f, w, BTN_H), tr(label), false);
        right -= 6.0f;
    }
    const Rect mouse = Rect::new_(foot.x + PANEL_PAD, foot.y, right - foot.x - PANEL_PAD, FOOT_H);
    f.g.text(v.device_name, mouse, Size::Body, Weight::Normal, Align::Left, th().text);
    auto_switch(f, v, panel.y + panel.h + PANEL_GAP);
}

void app_dialog(Frame& f, const View& v) {
    constexpr float W = 460.0f;
    constexpr float ITEM_H = 34.0f;
    constexpr float HEAD_H = 60.0f;
    constexpr float HINT_H = 44.0f;
    constexpr float FOOT_H = 68.0f;
    const float rows = static_cast<float>(std::max<size_t>(v.apps.size(), 1));
    const float h = HEAD_H + ITEM_H * rows + HINT_H + FOOT_H;
    f.g.fill(Rect::new_(0.0f, 0.0f, WIDTH, HEIGHT), 0.0f, th().scrim);
    const Rect d = Rect::new_((WIDTH - W) / 2.0f, (HEIGHT - h) / 2.0f, W, h);
    f.g.fill(d, RADIUS, th().card_hi);
    f.g.stroke(d, RADIUS, 1.0f, th().border);

    const std::string_view name = v.profile < v.profiles.size() ? std::string_view(v.profiles[v.profile].name) : std::string_view();
    const std::string title = i18n::fill(tr(T::AppPickTitle), {name});
    f.g.text(title, Rect::new_(d.x + 24.0f, d.y + 18.0f, d.w - 48.0f, 28.0f), Size::Subtitle, Weight::Bold, Align::Left, th().text);

    const float list_y = d.y + HEAD_H;
    if (v.apps.empty()) {
        f.g.text(tr(T::AppPickEmpty), Rect::new_(d.x + 28.0f, list_y, d.w - 56.0f, ITEM_H), Size::Body, Weight::Normal, Align::Left, th().muted);
    }
    for (size_t i = 0; i < v.apps.size(); i++) {
        const Rect r = Rect::new_(d.x + 16.0f, list_y + static_cast<float>(i) * ITEM_H, d.w - 32.0f, ITEM_H - 4.0f);
        if (f.button(act::AppPick{i}, r)) {
            f.g.fill(r, R_CTRL, th().hover);
        }
        f.g.text(v.apps[i], Rect::new_(r.x + 12.0f, r.y, r.w - 24.0f, r.h), Size::Body, Weight::Semibold, Align::Left, th().text);
    }
    const Rect hint = Rect::new_(d.x + 28.0f, list_y + ITEM_H * rows + 6.0f, d.w - 56.0f, HINT_H - 6.0f);
    f.g.text(tr(T::AppPickHint), hint, Size::Caption, Weight::Normal, Align::Wrap, th().muted);

    const float by = d.y + d.h - 24.0f - 36.0f;
    f.push_button(act::CloseDialog{}, Rect::new_(d.x + d.w - 24.0f - 120.0f, by, 120.0f, 36.0f), tr(T::Cancel), false);
}

float switch_h(size_t count) {
    const float rows = static_cast<float>(std::max<size_t>((count + SWITCH_ROW - 1) / SWITCH_ROW, 1));
    return PANEL_HEAD + 2.0f * PANEL_PAD + rows * SEGMENT_H + (rows - 1.0f) * SWITCH_GAP;
}

void switch_(Frame& f, const View& v, Rect r) {
    const Rect body = f.panel(r, tr(T::Profile));
    f.panel_link(r, act::Nav{Page::Profiles}, tr(T::ProfileManage));
    std::vector<Segment> items;
    items.reserve(v.profiles.size());
    for (size_t i = 0; i < v.profiles.size(); i++) {
        items.push_back(Segment::named(act::Profile{i}, v.profiles[i].name, i == v.profile));
    }
    for (size_t k = 0; k * SWITCH_ROW < items.size(); k++) {
        const size_t from = k * SWITCH_ROW;
        const std::span<const Segment> row(items.data() + from, std::min(SWITCH_ROW, items.size() - from));
        const float y = body.y + PANEL_PAD + static_cast<float>(k) * (SEGMENT_H + SWITCH_GAP);
        f.segments(Rect::new_(body.x + PANEL_PAD, y, body.w - 2.0f * PANEL_PAD, SEGMENT_H), row);
    }
}

} // namespace view::profiles
