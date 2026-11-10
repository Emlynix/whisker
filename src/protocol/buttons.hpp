// Button remapping (cmd 0x04) and macros (cmd 0x0E), see docs/protocol.md §4–5.
//
//   cmd 0x04, one frame per button:  [7]=button [8..10]=action triple
//   cmd 0x0E, macro chunks:          [5]=(chunk<<4)|total [6]=len+1 [7]=slot [8..]=events
//   event (3 bytes):                 up<<7 | type | delay>>8,  delay & FF,  code
//
// Data-carrying enums are `struct E : std::variant<e::A, ..>` with the
// variant structs in namespace `e` (snake case); tuple fields are `_0`, `_1`.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <variant>
#include <vector>

#include "protocol.hpp"

namespace protocol::buttons {

inline constexpr size_t BUTTON_COUNT = 6;
inline constexpr size_t MACRO_COUNT = 6;
// 15 chunks x 25 bytes / 3 bytes per event.
inline constexpr size_t MACRO_MAX_EVENTS = 125;
inline constexpr uint16_t DELAY_MAX_MS = 0x0FFF;

// Mouse button bits used in actions and macro events.
inline constexpr uint8_t MB_LEFT = 0x01;
inline constexpr uint8_t MB_RIGHT = 0x02;
inline constexpr uint8_t MB_MIDDLE = 0x04;
inline constexpr uint8_t MB_BACK = 0x08;
inline constexpr uint8_t MB_FORWARD = 0x10;

// Modifier bits of keyboard actions: Ctrl, Shift, Alt, Win.
inline constexpr uint8_t MOD_CTRL = 0x01;
inline constexpr uint8_t MOD_SHIFT = 0x02;
inline constexpr uint8_t MOD_ALT = 0x04;
inline constexpr uint8_t MOD_WIN = 0x08;

enum class DpiAction {
    Loop = 1,
    Up = 2,
    Down = 3,
};

namespace macro_mode {
// Plays `n` times per press.
struct Times {
    uint8_t _0 = 0;
    bool operator==(const Times&) const = default;
};
// Repeats while the button is held.
struct WhileHeld {
    bool operator==(const WhileHeld&) const = default;
};
// Starts on one press, stops on the next.
struct Toggle {
    bool operator==(const Toggle&) const = default;
};
} // namespace macro_mode

// How a macro bound to a button repeats.
// (Its private `wire` / `from_wire` live in buttons.cpp as free functions.)
struct MacroMode : std::variant<macro_mode::Times, macro_mode::WhileHeld, macro_mode::Toggle> {
    using variant::variant;
    bool operator==(const MacroMode&) const = default;
};

namespace action {
struct Disable {
    bool operator==(const Disable&) const = default;
};
// Mouse button bit, e.g. `MB_LEFT`.
struct Mouse {
    uint8_t _0 = 0;
    bool operator==(const Mouse&) const = default;
};
// Repeated click: interval in ms (5..255), loops (0 = while held).
struct Fire {
    uint8_t interval = 0;
    uint8_t loops = 0;
    bool operator==(const Fire&) const = default;
};
struct Dpi {
    DpiAction _0 = DpiAction::Loop;
    bool operator==(const Dpi&) const = default;
};
struct SwitchEffect {
    bool operator==(const SwitchEffect&) const = default;
};
// Key with modifiers: `mods` = `MOD_*` bits, `usage` = HID keyboard usage.
struct Key {
    uint8_t mods = 0;
    uint8_t usage = 0;
    bool operator==(const Key&) const = default;
};
// HID consumer usage (media keys), e.g. 0xCD play/pause.
struct Consumer {
    uint16_t _0 = 0;
    bool operator==(const Consumer&) const = default;
};
// Macro by app index 0..MACRO_COUNT; the wire slot is assigned on send.
struct Macro {
    size_t index = 0;
    MacroMode mode;
    bool operator==(const Macro&) const = default;
};
} // namespace action

// What a mouse button does.
struct Action : std::variant<action::Disable, action::Mouse, action::Fire, action::Dpi, action::SwitchEffect, action::Key,
                             action::Consumer, action::Macro> {
    using variant::variant;
    bool operator==(const Action&) const = default;

    // Wire triple. `slot` is the 1-based macro slot for `Macro` actions.
    std::array<uint8_t, 3> triple(uint8_t slot) const;

    // Storage form: the macro "slot" nibble holds `index + 1`.
    std::array<uint8_t, 3> to_stored() const;

    // Parses a stored or vendor triple. `None` for unknown kinds.
    static std::optional<Action> from_triple(std::array<uint8_t, 3> t);

    // Values a hand-edited config could carry, made safe for the firmware:
    // fire interval clamped, unknown keys or mouse bits become `Disable`.
    Action sanitized() const;
};

// Factory layout in device order: L, R, M, Back, Forward, DPI.
inline constexpr std::array<Action, BUTTON_COUNT> DEFAULT_ACTIONS = {
    Action{action::Mouse{MB_LEFT}},
    Action{action::Mouse{MB_RIGHT}},
    Action{action::Mouse{MB_MIDDLE}},
    Action{action::Mouse{MB_BACK}},
    Action{action::Mouse{MB_FORWARD}},
    Action{action::Dpi{DpiAction::Loop}},
};

enum class Edge {
    Down,
    Up,
};

namespace ev {
// HID keyboard usage.
struct Key {
    uint8_t _0 = 0;
    Edge _1 = Edge::Down;
    bool operator==(const Key&) const = default;
};
// Modifier bit mask of usages E0..E7 (01 LCtrl, 02 LShift, 04 LAlt, 08 LWin…).
struct Mods {
    uint8_t _0 = 0;
    Edge _1 = Edge::Down;
    bool operator==(const Mods&) const = default;
};
struct Mouse {
    uint8_t _0 = 0;
    Edge _1 = Edge::Down;
    bool operator==(const Mouse&) const = default;
};
struct MoveX {
    int8_t _0 = 0;
    bool operator==(const MoveX&) const = default;
};
struct MoveY {
    int8_t _0 = 0;
    bool operator==(const MoveY&) const = default;
};
struct Wheel {
    int8_t _0 = 0;
    bool operator==(const Wheel&) const = default;
};
} // namespace ev

struct Ev : std::variant<ev::Key, ev::Mods, ev::Mouse, ev::MoveX, ev::MoveY, ev::Wheel> {
    using variant::variant;
    bool operator==(const Ev&) const = default;
};

// One macro step; `delay_ms` is the pause after it (0..=4095).
struct MacroEvent {
    Ev ev;
    uint16_t delay_ms = 0;

    bool operator==(const MacroEvent&) const = default;

    std::array<uint8_t, 3> encode() const;
    static std::optional<MacroEvent> decode(std::array<uint8_t, 3> b);
};

// Fire-key interval range accepted by the vendor dialog.
inline constexpr uint8_t FIRE_MIN_MS = 5;

// Every press gets a release: keys still held at the end (e.g. Alt after
// Alt+Tab left the window) are released with 0 ms delay, and the list is
// cut so those releases fit under `MACRO_MAX_EVENTS`.
std::vector<MacroEvent> balance(std::vector<MacroEvent> events);

// All frames that program the buttons: one cmd 0x04 per button, then the
// cmd 0x0E chunks of every bound macro. `seq` hands out sequence numbers
// (Rust `impl FnMut() -> u8`).
std::vector<std::array<uint8_t, REPORT_LEN>> button_frames(const std::array<Action, BUTTON_COUNT>& actions,
                                                           std::span<const std::vector<MacroEvent>> macros,
                                                           const std::function<uint8_t()>& seq);

} // namespace protocol::buttons
