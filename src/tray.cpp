// Tray icon content: the charge level and a battery glyph whose fill
// shows it. Platform backends put the glyph into the notification area.
//
//   +--------------+-+
//   |██████████    | |   green > 50 %, amber > 20 %, red below,
//   +--------------+-+   blue while charging, empty when offline
#include "tray.hpp"

#include <algorithm>

#include "util.hpp"

namespace tray {

namespace {

constexpr int32_t SIZE = static_cast<int32_t>(ICON_SIZE);
constexpr uint8_t LOW = 20;
constexpr uint8_t MID = 50;

constexpr uint32_t GREEN = 0x3ddc84;
constexpr uint32_t AMBER = 0xffb020;
constexpr uint32_t RED = 0xff4d4f;
constexpr uint32_t BLUE = 0x3ab8ff;
constexpr uint32_t FRAME = 0xe8ecf2;
constexpr uint32_t FRAME_OFF = 0x808894;

} // namespace

// Battery glyph as `ICON_SIZE`² pixels `0xAARRGGBB`, row by row from the top.
std::vector<uint32_t> glyph(Level level) {
    std::vector<uint32_t> px(static_cast<size_t>(SIZE * SIZE), 0u);
    const auto put = [&](int32_t x, int32_t y, uint32_t rgb) {
        const size_t i = static_cast<size_t>(y * SIZE + x);
        // Rust indexes the Vec and panics out of range.
        if (i >= px.size()) {
            util::unreachable();
        }
        px[i] = 0xFF00'0000u | rgb;
    };

    // Body 2..27 x 8..24 with a 2 px frame, terminal 27..30 x 13..19.
    const int32_t x0 = 2, x1 = 27, y0 = 8, y1 = 24;
    const uint32_t frame = level == Level{level::Offline{}} ? FRAME_OFF : FRAME;
    for (int32_t y = y0; y < y1; y++) {
        for (int32_t x = x0; x < x1; x++) {
            if (x < x0 + 2 || x >= x1 - 2 || y < y0 + 2 || y >= y1 - 2) {
                put(x, y, frame);
            }
        }
    }
    for (int32_t y = 13; y < 19; y++) {
        for (int32_t x = x1; x < x1 + 3; x++) {
            put(x, y, frame);
        }
    }

    const auto* b = std::get_if<level::Battery>(&level);
    if (b == nullptr) {
        return px;
    }

    uint32_t color = GREEN;
    if (b->charging) {
        color = BLUE;
    } else if (b->pct <= LOW) {
        color = RED;
    } else if (b->pct <= MID) {
        color = AMBER;
    }
    const int32_t inner = (x1 - 4) - (x0 + 4);
    const int32_t width = std::max(inner * static_cast<int32_t>(std::max<uint8_t>(b->pct, 8)) / 100, 2);
    for (int32_t y = y0 + 4; y < y1 - 4; y++) {
        for (int32_t x = x0 + 4; x < x0 + 4 + width; x++) {
            put(x, y, color);
        }
    }

    return px;
}

} // namespace tray
