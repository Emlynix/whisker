// Tray icon content: the charge level and the logo, whose body fills
// like a battery. Platform backends put the glyph into the notification
// area.
//
//      ╲        ╱
//       ─── ■ ───     whiskers and nose
//      ╱        ╲
//       ┌──┬──┐
//       ├──┴──┤       body: fills from the bottom with the charge:
//       │█████│       green > 50 %, amber > 20 %, red below,
//       │█████│       blue while charging, empty when offline
//       └─────┘
#pragma once

#include <cstddef>
#include <cstdint>
#include <variant>
#include <vector>

namespace tray {

// Edge of the square glyph in pixels.
inline constexpr size_t ICON_SIZE = 32;

namespace tray_action {
struct Open {
    bool operator==(const Open&) const = default;
};
struct About {
    bool operator==(const About&) const = default;
};
struct Quit {
    bool operator==(const Quit&) const = default;
};
// A profile picked in the menu, by its index.
struct Profile {
    size_t _0 = 0;
    bool operator==(const Profile&) const = default;
};
} // namespace tray_action

struct TrayAction : std::variant<tray_action::Open, tray_action::About, tray_action::Quit, tray_action::Profile> {
    using variant::variant;
    bool operator==(const TrayAction&) const = default;
};

namespace level {

struct Offline {
    bool operator==(const Offline&) const = default;
};

struct Battery {
    uint8_t pct = 0;
    bool charging = false;
    bool operator==(const Battery&) const = default;
};

} // namespace level

struct Level : std::variant<level::Offline, level::Battery> {
    using variant::variant;
    bool operator==(const Level&) const = default;
};

// The glyph as `ICON_SIZE`² pixels `0xAARRGGBB`, row by row from the top.
std::vector<uint32_t> glyph(Level level);

} // namespace tray
