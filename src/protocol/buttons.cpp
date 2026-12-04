// Button remapping (cmd 0x04) and macros (cmd 0x0E), see docs/protocol.md §4–5.
//
//   cmd 0x04, one frame per button:  [7]=button [8..10]=action triple
//   cmd 0x0E, macro chunks:          [5]=(chunk<<4)|total [6]=len+1 [7]=slot [8..]=events
//   event (3 bytes):                 up<<7 | type | delay>>8,  delay & FF,  code
#include "protocol/buttons.hpp"

#include <algorithm>
#include <utility>

#include "protocol/internal.hpp"
#include "util.hpp"

namespace protocol::buttons {

namespace {

constexpr uint8_t CMD_BUTTON = 0x04;
constexpr uint8_t CMD_MACRO = 0x0E;
constexpr size_t CHUNK_BYTES = 25;
constexpr size_t MAX_CHUNKS = 15;

constexpr uint8_t KIND_DISABLE = 0x00;
constexpr uint8_t KIND_MOUSE = 0x10;
constexpr uint8_t KIND_FIRE = 0x30;
constexpr uint8_t KIND_DPI = 0x40;
constexpr uint8_t KIND_EFFECT = 0x60;
constexpr uint8_t KIND_KEY = 0x70;
constexpr uint8_t KIND_CONSUMER = 0x80;
constexpr uint8_t KIND_MACRO = 0x90;
constexpr uint8_t SWITCH_EFFECT = 0x04;

// `MacroMode::wire`: (kind, count).
struct Wire {
    uint8_t kind;
    uint8_t count;
};
Wire wire(const MacroMode& self) {
    return std::visit(util::overloaded{
                          [](const macro_mode::WhileHeld&) { return Wire{1, 0}; },
                          [](const macro_mode::Times& t) { return Wire{2, std::max<uint8_t>(t._0, 1)}; },
                          [](const macro_mode::Toggle&) { return Wire{4, 0}; },
                      },
                      static_cast<const MacroMode::variant&>(self));
}

// `MacroMode::from_wire`.
MacroMode from_wire(uint8_t kind, uint8_t count) {
    switch (kind) {
    case 1:
        return macro_mode::WhileHeld{};
    case 4:
        return macro_mode::Toggle{};
    default:
        return macro_mode::Times{std::max<uint8_t>(count, 1)};
    }
}

} // namespace

std::array<uint8_t, 3> Action::triple(uint8_t slot) const {
    using T = std::array<uint8_t, 3>;
    return std::visit(util::overloaded{
                          [](const action::Disable&) { return T{KIND_DISABLE, 0, 0}; },
                          [](const action::Mouse& m) { return T{KIND_MOUSE, m._0, 0}; },
                          [](const action::Fire& f) { return T{KIND_FIRE, f.interval, f.loops}; },
                          [](const action::Dpi& d) { return T{KIND_DPI, static_cast<uint8_t>(d._0), 0}; },
                          [](const action::SwitchEffect&) { return T{KIND_EFFECT, SWITCH_EFFECT, 0}; },
                          [](const action::Key& k) { return T{KIND_KEY, k.mods, k.usage}; },
                          [](const action::Consumer& u) { return T{KIND_CONSUMER, static_cast<uint8_t>(u._0), static_cast<uint8_t>(u._0 >> 8)}; },
                          [&](const action::Macro& m) {
                              const auto [kind, count] = wire(m.mode);
                              return T{KIND_MACRO, static_cast<uint8_t>((kind << 4) | (slot & 0x0F)), count};
                          },
                      },
                      static_cast<const variant&>(*this));
}

std::array<uint8_t, 3> Action::to_stored() const {
    uint8_t slot = 0;
    if (const auto* m = std::get_if<action::Macro>(this)) {
        slot = static_cast<uint8_t>(static_cast<uint8_t>(m->index) + 1);
    }
    return triple(slot);
}

std::optional<Action> Action::from_triple(std::array<uint8_t, 3> t) {
    switch (t[0]) {
    case KIND_DISABLE:
        return action::Disable{};
    case KIND_MOUSE:
        return action::Mouse{t[1]};
    case KIND_FIRE:
        return action::Fire{t[1], t[2]};
    case KIND_DPI: {
        DpiAction d = DpiAction::Loop;
        if (t[1] == 2) {
            d = DpiAction::Up;
        } else if (t[1] == 3) {
            d = DpiAction::Down;
        }
        return action::Dpi{d};
    }
    case KIND_EFFECT:
        return action::SwitchEffect{};
    case KIND_KEY:
        return action::Key{t[1], t[2]};
    case KIND_CONSUMER:
        return action::Consumer{static_cast<uint16_t>(t[1] | (t[2] << 8))};
    case KIND_MACRO: {
        // Slot nibble is `index + 1`; 0 and slots past MACRO_COUNT are invalid.
        const size_t slot = t[1] & 0x0F;
        if (slot == 0 || slot - 1 >= MACRO_COUNT) {
            return std::nullopt;
        }
        return action::Macro{slot - 1, from_wire(static_cast<uint8_t>(t[1] >> 4), t[2])};
    }
    default:
        return std::nullopt;
    }
}

// ---- macros ----------------------------------------------------------------

std::array<uint8_t, 3> MacroEvent::encode() const {
    struct Parts {
        uint8_t kind;
        bool up;
        uint8_t code;
    };
    const Parts p = std::visit(util::overloaded{
                                   [](const ev::Mouse& e) { return Parts{0x10, e._1 == Edge::Up, e._0}; },
                                   [](const ev::Mods& e) { return Parts{0x20, e._1 == Edge::Up, e._0}; },
                                   [](const ev::Key& e) { return Parts{0x30, e._1 == Edge::Up, e._0}; },
                                   [](const ev::MoveX& e) { return Parts{0x40, false, static_cast<uint8_t>(e._0)}; },
                                   [](const ev::MoveY& e) { return Parts{0x50, false, static_cast<uint8_t>(e._0)}; },
                                   [](const ev::Wheel& e) { return Parts{0x60, false, static_cast<uint8_t>(e._0)}; },
                               },
                               static_cast<const Ev::variant&>(ev));
    const uint16_t delay = std::min(delay_ms, DELAY_MAX_MS);
    return {static_cast<uint8_t>((static_cast<uint8_t>(p.up) << 7) | p.kind | static_cast<uint8_t>(delay >> 8)), static_cast<uint8_t>(delay),
            p.code};
}

std::optional<MacroEvent> MacroEvent::decode(std::array<uint8_t, 3> b) {
    const Edge edge = (b[0] & 0x80) != 0 ? Edge::Up : Edge::Down;
    Ev e;
    switch (b[0] & 0x70) {
    case 0x10:
        e = ev::Mouse{b[2], edge};
        break;
    case 0x20:
        e = ev::Mods{b[2], edge};
        break;
    case 0x30:
        e = ev::Key{b[2], edge};
        break;
    case 0x40:
        e = ev::MoveX{static_cast<int8_t>(b[2])};
        break;
    case 0x50:
        e = ev::MoveY{static_cast<int8_t>(b[2])};
        break;
    case 0x60:
        e = ev::Wheel{static_cast<int8_t>(b[2])};
        break;
    default:
        return std::nullopt;
    }
    const auto delay_ms = static_cast<uint16_t>(((b[0] & 0x0F) << 8) | b[1]);
    return MacroEvent{e, delay_ms};
}

namespace {

// Highest HID keyboard usage the vendor key table maps (F24).
constexpr uint8_t KEY_USAGE_MAX = 0x91;
constexpr uint8_t MOUSE_MASK = MB_LEFT | MB_RIGHT | MB_MIDDLE | MB_BACK | MB_FORWARD;

} // namespace

Action Action::sanitized() const {
    if (const auto* f = std::get_if<action::Fire>(this)) {
        return action::Fire{std::max(f->interval, FIRE_MIN_MS), f->loops};
    }
    if (const auto* k = std::get_if<action::Key>(this)) {
        if (k->usage == 0 || k->usage > KEY_USAGE_MAX) {
            return action::Disable{};
        }
        return action::Key{static_cast<uint8_t>(k->mods & 0x0F), k->usage};
    }
    if (const auto* m = std::get_if<action::Mouse>(this)) {
        if (m->_0 == 0 || (m->_0 & ~MOUSE_MASK) != 0) {
            return action::Disable{};
        }
    }
    return *this;
}

namespace {

// Release events for presses that have no release yet, in press order.
std::vector<Ev> held_presses(std::span<const MacroEvent> events) {
    std::vector<Ev> held;
    for (const MacroEvent& e : events) {
        std::optional<Ev> release;
        bool down = false;
        if (const auto* k = std::get_if<ev::Key>(&e.ev)) {
            release = ev::Key{k->_0, Edge::Up};
            down = k->_1 == Edge::Down;
        } else if (const auto* m = std::get_if<ev::Mods>(&e.ev)) {
            release = ev::Mods{m->_0, Edge::Up};
            down = m->_1 == Edge::Down;
        } else if (const auto* b = std::get_if<ev::Mouse>(&e.ev)) {
            release = ev::Mouse{b->_0, Edge::Up};
            down = b->_1 == Edge::Down;
        }
        if (!release) {
            continue;
        }

        std::erase(held, *release);
        if (down) {
            held.push_back(*release);
        }
    }
    return held;
}

} // namespace

std::vector<MacroEvent> balance(std::vector<MacroEvent> events) {
    while (true) {
        const std::vector<Ev> held = held_presses(events);
        if (events.size() + held.size() <= MACRO_MAX_EVENTS) {
            for (const Ev& e : held) {
                events.push_back(MacroEvent{e, 0});
            }
            return events;
        }
        const size_t keep = MACRO_MAX_EVENTS - std::min(held.size(), MACRO_MAX_EVENTS);
        events.resize(std::min(events.size(), keep));
    }
}

namespace {

// Macro slot per button: distinct macros get slots 1, 2, … in button order.
// Each entry is (slot, macro index).
std::array<std::optional<std::pair<uint8_t, size_t>>, BUTTON_COUNT> assign_slots(const std::array<Action, BUTTON_COUNT>& actions) {
    std::vector<size_t> seen;
    std::array<std::optional<std::pair<uint8_t, size_t>>, BUTTON_COUNT> out{};
    for (size_t b = 0; b < actions.size(); b++) {
        const auto* m = std::get_if<action::Macro>(&actions[b]);
        if (m == nullptr) {
            continue;
        }

        const size_t index = m->index;
        auto it = std::ranges::find(seen, index);
        size_t pos = static_cast<size_t>(it - seen.begin());
        if (it == seen.end()) {
            seen.push_back(index);
            pos = seen.size() - 1;
        }
        out[b] = std::pair{static_cast<uint8_t>(static_cast<uint8_t>(pos) + 1), index};
    }
    return out;
}

std::vector<std::array<uint8_t, REPORT_LEN>> macro_chunks(std::span<const MacroEvent> events, uint8_t slot,
                                                          const std::function<uint8_t()>& seq) {
    std::vector<uint8_t> bytes;
    for (const MacroEvent& e : events.first(std::min(events.size(), MACRO_MAX_EVENTS))) {
        const auto enc = e.encode();
        bytes.insert(bytes.end(), enc.begin(), enc.end());
    }
    const size_t total = std::clamp<size_t>((bytes.size() + CHUNK_BYTES - 1) / CHUNK_BYTES, 1, MAX_CHUNKS);

    std::vector<std::array<uint8_t, REPORT_LEN>> out;
    for (size_t k = 0; k < total; k++) {
        // Bytes of chunk `k`; empty when the macro has none.
        const size_t from = std::min(k * CHUNK_BYTES, bytes.size());
        const size_t len = std::min(bytes.size() - from, CHUNK_BYTES);
        std::vector<uint8_t> d = {slot};
        d.insert(d.end(), bytes.begin() + static_cast<std::ptrdiff_t>(from), bytes.begin() + static_cast<std::ptrdiff_t>(from + len));

        auto f = frame(CMD_MACRO, seq(), d);
        f[5] = static_cast<uint8_t>((static_cast<uint8_t>(k) << 4) | static_cast<uint8_t>(total));
        out.push_back(f);
    }
    return out;
}

} // namespace

std::vector<std::array<uint8_t, REPORT_LEN>> button_frames(const std::array<Action, BUTTON_COUNT>& actions,
                                                           std::span<const std::vector<MacroEvent>> macros,
                                                           const std::function<uint8_t()>& seq) {
    const auto slots = assign_slots(actions);
    std::vector<std::array<uint8_t, REPORT_LEN>> out;

    for (size_t b = 0; b < actions.size(); b++) {
        const uint8_t slot = slots[b] ? slots[b]->first : 0;
        const auto t = actions[b].triple(slot);
        const std::array<uint8_t, 4> d = {static_cast<uint8_t>(b), t[0], t[1], t[2]};
        out.push_back(frame(CMD_BUTTON, seq(), d));
    }

    std::vector<uint8_t> sent;
    for (const auto& s : slots) {
        if (!s) {
            continue;
        }
        const auto [slot, index] = *s;
        if (std::ranges::find(sent, slot) != sent.end()) {
            continue;
        }
        sent.push_back(slot);

        // A missing macro list programs an empty macro.
        const std::span<const MacroEvent> events = index < macros.size() ? std::span<const MacroEvent>(macros[index]) : std::span<const MacroEvent>{};
        const auto chunks = macro_chunks(events, slot, seq);
        out.insert(out.end(), chunks.begin(), chunks.end());
    }
    return out;
}

} // namespace protocol::buttons

#ifdef WHISKER_TESTS
#include "test.hpp"

namespace {

using namespace protocol;

std::function<uint8_t()> zero() {
    return [] { return uint8_t{0}; };
}

std::vector<uint8_t> vec(std::span<const uint8_t> s) {
    return {s.begin(), s.end()};
}

MacroEvent down(uint8_t k) {
    return MacroEvent{ev::Key{k, Edge::Down}, 5};
}

} // namespace

TEST_CASE("spec_example_macro") {
    // docs/protocol.md §5: slot 1, "A down, 172 ms, A up, 47 ms", once.
    auto actions = DEFAULT_ACTIONS;
    actions[3] = action::Macro{0, macro_mode::Times{1}};
    const uint8_t a = 0x04;
    const std::vector<std::vector<MacroEvent>> m = {{MacroEvent{ev::Key{a, Edge::Down}, 172}, MacroEvent{ev::Key{a, Edge::Up}, 47}}};
    const auto frames = button_frames(actions, m, zero());

    CHECK_EQ(frames.size(), BUTTON_COUNT + 1);
    CHECK((vec(std::span(frames[3]).subspan(2, 9)) == std::vector<uint8_t>{0x04, 0, 0, 0x01, 0x04, 0x03, 0x90, 0x21, 0x01}));
    CHECK((vec(std::span(frames[6]).first(14)) ==
           std::vector<uint8_t>{0x0C, 0x01, 0x0E, 0, 0, 0x01, 0x07, 0x01, 0x30, 0xAC, 0x04, 0xB0, 0x2F, 0x04}));
}

TEST_CASE("default_triples") {
    std::vector<std::array<uint8_t, 3>> t;
    for (const Action& a : DEFAULT_ACTIONS) {
        t.push_back(a.triple(0));
    }
    const std::vector<std::array<uint8_t, 3>> want = {{0x10, 1, 0}, {0x10, 2, 0}, {0x10, 4, 0}, {0x10, 8, 0}, {0x10, 0x10, 0}, {0x40, 1, 0}};
    CHECK(t == want);
}

TEST_CASE("long_macro_is_chunked") {
    const MacroEvent e{ev::Key{0x04, Edge::Down}, 10};
    const auto seq = zero();
    const std::vector<MacroEvent> events(10, e);
    const auto f = macro_chunks(events, 2, seq);
    CHECK_EQ(f.size(), size_t{2});
    CHECK_EQ(f[0][5], 0x02);
    CHECK_EQ(f[0][6], 26);
    CHECK_EQ(f[0][7], 2);
    CHECK_EQ(f[1][5], 0x12);
    CHECK_EQ(f[1][6], 6);
}

TEST_CASE("shared_macro_gets_one_slot") {
    auto actions = DEFAULT_ACTIONS;
    actions[3] = action::Macro{4, macro_mode::Toggle{}};
    actions[4] = action::Macro{4, macro_mode::WhileHeld{}};
    const std::vector<std::vector<MacroEvent>> macros(MACRO_COUNT);
    const auto frames = button_frames(actions, macros, zero());
    CHECK_EQ(frames.size(), BUTTON_COUNT + 1);
    CHECK_EQ(frames[3][9], 0x41);
    CHECK_EQ(frames[4][9], 0x11);
}

TEST_CASE("stored_triples_roundtrip") {
    const std::array<Action, 7> all = {
        Action{action::Disable{}},
        Action{action::Fire{50, 3}},
        Action{action::Dpi{DpiAction::Down}},
        Action{action::SwitchEffect{}},
        Action{action::Key{MOD_CTRL, 0x06}},
        Action{action::Consumer{0x0192}},
        Action{action::Macro{5, macro_mode::Times{3}}},
    };
    for (const Action& a : all) {
        CHECK(Action::from_triple(a.to_stored()) == std::optional<Action>(a));
    }
}

TEST_CASE("balance_releases_held_keys") {
    // Alt held (Alt+Tab left the window), A pressed and released.
    const MacroEvent alt{ev::Mods{0x04, Edge::Down}, 5};
    const MacroEvent a_up{ev::Key{0x04, Edge::Up}, 5};
    const auto out = balance({alt, down(0x04), a_up});
    CHECK_EQ(out.size(), size_t{4});
    CHECK((out[3] == MacroEvent{ev::Mods{0x04, Edge::Up}, 0}));
}

TEST_CASE("balance_keeps_room_under_cap") {
    std::vector<MacroEvent> full;
    for (size_t i = 0; i < MACRO_MAX_EVENTS; i++) {
        full.push_back(down(static_cast<uint8_t>(0x04 + i % 20)));
    }
    const auto out = balance(full);
    CHECK(out.size() <= MACRO_MAX_EVENTS);
    CHECK(held_presses(out).empty());
}

TEST_CASE("sanitize_bounds_values") {
    CHECK((Action{action::Fire{0, 1}}.sanitized() == Action{action::Fire{FIRE_MIN_MS, 1}}));
    CHECK((Action{action::Key{0xFF, 0xF0}}.sanitized() == Action{action::Disable{}}));
    CHECK((Action{action::Mouse{0x40}}.sanitized() == Action{action::Disable{}}));
    CHECK((Action{action::Mouse{MB_BACK}}.sanitized() == Action{action::Mouse{MB_BACK}}));
}

TEST_CASE("event_roundtrip_and_delay_clamp") {
    const MacroEvent e{ev::MoveY{-5}, 9999};
    const MacroEvent d = util::must(MacroEvent::decode(e.encode()));
    CHECK((d == MacroEvent{ev::MoveY{-5}, DELAY_MAX_MS}));
}
#endif
