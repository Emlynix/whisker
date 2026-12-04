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
#include "tray.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <span>
#include <utility>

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
// The logo's nose: the app's accent.
constexpr uint32_t NOSE = 0xff7a3d;

// `(x0, x1, y0, y1)`: columns `x0..x1` by rows `y0..y1`.
struct Box {
    int32_t x0;
    int32_t x1;
    int32_t y0;
    int32_t y1;
};

// Body of the mouse: outer box, 2 px frame.
constexpr Box BODY = {8, 24, 10, 32};
constexpr int32_t STROKE = 2;
// Row under the two main buttons.
constexpr int32_t SPLIT_Y = 17;
// The least fill shown, so 1 % is not an empty body.
constexpr int32_t FILL_MIN_PCT = 8;

using Point = std::pair<int32_t, int32_t>;

// Canvas of the glyph: `0xAARRGGBB`, row by row from the top.
struct Canvas {
    std::vector<uint32_t> px;

    void put(int32_t x, int32_t y, uint32_t rgb) {
        if (x >= 0 && x < SIZE && y >= 0 && y < SIZE) {
            px[static_cast<size_t>(y * SIZE + x)] = 0xFF00'0000u | rgb;
        }
    }

    // Fills `x0..x1` by `y0..y1`.
    void rect(Box b, uint32_t rgb) {
        for (int32_t y = b.y0; y < b.y1; y++) {
            for (int32_t x = b.x0; x < b.x1; x++) {
                put(x, y, rgb);
            }
        }
    }

    // A 2 px thick line through the points, one pixel step at a time.
    void trace(std::span<const Point> pts, uint32_t rgb) {
        for (size_t i = 0; i + 1 < pts.size(); i++) {
            const auto [x0, y0] = pts[i];
            const auto [x1, y1] = pts[i + 1];
            const int32_t steps = std::max({std::abs(x1 - x0), std::abs(y1 - y0), 1});
            for (int32_t k = 0; k <= steps; k++) {
                const int32_t x = x0 + (x1 - x0) * k / steps;
                const int32_t y = y0 + (y1 - y0) * k / steps;
                rect({x, x + 1, y, y + STROKE}, rgb);
            }
        }
    }
};

} // namespace

// The glyph as `ICON_SIZE`² pixels `0xAARRGGBB`, row by row from the top.
std::vector<uint32_t> glyph(Level level) {
    // Whiskers of the left side, fanning out from the nose; the right
    // side mirrors them. Two straight ones: at 16 px more would blur.
    constexpr std::array<std::array<Point, 2>, 2> WHISKERS = {{{{{11, 3}, {1, 0}}}, {{{11, 6}, {1, 8}}}}};
    Canvas c{std::vector<uint32_t>(static_cast<size_t>(SIZE * SIZE), 0u)};
    const uint32_t frame = level == Level{level::Offline{}} ? FRAME_OFF : FRAME;
    const auto [x0, x1, y0, y1] = BODY;

    // The charge first: frame and split line go over it.
    if (const auto* b = std::get_if<level::Battery>(&level)) {
        uint32_t color = GREEN;
        if (b->charging) {
            color = BLUE;
        } else if (b->pct <= LOW) {
            color = RED;
        } else if (b->pct <= MID) {
            color = AMBER;
        }
        const int32_t inner = (y1 - STROKE) - (y0 + STROKE);
        const int32_t height = std::max(inner * std::clamp(static_cast<int32_t>(b->pct), FILL_MIN_PCT, 100) / 100, STROKE);
        c.rect({x0 + STROKE, x1 - STROKE, y1 - STROKE - height, y1 - STROKE}, color);
    }

    // Body: a frame with its corners cut, like the logo's chamfers.
    c.rect({x0 + STROKE, x1 - STROKE, y0, y0 + STROKE}, frame);
    c.rect({x0 + STROKE, x1 - STROKE, y1 - STROKE, y1}, frame);
    c.rect({x0, x0 + STROKE, y0 + STROKE, y1 - STROKE}, frame);
    c.rect({x1 - STROKE, x1, y0 + STROKE, y1 - STROKE}, frame);
    // The two buttons: a line between them and one under them.
    const int32_t mid = (x0 + x1) / 2;
    c.rect({mid - 1, mid + 1, y0, SPLIT_Y}, frame);
    c.rect({x0, x1, SPLIT_Y, SPLIT_Y + STROKE}, frame);

    for (const auto& whisker : WHISKERS) {
        c.trace(whisker, frame);
        std::array<Point, 2> mirrored{};
        std::ranges::transform(whisker, mirrored.begin(), [](Point p) { return Point{SIZE - 1 - p.first, p.second}; });
        c.trace(mirrored, frame);
    }
    c.rect({mid - 2, mid + 2, 3, 7}, NOSE);
    return std::move(c.px);
}

} // namespace tray

#ifdef WHISKER_TESTS
#include <cstdio>
#include <filesystem>
#include <string>

#include "test.hpp"

using namespace tray;

namespace {

// Pixels of `rgb` in the glyph.
size_t count(std::span<const uint32_t> px, uint32_t rgb) {
    return static_cast<size_t>(std::ranges::count(px, 0xFF00'0000u | rgb));
}

Level battery(uint8_t pct, bool charging) {
    return level::Battery{.pct = pct, .charging = charging};
}

} // namespace

TEST_CASE("body_fills_with_the_charge") {
    const auto low = glyph(battery(30, false));
    const auto high = glyph(battery(90, false));
    CHECK(count(high, GREEN) > 2 * count(low, AMBER));
    CHECK_EQ(count(low, GREEN), size_t{0});

    // Colors tell the state: red when low, blue while charging.
    CHECK(count(glyph(battery(10, false)), RED) > 0);
    CHECK(count(glyph(battery(10, true)), BLUE) > 0);
    // Nearly empty still shows a sliver.
    CHECK(count(glyph(battery(1, false)), RED) > 0);
}

TEST_CASE("offline_is_an_empty_grey_mouse") {
    const auto off = glyph(level::Offline{});
    CHECK(count(off, FRAME_OFF) > 0);
    for (const uint32_t fill : {GREEN, AMBER, RED, BLUE, FRAME}) {
        CHECK_EQ(count(off, fill), size_t{0});
    }
    CHECK_EQ(off.size(), ICON_SIZE * ICON_SIZE);
}

TEST_CASE("glyph_is_symmetric") {
    const auto px = glyph(battery(60, false));
    for (int32_t y = 0; y < SIZE; y++) {
        for (int32_t x = 0; x < SIZE / 2; x++) {
            const uint32_t l = px[static_cast<size_t>(y * SIZE + x)];
            const uint32_t r = px[static_cast<size_t>(y * SIZE + SIZE - 1 - x)];
            if (l != r) {
                std::printf("      row %d, column %d\n", y, x);
            }
            CHECK_EQ(l, r);
        }
    }
}

// Writes the glyphs side by side as a PPM, for a look at them:
// `whisker_tests --no-skip --test-case=tray_preview*`, then open the printed file (Rust:
// `target/tray-preview.ppm`; here the temp folder, there is no target).
TEST_CASE("tray_preview" * doctest::skip()) {
    constexpr size_t SCALE = 8;
    constexpr std::array<uint8_t, 3> BG = {0x20, 0x22, 0x28};
    const std::array<Level, 6> levels = {
        battery(100, false), battery(78, false), battery(40, false), battery(12, false), battery(55, true), Level{level::Offline{}},
    };
    const size_t w = levels.size() * ICON_SIZE * SCALE;
    const size_t h = ICON_SIZE * SCALE;
    std::string out = "P6\n" + std::to_string(w) + " " + std::to_string(h) + "\n255\n";
    std::vector<std::vector<uint32_t>> glyphs;
    for (const Level& l : levels) {
        glyphs.push_back(glyph(l));
    }
    for (size_t y = 0; y < h; y++) {
        for (size_t x = 0; x < w; x++) {
            const uint32_t p = glyphs[x / (ICON_SIZE * SCALE)][(y / SCALE) * ICON_SIZE + (x / SCALE) % ICON_SIZE];
            if (p >> 24 == 0) {
                out.append(reinterpret_cast<const char*>(BG.data()), BG.size());
                continue;
            }
            out += static_cast<char>(p >> 16);
            out += static_cast<char>(p >> 8);
            out += static_cast<char>(p);
        }
    }
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "tray-preview.ppm";
    FILE* f = std::fopen(path.string().c_str(), "wb");
    CHECK(f != nullptr);
    if (f == nullptr) {
        return;
    }
    std::fwrite(out.data(), 1, out.size(), f);
    std::fclose(f);
    std::printf("      %s\n", path.string().c_str());
}
#endif
