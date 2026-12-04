// Buttons page, macro recorder page and the "assign action" dialog.
//
//  Buttons page                      Assign dialog (modal)
//  +--------+ +------------------+   +--------+--------------------------+
//  |  .-.   | | 1 Left button  > |   | Mouse  |  [Left click] [Right]    |
//  | 1|3|2  | |   Left click     |   | Media  |  [Middle]     [Back] …   |
//  |  |6|   | | 2 Right button • |   | …      |                 [Cancel] |
//  | 5    4 | | …                |   +--------+--------------------------+
//  +--------+ +------------------+
//  Hovering or focusing a row lights its marker, and the other way round.
#include "view/buttons.hpp"

#include <algorithm>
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
#include "keys.hpp"
#include "protocol.hpp"
#include "util.hpp"
#include "view.hpp"
#include "view/internal.hpp"

namespace view::buttons {

using gfx::Align;
using gfx::Color;
using gfx::Rect;
using gfx::Size;
using gfx::Weight;
using i18n::fill;
using i18n::T;
using i18n::tr;
using protocol::Action;
using protocol::DEFAULT_ACTIONS;
using protocol::DpiAction;
using protocol::Edge;
using protocol::MACRO_COUNT;
using protocol::MacroEvent;
using protocol::MacroMode;
using protocol::MB_BACK;
using protocol::MB_FORWARD;
using protocol::MB_LEFT;
using protocol::MB_MIDDLE;
using protocol::MB_RIGHT;
using protocol::MOD_ALT;
using protocol::MOD_CTRL;
using protocol::MOD_SHIFT;
using protocol::MOD_WIN;
namespace action = protocol::action;
namespace macro_mode = protocol::macro_mode;
namespace ev = protocol::ev;

namespace {

[[maybe_unused]] constexpr float ROW = 50.0f;
[[maybe_unused]] constexpr float PAD = 20.0f;

constexpr std::array<std::pair<Tab, T>, 7> TABS = {{
    {Tab::Mouse, T::TabMouse},
    {Tab::Media, T::TabMedia},
    {Tab::Shortcuts, T::TabShortcuts},
    {Tab::Keyboard, T::TabKeyboard},
    {Tab::Fire, T::TabFire},
    {Tab::Macro, T::TabMacro},
    {Tab::Other, T::TabOther},
}};

constexpr std::array<T, 6> BUTTON_NAMES = {T::BtnLeft, T::BtnRight, T::BtnMiddle, T::BtnBack, T::BtnForward, T::BtnDpi};

const std::array<std::pair<T, Action>, 8> MOUSE_ACTIONS = {{
    {T::ActLeft, Action{action::Mouse{MB_LEFT}}},
    {T::ActRight, Action{action::Mouse{MB_RIGHT}}},
    {T::ActMiddle, Action{action::Mouse{MB_MIDDLE}}},
    {T::ActBack, Action{action::Mouse{MB_BACK}}},
    {T::ActForward, Action{action::Mouse{MB_FORWARD}}},
    {T::ActDpiLoop, Action{action::Dpi{DpiAction::Loop}}},
    {T::ActDpiLoop, Action{action::Dpi{DpiAction::Up}}},
    {T::ActDpiLoop, Action{action::Dpi{DpiAction::Down}}},
}};

// HID consumer usages of the vendor's multimedia presets.
struct Media {
    T name;
    uint16_t usage;
};

constexpr std::array<Media, 11> MEDIA = {{
    {T::PlayPause, 0x00CD},
    {T::NextTrack, 0x00B5},
    {T::PrevTrack, 0x00B6},
    {T::StopMedia, 0x00B7},
    {T::VolumeUp, 0x00E9},
    {T::VolumeDown, 0x00EA},
    {T::Mute, 0x00E2},
    {T::MediaPlayer, 0x0183},
    {T::Mail, 0x018A},
    {T::Calculator, 0x0192},
    {T::ThisPc, 0x0194},
}};

// Vendor office / window presets: (name, modifiers, HID key).
struct Shortcut {
    T name;
    uint8_t mods;
    uint8_t usage;
};

constexpr std::array<Shortcut, 14> SHORTCUTS = {{
    {T::Copy, MOD_CTRL, 0x06},
    {T::Paste, MOD_CTRL, 0x19},
    {T::Cut, MOD_CTRL, 0x1B},
    {T::Undo, MOD_CTRL, 0x1D},
    {T::SelectAll, MOD_CTRL, 0x04},
    {T::Save, MOD_CTRL, 0x16},
    {T::NewDoc, MOD_CTRL, 0x11},
    {T::Print, MOD_CTRL, 0x13},
    {T::Explorer, MOD_WIN, 0x08},
    {T::ShowDesktop, MOD_WIN, 0x07},
    {T::RunDialog, MOD_WIN, 0x15},
    {T::CloseWindow, MOD_ALT, 0x3D},
    {T::Minimize, MOD_WIN, 0x51},
    {T::Maximize, MOD_WIN, 0x52},
}};

constexpr std::array<std::pair<uint8_t, std::string_view>, 4> MODS = {{
    {MOD_CTRL, "Ctrl"},
    {MOD_SHIFT, "Shift"},
    {MOD_ALT, "Alt"},
    {MOD_WIN, "Win"},
}};

// The vendor preset with these keys, if any.
const Shortcut* shortcut_of(uint8_t mods, uint8_t usage) {
    for (const Shortcut& s : SHORTCUTS) {
        if (s.mods == mods && s.usage == usage) {
            return &s;
        }
    }
    return nullptr;
}

std::string mode_label(MacroMode m) {
    if (const auto* t = std::get_if<macro_mode::Times>(&m)) {
        return fill(tr(T::ModeTimes), {std::to_string(t->_0)});
    }
    if (std::holds_alternative<macro_mode::WhileHeld>(m)) {
        return std::string(tr(T::ModeHeld));
    }
    return std::string(tr(T::ModeToggle));
}

// "Macro 3".
std::string macro_name(size_t index) {
    return fill(tr(T::ActMacro), {std::to_string(index + 1)});
}

// Rust `parts.join(sep)`.
template <class S>
std::string join(const std::vector<S>& parts, std::string_view sep) {
    std::string out;
    for (size_t i = 0; i < parts.size(); i++) {
        if (i > 0) {
            out += sep;
        }
        out += parts[i];
    }
    return out;
}

} // namespace

// Opens on the tab matching the button's current action, prefilled.
Picker Picker::for_button(size_t button, Action current) {
    Picker p{
        .button = button,
        .tab = Tab::Mouse,
        .mods = MOD_CTRL,
        .key = std::nullopt,
        .capturing = false,
        .held = 0,
        .interval = 50,
        .loops = 0,
        .macro_index = 0,
        .mode = MacroMode{macro_mode::Times{1}},
        .chosen = std::nullopt,
    };
    std::visit(util::overloaded{
                   [&](const action::Consumer&) { p.tab = Tab::Media; },
                   [&](const action::Key& k) {
                       p.tab = shortcut_of(k.mods, k.usage) != nullptr ? Tab::Shortcuts : Tab::Keyboard;
                       p.mods = k.mods;
                       p.key = k.usage;
                   },
                   [&](const action::Fire& fire) {
                       p.tab = Tab::Fire;
                       p.interval = fire.interval;
                       p.loops = fire.loops;
                   },
                   [&](const action::Macro& m) {
                       p.tab = Tab::Macro;
                       p.macro_index = m.index;
                       p.mode = m.mode;
                   },
                   [&](const action::Disable&) { p.tab = Tab::Other; },
                   [&](const action::SwitchEffect&) { p.tab = Tab::Other; },
                   [](const action::Mouse&) {},
                   [](const action::Dpi&) {},
               },
               static_cast<const Action::variant&>(current));
    return p;
}

// Action the "Apply" button assigns; `None` until one is complete.
// Every tab applies the same way: pick, then Apply.
std::optional<Action> Picker::built() const {
    switch (tab) {
    case Tab::Keyboard:
        return key.transform([this](uint8_t usage) { return Action{action::Key{mods, usage}}; });
    case Tab::Fire:
        return Action{action::Fire{interval, loops}};
    case Tab::Macro:
        return Action{action::Macro{macro_index, mode}};
    case Tab::Mouse:
    case Tab::Media:
    case Tab::Shortcuts:
    case Tab::Other:
        return chosen;
    }
    return chosen;
}

std::string_view button_name(size_t i) {
    return tr(BUTTON_NAMES[std::min(i, BUTTON_NAMES.size() - 1)]);
}

// "Ctrl + Shift + C".
std::string combo(uint8_t mods, uint8_t usage) {
    std::vector<std::string> parts;
    for (const auto& [bit, name] : MODS) {
        if ((mods & bit) != 0) {
            parts.emplace_back(name);
        }
    }
    parts.push_back(keys::name_of(usage));
    return join(parts, " + ");
}

namespace {

std::string dpi_label(DpiAction d) {
    switch (d) {
    case DpiAction::Loop:
        return std::string(tr(T::ActDpiLoop));
    case DpiAction::Up:
        return "DPI +";
    case DpiAction::Down:
        return "DPI −";
    }
    return std::string(tr(T::ActDpiLoop));
}

std::string mouse_label(uint8_t m) {
    for (const auto& [t, x] : MOUSE_ACTIONS) {
        if (x == Action{action::Mouse{m}}) {
            return std::string(tr(t));
        }
    }
    return util::format("Mouse 0x%02X", static_cast<unsigned>(m));
}

std::string media_label(uint16_t u) {
    for (const auto& [t, x] : MEDIA) {
        if (x == u) {
            return std::string(tr(t));
        }
    }
    return util::format("Media 0x%04X", static_cast<unsigned>(u));
}

std::string key_label(uint8_t mods, uint8_t usage) {
    const Shortcut* s = shortcut_of(mods, usage);
    if (s == nullptr) {
        return combo(mods, usage);
    }
    return std::string(tr(s->name)) + " (" + combo(mods, usage) + ")";
}

} // namespace

// Human-readable action, e.g. "Copy (Ctrl + C)", "Macro 2 · while held".
std::string action_label(Action a) {
    return std::visit(util::overloaded{
                          [](const action::Disable&) { return std::string(tr(T::ActDisable)); },
                          [](const action::SwitchEffect&) { return std::string(tr(T::ActEffect)); },
                          [](const action::Dpi& d) { return dpi_label(d._0); },
                          [](const action::Mouse& m) { return mouse_label(m._0); },
                          [](const action::Fire& fire) {
                              if (fire.loops == 0) {
                                  return fill(tr(T::ActFireHeld), {std::to_string(fire.interval)});
                              }
                              return fill(tr(T::ActFire), {std::to_string(fire.interval), std::to_string(fire.loops)});
                          },
                          [](const action::Key& k) { return key_label(k.mods, k.usage); },
                          [](const action::Consumer& c) { return media_label(c._0); },
                          [](const action::Macro& m) { return macro_name(m.index) + " · " + mode_label(m.mode); },
                      },
                      static_cast<const Action::variant&>(a));
}

namespace {

// Label of a mouse/DPI chip in the picker.
std::string mouse_chip_label(T t, Action a) {
    if (std::holds_alternative<action::Dpi>(a)) {
        return action_label(a);
    }
    return std::string(tr(t));
}

// ---- buttons page ----------------------------------------------------------

// The box of the 3D mouse on the Buttons page.
constexpr float ART_W = mesh::WIDTH;
// A button row: where the name starts, the select box, and the gap
// between them (it holds the "changed" dot).
constexpr float NAME_X = PANEL_PAD + 32.0f;
constexpr float SELECT_W = 150.0f;
constexpr float NAME_GAP = 16.0f;
// Height of a line of a name too long for one.
constexpr float NAME_LINE = 16.0f;

// Room for the button's name in a row `row_w` wide.
float name_w(float row_w) {
    return row_w - NAME_X - NAME_GAP - SELECT_W - PANEL_PAD;
}

// "[1] Left button            [Left click v]": number badge, name, and
// the action in a select box; an accent square marks an action changed
// from the default.
void button_row(Frame& f, Rect r, size_t i, Action a, bool lit) {
    constexpr float SELECT_H = 28.0f;
    constexpr float CHANGED = 3.5f;
    const bool hot = f.button(act::EditButton{i}, r);
    if (hot || lit) {
        f.g.fill(r, 0.0f, th().sel);
    }
    if (i > 0) {
        f.g.fill(Rect::new_(r.x, r.y, r.w, 1.0f), 0.0f, th().line);
    }
    const float cy = r.y + r.h / 2.0f;
    art::marker(f, r.x + PANEL_PAD + 10.0f, cy, i, lit);

    const float name_x = r.x + NAME_X;
    const Rect select = Rect::new_(r.x + r.w - PANEL_PAD - SELECT_W, cy - SELECT_H / 2.0f, SELECT_W, SELECT_H);
    // A long name (some languages) takes two lines instead of an ellipsis.
    const auto [first, second] = name_lines(button_name(i), name_w(r.w), Size::Body);
    const Rect name = second ? Rect::new_(name_x, cy - NAME_LINE, name_w(r.w), NAME_LINE) : Rect::new_(name_x, r.y, name_w(r.w), r.h);
    f.g.text(first, name, Size::Body, Weight::Semibold, Align::Left, th().text);
    if (second) {
        f.g.text(*second, Rect::new_(name_x, cy, name.w, NAME_LINE), Size::Body, Weight::Semibold, Align::Left, th().text);
    }
    if (a != DEFAULT_ACTIONS[i]) {
        dot(f.g, select.x - 12.0f, cy, CHANGED, th().acc_fill);
    }

    f.g.fill(select, 0.0f, th().input);
    f.g.stroke(select, 0.0f, 1.0f, hot || lit ? th().acc : th().line2);
    const Rect label = Rect::new_(select.x + 10.0f, select.y, select.w - 40.0f, select.h);
    f.g.text(action_label(a), label, Size::Body, Weight::Normal, Align::Left, th().text);
    glyph(f.g, Glyph::ChevronDown, select.x + select.w - 15.0f, cy, th().muted);
}

// The button an act edits, if it is `EditButton`.
std::optional<size_t> edited(const std::optional<Act>& a) {
    if (!a) {
        return std::nullopt;
    }
    if (const auto* e = std::get_if<act::EditButton>(&*a)) {
        return e->index;
    }
    return std::nullopt;
}

// ---- macros page -----------------------------------------------------------

// "12 steps", or `empty` for a macro without any.
std::string steps_label(std::span<const MacroEvent> events, std::string_view empty) {
    if (events.empty()) {
        return std::string(empty);
    }
    return fill(tr(T::Steps), {std::to_string(events.size())});
}

std::string event_label(const MacroEvent& e) {
    // Moves and the wheel have no edge: their label is complete.
    std::optional<std::pair<Edge, std::string>> named;
    std::string moved;
    std::visit(util::overloaded{
                   [&](const ev::Key& k) { named.emplace(k._1, keys::name_of(k._0)); },
                   [&](const ev::Mods& m) { named.emplace(m._1, std::string(keys::mod_name(m._0))); },
                   [&](const ev::Mouse& m) { named.emplace(m._1, util::format("Mouse %u", static_cast<unsigned>(m._0))); },
                   [&](const ev::MoveX& d) { moved = util::format("X %+d", static_cast<int>(d._0)); },
                   [&](const ev::MoveY& d) { moved = util::format("Y %+d", static_cast<int>(d._0)); },
                   [&](const ev::Wheel& d) { moved = util::format("Wheel %+d", static_cast<int>(d._0)); },
               },
               static_cast<const protocol::Ev::variant&>(e.ev));
    if (!named) {
        return moved;
    }
    const std::string_view a = named->first == Edge::Down ? "↓" : "↑";
    return std::string(a) + named->second;
}

// Buttons that play macro `index`, as names.
std::vector<std::string_view> users_of(const View& v, size_t index) {
    std::vector<std::string_view> out;
    for (size_t b = 0; b < v.buttons.size(); b++) {
        const auto* m = std::get_if<action::Macro>(&v.buttons[b]);
        if (m != nullptr && m->index == index) {
            out.push_back(button_name(b));
        }
    }
    return out;
}

} // namespace

void buttons_page(Frame& f, const View& v) {
    constexpr float BTN_ROW = 41.0f;
    const float h = BTN_ROW * static_cast<float>(v.buttons.size());

    // The button under the pointer or the keyboard focus, lit on both sides.
    std::optional<size_t> lit = edited(f.hot);
    if (!lit && v.focus) {
        lit = edited(v.focus->act);
    }

    const Rect panel = Rect::new_(X0, BODY, CW, h);
    f.card(panel);
    f.g.fill(Rect::new_(panel.x + ART_W, panel.y, 1.0f, h), 0.0f, th().line);
    const float rows_x = panel.x + ART_W + 1.0f;
    for (size_t i = 0; i < v.buttons.size(); i++) {
        const Rect r = Rect::new_(rows_x, panel.y + static_cast<float>(i) * BTN_ROW, panel.w - ART_W - 1.0f, BTN_ROW);
        button_row(f, r, i, v.buttons[i], lit == i);
    }
    // Drawn after the rows: Tab visits the list first. The mesh is built
    // once per mouse; a frame only picks its colors.
    thread_local std::optional<std::pair<devices::Layout, mesh::Mesh>> MESH;
    const float mx = panel.x + (ART_W - mesh::WIDTH) / 2.0f;
    const float my = panel.y + (h - mesh::HEIGHT) / 2.0f;
    if (!MESH || MESH->first != v.layout) {
        MESH.emplace(v.layout, mesh::build(v.layout));
    }
    mesh::draw(f, MESH->second, mx, my, lit);

    const float y = panel.y + panel.h + PANEL_GAP;
    // Nothing to reset while the layout is the default one.
    const Rect reset = Rect::new_(X0, y, 200.0f, 28.0f);
    if (v.buttons == DEFAULT_ACTIONS) {
        f.dead_button(reset, tr(T::ResetAll));
    } else {
        f.push_button(act::ResetButtons{}, reset, tr(T::ResetAll), false);
    }
    const Rect note = Rect::new_(X0 + 216.0f, y - 2.0f, CW - 216.0f, 40.0f);
    f.g.text(tr(T::ButtonsNote), note, Size::Caption, Weight::Normal, Align::Wrap, th().muted);
    if (!v.notice.empty()) {
        const Rect r = Rect::new_(X0, y + 46.0f, CW, 20.0f);
        f.g.text(v.notice, r, Size::Body, Weight::Semibold, Align::Left, th().bad);
    }
}

void macros_page(Frame& f, const View& v) {
    constexpr float LIST_W = 170.0f;
    constexpr float LIST_ROW = 44.0f;
    const size_t sel = v.macro_sel;

    // The list: one row per macro, the selected one tinted with a bar.
    const Rect list = Rect::new_(X0, BODY, LIST_W, LIST_ROW * static_cast<float>(MACRO_COUNT));
    f.card(list);
    for (size_t i = 0; i < MACRO_COUNT; i++) {
        const Rect r = Rect::new_(list.x, list.y + static_cast<float>(i) * LIST_ROW, LIST_W, LIST_ROW);
        const bool hot = f.button(act::MacroSel{i}, r);
        if (i == sel) {
            f.g.fill(Rect::new_(r.x + 1.0f, r.y + 1.0f, r.w - 2.0f, r.h - 1.0f), 0.0f, th().acc_soft);
            f.g.fill(Rect::new_(r.x, r.y, 2.0f, r.h), 0.0f, th().acc_fill);
        } else if (hot) {
            f.g.fill(Rect::new_(r.x + 1.0f, r.y + 1.0f, r.w - 2.0f, r.h - 1.0f), 0.0f, th().sel);
        }
        if (i > 0) {
            f.g.fill(Rect::new_(r.x + 1.0f, r.y, r.w - 2.0f, 1.0f), 0.0f, th().line);
        }
        const Weight weight = i == sel ? Weight::Semibold : Weight::Normal;
        const std::string name = macro_name(i);
        f.g.text(name, Rect::new_(r.x + PANEL_PAD, r.y + 5.0f, r.w - 2.0f * PANEL_PAD, 18.0f), Size::Body, weight, Align::Left, th().text);
        const std::string steps = steps_label(v.macros[i], tr(T::MacroEmptyHint));
        f.g.text(steps, Rect::new_(r.x + PANEL_PAD, r.y + 23.0f, r.w - 2.0f * PANEL_PAD, 16.0f), Size::Caption, Weight::Normal, Align::Left, th().muted);
    }

    // The editor panel: its header names the macro and assigns it.
    const Rect panel = Rect::new_(X0 + LIST_W + PANEL_GAP, BODY, CW - LIST_W - PANEL_GAP, PAGE_H - BODY - 12.0f);
    const Rect body = f.panel(panel, macro_name(sel));
    const float x = body.x + PANEL_PAD;
    const float w = body.w - 2.0f * PANEL_PAD;

    const std::string_view assign_label = tr(T::AssignMacro);
    const float assign_w = text_w(assign_label, Size::Body) + 28.0f;
    const Rect assign = Rect::new_(panel.x + panel.w - PANEL_PAD - assign_w, panel.y + 4.0f, assign_w, 28.0f);
    if (v.macros[sel].empty()) {
        f.dead_button(assign, assign_label);
    } else {
        f.push_button(act::AssignMacro{}, assign, assign_label, false);
    }

    const std::vector<std::string_view> users = users_of(v, sel);
    const std::string used = users.empty() ? std::string(tr(T::MacroUnused)) : fill(tr(T::MacroUsedBy), {join(users, ", ")});
    f.g.text(used, Rect::new_(x, body.y + PANEL_PAD, w, 18.0f), Size::Caption, Weight::Normal, Align::Left, th().muted);

    float y = body.y + PANEL_PAD + 26.0f;
    const std::string_view rec = v.recording ? tr(T::StopRec) : tr(T::Record);
    f.push_button(act::MacroRecord{}, Rect::new_(x, y, 130.0f, 28.0f), rec, true);
    const Rect clear = Rect::new_(x + 140.0f, y, 110.0f, 28.0f);
    if (v.macros[sel].empty()) {
        f.dead_button(clear, tr(T::Clear));
    } else {
        f.push_button(act::MacroClear{}, clear, tr(T::Clear), false);
    }

    // Delay between steps: as recorded, or one fixed value.
    y = y + 28.0f + 14.0f;
    f.caption_in(tr(T::DelayCaption), x, y, w);
    std::vector<Segment> items;
    for (const DelayMode& d : DELAY_CHOICES) {
        const auto* fixed = std::get_if<delay_mode::Fixed>(&d);
        if (fixed == nullptr) {
            items.push_back(Segment::named(act::MacroDelay{d}, std::string(tr(T::DelayRecorded)), v.delay_mode == d));
            continue;
        }
        items.push_back(Segment::new_(act::MacroDelay{d}, util::format("%u ms", static_cast<unsigned>(fixed->ms)), v.delay_mode == d));
    }
    f.segments(Rect::new_(x, y + 20.0f, w, SEGMENT_H), items);

    // Recorded steps as a wrapped line of tokens.
    const float top = y + 20.0f + SEGMENT_H + 14.0f;
    const Rect area = Rect::new_(x, top, w, panel.y + panel.h - top - PANEL_PAD);
    f.g.fill(area, 0.0f, th().input);
    f.g.stroke(area, 0.0f, 1.0f, v.recording ? th().acc : th().line2);
    const std::vector<MacroEvent>& events = v.macros[sel];
    Rect inner = area.inset(12.0f);

    // Recording: accent border and "■ Recording… N steps" with a pulsing mark.
    if (v.recording) {
        dot(f.g, inner.x + 4.0f, inner.y + 9.0f, 4.0f, Color{th().bad._0, v.pulse});
        const std::string head = fill(tr(T::RecordingSteps), {std::to_string(events.size())});
        const Rect r = Rect::new_(inner.x + 16.0f, inner.y, inner.w - 16.0f, 18.0f);
        f.g.text(head, r, Size::Body, Weight::Semibold, Align::Left, th().acc);
        inner = Rect::new_(inner.x, inner.y + 26.0f, inner.w, inner.h - 26.0f);
    }

    std::string text;
    if (!events.empty()) {
        std::vector<std::string> tokens;
        for (const MacroEvent& e : events) {
            tokens.push_back(event_label(e) + " " + std::to_string(e.delay_ms) + "ms");
        }
        text = join(tokens, "   ");
    } else if (v.recording) {
        text = tr(T::Recording);
    } else {
        text = tr(T::MacroEmpty);
    }
    const Color color = events.empty() ? th().muted : th().text;
    // Room for a three-line warning below (long translations).
    constexpr float WARN_H = 48.0f;
    f.g.text(text, Rect::new_(inner.x, inner.y, inner.w, inner.h - WARN_H - 2.0f), Size::Body, Weight::Normal, Align::Wrap, color);

    // Macros are plain data on disk and in the mouse: warn before passwords end up there.
    const Rect warn = Rect::new_(inner.x, inner.y + inner.h - WARN_H, inner.w, WARN_H);
    f.g.text(tr(T::MacroWarn), warn, Size::Caption, Weight::Normal, Align::Wrap, th().warn);
}

// "Assign macro N to button": one row per button with what it does now.
void assign_dialog(Frame& f, const View& v) {
    constexpr float W = 460.0f;
    constexpr float ITEM_H = 40.0f;
    const float h = 64.0f + ITEM_H * static_cast<float>(v.buttons.size()) + 76.0f;
    f.g.fill(Rect::new_(0.0f, 0.0f, WIDTH, HEIGHT), 0.0f, th().scrim);
    const Rect d = Rect::new_((WIDTH - W) / 2.0f, (HEIGHT - h) / 2.0f, W, h);
    f.g.fill(d, RADIUS, th().card_hi);
    f.g.stroke(d, RADIUS, 1.0f, th().border);

    const std::string name = macro_name(v.macro_sel);
    const std::string title = fill(tr(T::AssignMacroTitle), {name});
    f.g.text(title, Rect::new_(d.x + 24.0f, d.y + 18.0f, d.w - 48.0f, 28.0f), Size::Subtitle, Weight::Bold, Align::Left, th().text);

    for (size_t i = 0; i < v.buttons.size(); i++) {
        const Rect r = Rect::new_(d.x + 16.0f, d.y + 60.0f + static_cast<float>(i) * ITEM_H, d.w - 32.0f, ITEM_H - 4.0f);
        if (f.button(act::AssignTo{i}, r)) {
            f.g.fill(r, R_CTRL, th().hover);
        }
        const Rect left = Rect::new_(r.x + 12.0f, r.y, 170.0f, r.h);
        f.g.text(button_name(i), left, Size::Body, Weight::Semibold, Align::Left, th().text);
        const Rect right = Rect::new_(r.x + 190.0f, r.y, r.w - 202.0f, r.h);
        const std::string label = action_label(v.buttons[i]);
        f.g.text(label, right, Size::Body, Weight::Normal, Align::Left, th().muted);
    }

    const float by = d.y + d.h - 24.0f - 36.0f;
    f.push_button(act::CloseDialog{}, Rect::new_(d.x + d.w - 24.0f - 120.0f, by, 120.0f, 36.0f), tr(T::Cancel), false);
}

// ---- assign dialog ---------------------------------------------------------

namespace {

void category(Frame& f, Act act, Rect r, std::string_view label, Mark mark) {
    const bool selected = mark == Mark::Current;
    const bool hot = f.button(std::move(act), r);
    if (selected || hot) {
        f.g.fill(r, R_CTRL, selected ? th().accent_soft : th().hover);
    }
    if (selected) {
        f.g.fill(Rect::new_(r.x, r.y + 8.0f, 3.0f, r.h - 16.0f), 0.0f, th().accent);
    }
    const Rect label_r = Rect::new_(r.x + 16.0f, r.y, r.w - 20.0f, r.h);
    const Weight weight = selected ? Weight::Semibold : Weight::Normal;
    f.g.text(label, label_r, Size::Body, weight, Align::Left, selected ? th().text : th().muted);
}

// Two-column grid of presets; a click picks, "Apply" assigns.
void preset_grid(Frame& f, Rect area, std::span<const std::pair<std::string, Action>> items, Action current) {
    const float w = (area.w - 10.0f) / 2.0f;
    const float h = items.size() > 10 ? 34.0f : 38.0f;
    for (size_t k = 0; k < items.size(); k++) {
        const auto& [label, a] = items[k];
        const float row = static_cast<float>(k / 2);
        const float col = static_cast<float>(k % 2);
        const Rect r = Rect::new_(area.x + col * (w + 10.0f), area.y + row * (h + 6.0f), w, h);
        f.choice(act::PickAction{a}, r, label, "", a == current);
    }
}

void keyboard_tab(Frame& f, Rect area, const Picker& p) {
    f.caption(tr(T::Modifiers), area.x, area.y);
    for (size_t k = 0; k < MODS.size(); k++) {
        const auto& [bit, name] = MODS[k];
        const Rect r = Rect::new_(area.x + static_cast<float>(k) * 92.0f, area.y + 22.0f, 84.0f, 34.0f);
        f.choice(act::PickMod{bit}, r, name, "", (p.mods & bit) != 0);
    }

    f.caption(tr(T::KeyCaption), area.x, area.y + 74.0f);
    const Rect r = Rect::new_(area.x, area.y + 96.0f, area.w, 52.0f);
    std::string label;
    if (p.capturing) {
        label = tr(T::Waiting);
    } else if (p.key) {
        label = keys::name_of(*p.key);
    } else {
        label = tr(T::PressKey);
    }
    f.choice(act::PickCapture{}, r, label, "", p.capturing);

    if (p.key) {
        const Rect preview = Rect::new_(area.x, area.y + 162.0f, area.w, 30.0f);
        f.g.text(combo(p.mods, *p.key), preview, Size::Subtitle, Weight::Bold, Align::Center, th().accent);
    }
}

void fire_tab(Frame& f, Rect area, const Picker& p) {
    f.caption(tr(T::Interval), area.x, area.y);
    for (size_t k = 0; k < FIRE_INTERVALS.size(); k++) {
        const uint8_t ms = FIRE_INTERVALS[k];
        const Rect r = Rect::new_(area.x + static_cast<float>(k) * 78.0f, area.y + 22.0f, 70.0f, 34.0f);
        f.choice(act::PickInterval{ms}, r, util::format("%u ms", static_cast<unsigned>(ms)), "", p.interval == ms);
    }
    f.caption(tr(T::Repeat), area.x, area.y + 74.0f);
    for (size_t k = 0; k < FIRE_LOOPS.size(); k++) {
        const uint8_t n = FIRE_LOOPS[k];
        const float x = k == 0 ? area.x : area.x + 138.0f + static_cast<float>(k - 1) * 64.0f;
        const float w = k == 0 ? 130.0f : 56.0f;
        const std::string label = n == 0 ? std::string(tr(T::ModeHeld)) : util::format("%u×", static_cast<unsigned>(n));
        f.choice(act::PickLoops{n}, Rect::new_(x, area.y + 96.0f, w, 34.0f), label, "", p.loops == n);
    }
    if (const std::optional<Action> a = p.built()) {
        const Rect preview = Rect::new_(area.x, area.y + 150.0f, area.w, 30.0f);
        f.g.text(action_label(*a), preview, Size::Large, Weight::Semibold, Align::Left, th().accent);
    }
}

void macro_tab(Frame& f, Rect area, const View& v, const Picker& p) {
    f.caption(tr(T::TabMacro), area.x, area.y);
    const float w = (area.w - 2.0f * 8.0f) / 3.0f;
    for (size_t i = 0; i < MACRO_COUNT; i++) {
        const float row = static_cast<float>(i / 3);
        const float col = static_cast<float>(i % 3);
        const Rect r = Rect::new_(area.x + col * (w + 8.0f), area.y + 22.0f + row * 50.0f, w, 44.0f);
        const std::string steps = steps_label(v.macros[i], tr(T::MacroNone));
        f.choice(act::PickMacro{i}, r, macro_name(i), steps, p.macro_index == i);
    }

    const float y = area.y + 132.0f;
    f.caption(tr(T::Playback), area.x, y);
    for (size_t k = 0; k < MACRO_MODES.size(); k++) {
        const MacroMode& m = MACRO_MODES[k];
        // Times 1/3/5 and "while held" on the first row, "toggle" below.
        float x = area.x;
        float cw = area.w;
        float row = 1.0f;
        if (k <= 2) {
            x = area.x + static_cast<float>(k) * 64.0f;
            cw = 56.0f;
            row = 0.0f;
        } else if (k == 3) {
            x = area.x + 3.0f * 64.0f;
            cw = area.w - 3.0f * 64.0f;
            row = 0.0f;
        }
        const Rect r = Rect::new_(x, y + 22.0f + row * 42.0f, cw, 34.0f);
        f.choice(act::PickMode{m}, r, mode_label(m), "", p.mode == m);
    }
    const Rect hint = Rect::new_(area.x, y + 110.0f, area.w, 20.0f);
    f.g.text(tr(T::MacroPickHint), hint, Size::Caption, Weight::Normal, Align::Left, th().muted);
}

} // namespace

void picker(Frame& f, const View& v, const Picker& p) {
    f.g.fill(Rect::new_(0.0f, 0.0f, WIDTH, HEIGHT), 0.0f, th().scrim);
    const Rect d = Rect::new_((WIDTH - 660.0f) / 2.0f, (HEIGHT - 470.0f) / 2.0f, 660.0f, 470.0f);
    f.g.fill(d, RADIUS, th().card_hi);
    f.g.stroke(d, RADIUS, 1.0f, th().border);

    const std::string title = fill(tr(T::PickTitle), {button_name(p.button)});
    f.g.text(title, Rect::new_(d.x + 24.0f, d.y + 18.0f, d.w - 48.0f, 28.0f), Size::Subtitle, Weight::Bold, Align::Left, th().text);

    // Categories: a plain list with a bar, unlike the action tiles.
    for (size_t k = 0; k < TABS.size(); k++) {
        const auto& [tab, name] = TABS[k];
        const Rect r = Rect::new_(d.x + 16.0f, d.y + 64.0f + static_cast<float>(k) * 44.0f, 158.0f, 38.0f);
        category(f, act::PickTab{tab}, r, tr(name), mark_of(p.tab == tab));
    }
    const float sep = d.x + 182.0f;
    f.g.line(sep, d.y + 64.0f, sep, d.y + d.h - 70.0f, 1.0f, th().border);

    const Rect area = Rect::new_(d.x + 198.0f, d.y + 64.0f, d.w - 222.0f, d.h - 64.0f - 70.0f);
    // Highlight the pick, else what the button does now.
    const Action current = p.chosen.value_or(v.buttons[p.button]);
    std::vector<std::pair<std::string, Action>> items;
    switch (p.tab) {
    case Tab::Mouse:
        for (const auto& [t, a] : MOUSE_ACTIONS) {
            items.emplace_back(mouse_chip_label(t, a), a);
        }
        preset_grid(f, area, items, current);
        break;
    case Tab::Media:
        for (const auto& [t, u] : MEDIA) {
            items.emplace_back(std::string(tr(t)), Action{action::Consumer{u}});
        }
        preset_grid(f, area, items, current);
        break;
    case Tab::Shortcuts:
        for (const Shortcut& s : SHORTCUTS) {
            items.emplace_back(std::string(tr(s.name)), Action{action::Key{s.mods, s.usage}});
        }
        preset_grid(f, area, items, current);
        break;
    case Tab::Keyboard:
        keyboard_tab(f, area, p);
        break;
    case Tab::Fire:
        fire_tab(f, area, p);
        break;
    case Tab::Macro:
        macro_tab(f, area, v, p);
        break;
    case Tab::Other:
        items = {
            {std::string(tr(T::ActDisable)), Action{action::Disable{}}},
            {std::string(tr(T::ActEffect)), Action{action::SwitchEffect{}}},
            {std::string(tr(T::RestoreDefault)), DEFAULT_ACTIONS[p.button]},
        };
        preset_grid(f, area, items, current);
        break;
    }

    const float by = d.y + d.h - 24.0f - 36.0f;
    const Rect cancel = Rect::new_(d.x + d.w - 24.0f - 120.0f, by, 120.0f, 36.0f);
    f.push_button(act::PickCancel{}, cancel, tr(T::Cancel), false);
    const Rect apply = Rect::new_(cancel.x - 10.0f - 120.0f, by, 120.0f, 36.0f);
    if (p.built().has_value()) {
        f.push_button(act::PickApply{}, apply, tr(T::Apply), true);
    } else {
        f.dead_button(apply, tr(T::Apply));
    }
}

} // namespace view::buttons

#ifdef WHISKER_TESTS
#include "test.hpp"

namespace {

using namespace view::buttons;

TEST_CASE("button_names_fit_their_column") {
    const float room = name_w(view::CW - ART_W - 1.0f);
    for (const i18n::Lang lang : i18n::LANG_ALL) {
        i18n::with_lang(lang, [&] {
            for (size_t i = 0; i < BUTTON_NAMES.size(); i++) {
                // One line, or two for a long name: never an ellipsis.
                const auto [first, second] = view::name_lines(button_name(i), room, Size::Body);
                CHECK(view::text_w(first, Size::Body) <= room);
                if (second) {
                    CHECK(view::text_w(*second, Size::Body) <= room);
                }
            }
        });
    }
    // English, the language of most screenshots, needs no second line.
    i18n::with_lang(i18n::Lang::En, [&] {
        for (size_t i = 0; i < BUTTON_NAMES.size(); i++) {
            CHECK(!view::name_lines(button_name(i), room, Size::Body).second);
        }
    });
}

} // namespace
#endif
