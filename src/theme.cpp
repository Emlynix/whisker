// Color themes. `System` follows the OS light/dark app setting.
#include "theme.hpp"

#include <atomic>
#include <cstdint>

#include "platform/platform.hpp"
#include "util.hpp"

namespace theme {

namespace {

// The fifteen role colors plus warning and error, as `0xRRGGBB`.
struct Tokens {
    uint32_t bg;
    uint32_t side;
    uint32_t panel;
    uint32_t sel;
    uint32_t line;
    uint32_t line2;
    uint32_t text;
    uint32_t muted;
    uint32_t acc;
    uint32_t acc_fill;
    uint32_t acc_on;
    uint32_t acc_soft;
    uint32_t ok;
    uint32_t input;
    uint32_t track;
    uint32_t warn;
    uint32_t bad;
};

constexpr Theme make(std::string_view id, std::string_view name, bool dark, const Tokens& t) {
    const auto rgb = Color::rgb;
    return Theme{
        .id = id,
        .name = name,
        .dark = dark,
        .bg = rgb(t.bg),
        .side = rgb(t.side),
        .panel = rgb(t.panel),
        .sel = rgb(t.sel),
        .line = rgb(t.line),
        .line2 = rgb(t.line2),
        .text = rgb(t.text),
        .muted = rgb(t.muted),
        .acc = rgb(t.acc),
        .acc_fill = rgb(t.acc_fill),
        .acc_on = rgb(t.acc_on),
        .acc_soft = rgb(t.acc_soft),
        .ok = rgb(t.ok),
        .input = rgb(t.input),
        .track = rgb(t.track),
        .warn = rgb(t.warn),
        .bad = rgb(t.bad),
        .scrim = Color{0x000000, static_cast<uint8_t>(dark ? 0xa0 : 0x60)},

        .card = rgb(t.panel),
        .card_hi = rgb(t.panel),
        .border = rgb(t.line),
        .hover = rgb(t.sel),
        .subtle = rgb(t.muted),
        .faint = rgb(t.line2),
        .accent = rgb(t.acc),
        .accent_soft = rgb(t.acc_soft),
        .accent_hover = rgb(t.acc),
        .on_accent = rgb(t.acc_on),
        .good = rgb(t.ok),
    };
}

} // namespace

// The design's four palettes. More can follow; a theme is only colors.
const std::array<Theme, 4> THEMES = {
    make("dark", "Dark", true, Tokens{
        .bg = 0x141517, .side = 0x101113, .panel = 0x191a1d, .sel = 0x22242a, .line = 0x2c2e34, .line2 = 0x3e414a,
        .text = 0xe5e5e3, .muted = 0xa0a2a8, .acc = 0xff7a3d, .acc_fill = 0xff7a3d, .acc_on = 0x141517, .acc_soft = 0x33221a,
        .ok = 0x5cc48a, .input = 0x0f1012, .track = 0x2c2e34, .warn = 0xffb020, .bad = 0xff6b6b,
    }),
    make("light", "Light", false, Tokens{
        .bg = 0xeeeeec, .side = 0xf7f7f5, .panel = 0xfcfcfb, .sel = 0xe6e6e3, .line = 0xd3d3ce, .line2 = 0xb5b5af,
        .text = 0x1b1b1a, .muted = 0x5c5c58, .acc = 0xc2410c, .acc_fill = 0xf25a1d, .acc_on = 0x1b1b1a, .acc_soft = 0xfdede5,
        .ok = 0x2e7d32, .input = 0xffffff, .track = 0xdcdcd8, .warn = 0x8a5200, .bad = 0xc62828,
    }),
    make("tokyo", "Tokyo Night", true, Tokens{
        .bg = 0x1a1b26, .side = 0x16161e, .panel = 0x1f2335, .sel = 0x2a2f45, .line = 0x2f344c, .line2 = 0x414868,
        .text = 0xc0caf5, .muted = 0x9aa5ce, .acc = 0xff9e64, .acc_fill = 0xff9e64, .acc_on = 0x1a1b26, .acc_soft = 0x3a2e35,
        .ok = 0x9ece6a, .input = 0x16161e, .track = 0x2f344c, .warn = 0xe0af68, .bad = 0xf7768e,
    }),
    make("dracula", "Dracula", true, Tokens{
        .bg = 0x282a36, .side = 0x21222c, .panel = 0x2c2e3b, .sel = 0x393b4c, .line = 0x3e4052, .line2 = 0x50536a,
        .text = 0xf8f8f2, .muted = 0xb4b8cf, .acc = 0xffb86c, .acc_fill = 0xffb86c, .acc_on = 0x21222c, .acc_soft = 0x4a3f3c,
        .ok = 0x50fa7b, .input = 0x21222c, .track = 0x44475a, .warn = 0xf1fa8c, .bad = 0xff5555,
    }),
};

namespace {

constexpr size_t DARK = 0;
constexpr size_t LIGHT = 1;

std::atomic<size_t> CURRENT{DARK};

} // namespace

std::string_view Choice::id() const {
    if (std::holds_alternative<choice::System>(*this)) {
        return "system";
    }
    const size_t i = std::get<choice::Fixed>(*this)._0;
    // Rust indexes `THEMES[i]` and panics out of range.
    if (i >= THEMES.size()) {
        util::unreachable();
    }
    return THEMES[i].id;
}

Choice Choice::from_id(std::string_view id) {
    for (size_t i = 0; i < THEMES.size(); i++) {
        if (THEMES[i].id == id) {
            return choice::Fixed{i};
        }
    }
    return choice::System{};
}

const Theme& current() {
    return THEMES[CURRENT.load(std::memory_order_relaxed)];
}

// Applies a choice; `System` reads the OS setting now.
void apply(Choice c) {
    size_t i = LIGHT;
    if (const auto* f = std::get_if<choice::Fixed>(&c)) {
        i = std::min(f->_0, THEMES.size() - 1);
    } else if (platform::dark_mode()) {
        i = DARK;
    }
    CURRENT.store(i, std::memory_order_relaxed);
}

} // namespace theme

#ifdef WHISKER_TESTS
#include <cmath>
#include <cstdio>
#include <string>
#include <utility>

#include "test.hpp"

using namespace theme;

namespace {

// WCAG relative luminance of an sRGB color.
double luminance(Color c) {
    const auto lin = [&](uint32_t shift) {
        const double v = static_cast<double>((c._0 >> shift) & 0xFF) / 255.0;
        return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * lin(16) + 0.7152 * lin(8) + 0.0722 * lin(0);
}

double contrast(Color a, Color b) {
    const double la = luminance(a);
    const double lb = luminance(b);
    return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
}

} // namespace

TEST_CASE("contrast_ratio_matches_wcag") {
    CHECK(std::abs(contrast(Color::rgb(0x000000), Color::rgb(0xffffff)) - 21.0) < 0.01);
    CHECK(std::abs(contrast(Color::rgb(0x777777), Color::rgb(0xffffff)) - 4.48) < 0.01);
}

// Text tokens of every theme pass WCAG AA (4.5:1) on every surface
// text sits on; so do accent text and labels on the accent fill.
TEST_CASE("text_tokens_pass_wcag_aa") {
    constexpr double AA = 4.5;
    const auto check = [&](const Theme& t, const char* what, Color fg, Color bg) {
        const double r = contrast(fg, bg);
        if (r < AA) {
            std::printf("    %.*s: %s is %.2f\n", static_cast<int>(t.id.size()), t.id.data(), what, r);
        }
        CHECK(r >= AA);
    };
    for (const Theme& t : THEMES) {
        const std::pair<const char*, Color> surfaces[] = {{"bg", t.bg}, {"side", t.side}, {"panel", t.panel}, {"input", t.input}, {"sel", t.sel}};
        for (const auto& [name, fg] : {std::pair{"text", t.text}, std::pair{"muted", t.muted}}) {
            for (const auto& [surface, bg] : surfaces) {
                check(t, (std::string(name) + " on " + surface).c_str(), fg, bg);
            }
        }
        // Accent text sits on panels and on the selected segment, never
        // straight on the window background.
        for (const auto& [surface, bg] : {std::pair{"panel", t.panel}, std::pair{"acc_soft", t.acc_soft}}) {
            check(t, (std::string("acc on ") + surface).c_str(), t.acc, bg);
        }
        check(t, "acc_on on acc_fill", t.acc_on, t.acc_fill);
    }
}
#endif
