// Tray icon content: the charge level and a battery glyph whose fill
// shows it. Platform backends put the glyph into the notification area.
//
//   +--------------+-+
//   |██████████    | |   green > 50 %, amber > 20 %, red below,
//   +--------------+-+   blue while charging, empty when offline
#pragma once

#include <cstddef>
#include <cstdint>
#include <variant>
#include <vector>

namespace tray {

// Edge of the square glyph in pixels.
inline constexpr size_t ICON_SIZE = 32;

enum class TrayAction {
    Open,
    About,
    Quit,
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

// Battery glyph as `ICON_SIZE`² pixels `0xAARRGGBB`, row by row from the top.
std::vector<uint32_t> glyph(Level level);

} // namespace tray
