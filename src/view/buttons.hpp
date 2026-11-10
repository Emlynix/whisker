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
//
// Drawing functions (pub(super)) are in view/internal.hpp.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

#include "protocol.hpp"

namespace view::buttons {

enum class Tab {
    Mouse,
    Media,
    Shortcuts,
    Keyboard,
    Fire,
    Macro,
    Other,
};

// Delay written between recorded macro steps.
namespace delay_mode {

struct Recorded {
    bool operator==(const Recorded&) const = default;
};

// Rust `DelayMode::Fixed(u16)`.
struct Fixed {
    uint16_t ms;
    bool operator==(const Fixed&) const = default;
};

} // namespace delay_mode

using DelayMode = std::variant<delay_mode::Recorded, delay_mode::Fixed>;

inline constexpr std::array<DelayMode, 4> DELAY_CHOICES = {
    DelayMode{delay_mode::Recorded{}},
    DelayMode{delay_mode::Fixed{10}},
    DelayMode{delay_mode::Fixed{50}},
    DelayMode{delay_mode::Fixed{100}},
};
inline constexpr std::array<uint8_t, 5> FIRE_INTERVALS = {10, 20, 30, 50, 100};
// 0 = repeat while held.
inline constexpr std::array<uint8_t, 5> FIRE_LOOPS = {0, 2, 3, 5, 10};
inline constexpr std::array<protocol::MacroMode, 5> MACRO_MODES = {
    protocol::MacroMode{protocol::macro_mode::Times{1}},
    protocol::MacroMode{protocol::macro_mode::Times{3}},
    protocol::MacroMode{protocol::macro_mode::Times{5}},
    protocol::MacroMode{protocol::macro_mode::WhileHeld{}},
    protocol::MacroMode{protocol::macro_mode::Toggle{}},
};

// State of the open "assign action" dialog.
struct Picker {
    size_t button;
    Tab tab;
    uint8_t mods;
    std::optional<uint8_t> key;
    // Waiting for the next key press.
    bool capturing;
    // `MOD_*` keys pressed during the capture.
    uint8_t held;
    uint8_t interval;
    uint8_t loops;
    size_t macro_index;
    protocol::MacroMode mode;
    // Preset picked on a one-click tab, applied with "Apply".
    std::optional<protocol::Action> chosen;

    // Opens on the tab matching the button's current action, prefilled.
    static Picker for_button(size_t button, protocol::Action current);

    // Action the "Apply" button assigns; `None` until one is complete.
    // Every tab applies the same way: pick, then Apply.
    std::optional<protocol::Action> built() const;

    bool operator==(const Picker&) const = default;
};

std::string_view button_name(size_t i);

// "Ctrl + Shift + C".
std::string combo(uint8_t mods, uint8_t usage);

// Human-readable action, e.g. "Copy (Ctrl + C)", "Macro 2 · while held".
std::string action_label(protocol::Action a);

} // namespace view::buttons
