// Color themes. `System` follows the OS light/dark app setting.
#include "theme.hpp"

#include <atomic>
#include <cstdint>

#include "platform/platform.hpp"
#include "util.hpp"

namespace theme {

namespace {

// Builds a theme from `[bg, card, card_hi, border, hover, text, muted,
// subtle, faint, accent, accent_hover, on_accent, good, warn, bad]`.
constexpr Theme make(std::string_view id, std::string_view name, bool dark, const std::array<uint32_t, 15>& c) {
    const auto rgb = Color::rgb;
    return Theme{
        .id = id,
        .name = name,
        .dark = dark,
        .bg = rgb(c[0]),
        .card = rgb(c[1]),
        .card_hi = rgb(c[2]),
        .border = rgb(c[3]),
        .hover = rgb(c[4]),
        .text = rgb(c[5]),
        .muted = rgb(c[6]),
        .subtle = rgb(c[7]),
        .faint = rgb(c[8]),
        .accent = rgb(c[9]),
        .accent_soft = Color{c[9], static_cast<uint8_t>(dark ? 0x26 : 0x1c)},
        .accent_hover = rgb(c[10]),
        .on_accent = rgb(c[11]),
        .good = rgb(c[12]),
        .warn = rgb(c[13]),
        .bad = rgb(c[14]),
        .scrim = Color{0x000000, static_cast<uint8_t>(dark ? 0xa0 : 0x60)},
    };
}

} // namespace

const std::array<Theme, 9> THEMES = {
    make("dark", "Dark", true, {
        0x0c0f13, 0x161b22, 0x1c2330, 0x232b36, 0x1a212b, 0xe8ecf2, 0x8b95a5, 0x828c9b,
        0x5d6675, 0x3ab8ff, 0x5cc6ff, 0x06121c, 0x3ddc84, 0xffb020, 0xff4d4f,
    }),
    make("light", "Light", false, {
        0xf3f5f8, 0xffffff, 0xeef3f9, 0xd9dfe7, 0xe4e9ef, 0x1a1f27, 0x5b6573, 0x646e7c,
        0x98a2b0, 0x0067c0, 0x005ba8, 0xffffff, 0x167a45, 0x9a5b00, 0xd93a3c,
    }),
    make("tokyo", "Tokyo Night", true, {
        0x1a1b26, 0x1f2335, 0x292e42, 0x2f3549, 0x24283b, 0xc0caf5, 0x9aa5ce, 0x8b96bf,
        0x565f89, 0x7aa2f7, 0x94b6fa, 0x1a1b26, 0x9ece6a, 0xe0af68, 0xf7768e,
    }),
    make("dracula", "Dracula", true, {
        0x282a36, 0x303341, 0x3a3d4f, 0x44475a, 0x363949, 0xf8f8f2, 0xc0c4d6, 0xa2aac6,
        0x6272a4, 0xbd93f9, 0xcbabfa, 0x282a36, 0x50fa7b, 0xffb86c, 0xff5555,
    }),
    make("monokai", "Monokai", true, {
        0x272822, 0x2f302a, 0x3a3b34, 0x49483e, 0x34352e, 0xf8f8f2, 0xbab49c, 0xaca68e,
        0x75715e, 0x66d9ef, 0x8be3f3, 0x272822, 0xa6e22e, 0xfd971f, 0xf92672,
    }),
    make("solarized", "Solarized", true, {
        0x002b36, 0x073642, 0x0a4250, 0x0d4a58, 0x08404d, 0xeee8d5, 0xacb6b4, 0x9faaa8,
        0x586e75, 0x268bd2, 0x4aa0dc, 0x00141a, 0x859900, 0xb58900, 0xdc322f,
    }),
    make("nord", "Nord", true, {
        0x2e3440, 0x3b4252, 0x434c5e, 0x4c566a, 0x404859, 0xeceff4, 0xc5ccd8, 0xb5becc,
        0x7b88a1, 0x88c0d0, 0x9fcdda, 0x2e3440, 0xa3be8c, 0xebcb8b, 0xbf616a,
    }),
    make("catppuccin", "Catppuccin", true, {
        0x1e1e2e, 0x262637, 0x313244, 0x3a3b52, 0x2b2c3f, 0xcdd6f4, 0xa6adc8, 0x969cb6,
        0x6c7086, 0xcba6f7, 0xd8bdf9, 0x1e1e2e, 0xa6e3a1, 0xf9e2af, 0xf38ba8,
    }),
    make("gruvbox", "Gruvbox", true, {
        0x282828, 0x32302f, 0x3c3836, 0x504945, 0x383432, 0xebdbb2, 0xbdae93, 0xb1a28a,
        0x7c6f64, 0x83a598, 0x9cb8ad, 0x1d2021, 0xb8bb26, 0xfabd2f, 0xfb4934,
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

TEST(contrast_ratio_matches_wcag) {
    CHECK(std::abs(contrast(Color::rgb(0x000000), Color::rgb(0xffffff)) - 21.0) < 0.01);
    CHECK(std::abs(contrast(Color::rgb(0x777777), Color::rgb(0xffffff)) - 4.48) < 0.01);
}

// Text tokens of every theme pass WCAG AA (4.5:1) on every surface
// text sits on, and button labels on the accent fill.
TEST(text_tokens_pass_wcag_aa) {
    constexpr double AA = 4.5;
    for (const Theme& t : THEMES) {
        for (Color fg : {t.text, t.muted, t.subtle}) {
            for (Color bg : {t.bg, t.card, t.card_hi}) {
                const double r = contrast(fg, bg);
                if (r < AA) {
                    std::printf("    %.*s: contrast %.2f\n", static_cast<int>(t.id.size()), t.id.data(), r);
                }
                CHECK(r >= AA);
            }
        }
        const double r = contrast(t.on_accent, t.accent);
        if (r < AA) {
            std::printf("    %.*s: on_accent on accent is %.2f\n", static_cast<int>(t.id.size()), t.id.data(), r);
        }
        CHECK(r >= AA);
    }
}
#endif
