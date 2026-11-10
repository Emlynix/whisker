// Windows virtual keys -> HID keyboard usages (what the mouse firmware
// sends) and short display names. Pure tables, no I/O.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace keys {

// HID usage for a virtual key, `None` for modifiers and unsupported keys.
std::optional<uint8_t> hid_of(uint16_t vk);

// Short name of a HID usage, e.g. `0x04` -> "A", `0x3A` -> "F1".
std::string name_of(uint8_t usage);

// Modifier keys as macro modifier bits (HID usages E0..E7).
// `extended` distinguishes right Ctrl/Alt; right Shift has its own vk.
std::optional<uint8_t> macro_mod_of(uint16_t vk, bool extended);

// Name of macro modifier bits, e.g. `0x01` -> "Ctrl".
std::string_view mod_name(uint8_t bits);

} // namespace keys
