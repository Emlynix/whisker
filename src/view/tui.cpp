// Text mode: the same app drawn as a terminal screen, inside the window.
// Not a console program: it is a look, switched with the `>_ TUI` button
// in the title bar or F10. Same data, same actions as the pages.
//
//                     Overview                                             row 0: page title
// ┌ Menu ──────────┐┌──────────────────────────────────────────────────┐
// │ ▸ Overview     ││ BATTERY        POLLING RATE     TODAY            │   18 columns of menu,
// │ 2 DPI          ││ ▀█ █▀█ %       …                                 │   76 of page boxes
// ├ PRO ───────────┤└──────────────────────────────────────────────────┘
// │ 7 Profiles     │┌ Quick DPI ──────────────────────── Edit stages ──┐
// │                ││  1000   1600  ▸2400                              │
// ├────────────────┤└──────────────────────────────────────────────────┘
// │ 9 Settings     │
// └────────────────┘
//  ■ connected · 78 %                 1-9 Page  Tab Move  Ent Select  F10 GUI   last row
//
// Each page shows what its graphical twin shows, decided by the same
// data (`overview_stats`, `nav_pages`, the mouse's `Caps`).
//
// A page first fills a grid of 94 x 31 cells (`Grid`), then the grid is
// drawn: text in the mono face, box lines and blocks as plain geometry,
// so columns never drift with a fallback font.
#include "view/tui.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "edition.hpp"
#include "gfx.hpp"
#include "i18n.hpp"
#include "protocol.hpp"
#include "store.hpp"
#include "theme.hpp"
#include "util.hpp"
#include "view/internal.hpp"
#include "whisker.hpp"

namespace view::tui {

using buttons::action_label;
using buttons::button_name;
using gfx::Align;
using gfx::Color;
using gfx::Rect;
using gfx::Seg;
using gfx::Size;
using gfx::Weight;
using i18n::fill;
using i18n::T;
using i18n::tr;
using protocol::BRIGHTNESS_MAX;
using protocol::Direction;
using protocol::Effect;
using protocol::Lod;
using protocol::SPEED_MAX;
using store::DEBOUNCE_CHOICES;
using store::PROFILE_MAX;
using store::SLEEP_CHOICES;
using theme::THEMES;

namespace {

// The grid fills the window under the title bar: 94 x 8.4 = 790 px of
// 800, 31 x 18 = 558 px of 568.
constexpr int32_t COLS = 94;
constexpr int32_t ROWS = 31;
// Cell of the 14 px mono face (`Size::Term`): 0.6 em wide, 18 px line.
constexpr float CELL_W = 8.4f;
constexpr float CELL_H = 18.0f;
// Menu column and the page area right of it.
constexpr int32_t MENU_W = 18;
constexpr int32_t PAGE_X = MENU_W;
constexpr int32_t PAGE_W = COLS - MENU_W;
// Half of the page area: two boxes side by side.
constexpr int32_t HALF_W = PAGE_W / 2;
// A character of a script without half-width glyphs takes two cells.
constexpr char32_t WIDE_FROM = 0x2E80;

static_assert(TextUi::COLS == PAGE_W && TextUi::ROWS == ROWS - 2);

// How a cell is painted.
enum class Style {
    Text,
    Dim,
    Faint,
    // Bold text.
    Head,
    Accent,
    AccentBold,
    Warn,
    Border,
    // Border of the page's first box.
    Focus,
    // Title of that box.
    Title,
    // Accent ground: tags, the selected row.
    Tag,
    Selected,
    // The last row: the connection, then the keys and their labels.
    Bar,
    BarOk,
    FnKey,
    FnLabel,
};

struct Cell {
    char32_t ch;
    Style style;
    std::optional<Act> act;
    // A color of its own (swatches), over the style's.
    std::optional<uint32_t> color;
};

const Cell BLANK = {.ch = U' ', .style = Style::Text, .act = std::nullopt, .color = std::nullopt};
// Second cell of a wide character: drawn by the first.
constexpr char32_t CONTINUED = U'\0';

enum class Lead {
    Focused,
    Plain,
};

// Rust `s.repeat(n)`.
std::string repeat(std::string_view s, int32_t n) {
    std::string out;
    for (int32_t k = 0; k < n; k++) {
        out.append(s);
    }
    return out;
}

// Rust `char::is_whitespace`.
bool is_whitespace(char32_t c) {
    return (c >= 0x09 && c <= 0x0D) || c == 0x20 || c == 0x85 || c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) || c == 0x2028 ||
           c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000;
}

// Rust `str::trim` (Unicode whitespace).
std::string_view trim(std::string_view s) {
    size_t from = 0;
    while (from < s.size()) {
        size_t at = from;
        if (!is_whitespace(utf8::next(s, at))) {
            break;
        }
        from = at;
    }
    s.remove_prefix(from);
    size_t end = 0;
    for (size_t i = 0; i < s.size();) {
        if (!is_whitespace(utf8::next(s, i))) {
            end = i;
        }
    }
    return s.substr(0, end);
}

// Rust `str::to_uppercase` for the scripts of our translations: ASCII,
// Latin-1 and Latin Extended-A; the others (CJK, Hangul) have no case.
std::string to_upper(std::string_view s) {
    std::string out;
    for (size_t i = 0; i < s.size();) {
        char32_t c = utf8::next(s, i);
        if (c == 0xDF) {
            // ß
            out.append("SS");
            continue;
        }
        if ((c >= U'a' && c <= U'z') || (c >= 0xE0 && c <= 0xFE && c != 0xF7)) {
            c -= 0x20;
        } else if (c == 0xFF) {
            c = 0x178;
        } else if (c == 0x17F) {
            c = U'S';
        } else if (c >= 0x100 && c <= 0x17E && c != 0x130 && c != 0x131 && c != 0x138 && c != 0x149) {
            // Pairs: upper even, lower odd; 0x139..0x148 and 0x179..0x17E the other way round.
            const bool odd_upper = (c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E);
            const bool lower = odd_upper ? (c % 2 == 0) : (c % 2 == 1);
            if (lower) {
                c -= 1;
            }
        }
        utf8::push(out, c);
    }
    return out;
}

// Rust `str::to_lowercase`, for the same scripts as `to_upper`.
std::string to_lower(std::string_view s) {
    std::string out;
    for (size_t i = 0; i < s.size();) {
        char32_t c = utf8::next(s, i);
        if ((c >= U'A' && c <= U'Z') || (c >= 0xC0 && c <= 0xDE && c != 0xD7)) {
            c += 0x20;
        } else if (c == 0x178) {
            c = 0xFF;
        } else if (c >= 0x100 && c <= 0x17E && c != 0x130 && c != 0x131 && c != 0x138 && c != 0x149) {
            // Pairs as in `to_upper`.
            const bool odd_upper = (c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E);
            const bool upper = odd_upper ? (c % 2 == 1) : (c % 2 == 0);
            if (upper) {
                c += 1;
            }
        }
        utf8::push(out, c);
    }
    return out;
}

// Rust `format!("{s:>w}")`: padded to `w` characters.
std::string pad_left(std::string_view s, size_t w) {
    const size_t n = utf8::count(s);
    std::string out(n < w ? w - n : 0, ' ');
    out.append(s);
    return out;
}

// Rust `f32::total_cmp(a, b) == Less`.
bool total_less(float a, float b) {
    auto key = [](float f) {
        int32_t bits = std::bit_cast<int32_t>(f);
        return bits ^ static_cast<int32_t>(static_cast<uint32_t>(bits >> 31) >> 1);
    };
    return key(a) < key(b);
}

// Rust `s.parse::<f32>().ok()` for a string of ASCII digits.
std::optional<float> parse_digits(std::string_view s) {
    if (s.empty()) {
        return std::nullopt;
    }
    uint64_t n = 0;
    for (char c : s) {
        n = n * 10 + static_cast<uint64_t>(c - '0');
    }
    return static_cast<float>(n);
}

// Rust `f32::round() as i32`.
int32_t round_i(float f) {
    return util::to_int<int32_t>(std::round(f));
}

// Cells a text takes.
int32_t cells(std::string_view s) {
    int32_t n = 0;
    for (size_t i = 0; i < s.size();) {
        n += utf8::next(s, i) >= WIDE_FROM ? 2 : 1;
    }
    return n;
}

// `s` cut to `w` cells, with "…" when something was cut.
std::string fit(std::string_view s, int32_t w) {
    if (cells(s) <= w) {
        return std::string(s);
    }
    std::string out;
    int32_t used = 0;
    for (size_t i = 0; i < s.size();) {
        const char32_t ch = utf8::next(s, i);
        const int32_t cw = ch >= WIDE_FROM ? 2 : 1;
        if (used + cw > w - 1) {
            break;
        }
        utf8::push(out, ch);
        used += cw;
    }
    out.append("…");
    return out;
}

// "1 853" -> "1853": the big font has digits only.
std::string digits(std::string_view s) {
    std::string out;
    for (size_t i = 0; i < s.size();) {
        const char32_t ch = utf8::next(s, i);
        if (ch >= U'0' && ch <= U'9') {
            out.push_back(static_cast<char>(ch));
        }
    }
    return out;
}

// Rust `cond.then_some(act)`.
std::optional<Act> then_some(bool cond, Act act) {
    if (!cond) {
        return std::nullopt;
    }
    return act;
}

// Rust `TextStyle::style`.
Style style_of(TextStyle self) {
    switch (self) {
    case TextStyle::Text:
        return Style::Text;
    case TextStyle::Dim:
        return Style::Dim;
    case TextStyle::Faint:
        return Style::Faint;
    case TextStyle::Head:
        return Style::Head;
    case TextStyle::Accent:
        return Style::Accent;
    case TextStyle::Warn:
        return Style::Warn;
    case TextStyle::Tag:
        return Style::Tag;
    case TextStyle::Selected:
        return Style::Selected;
    }
    return Style::Text;
}

} // namespace

struct Grid {
    std::vector<Cell> cells;

    static Grid new_() {
        return Grid{std::vector<Cell>(static_cast<size_t>(COLS * ROWS), BLANK)};
    }

    void set(int32_t x, int32_t y, const Cell& cell) {
        if (x >= 0 && x < COLS && y >= 0 && y < ROWS) {
            cells[static_cast<size_t>(y * COLS + x)] = cell;
        }
    }

    // Writes `s` from (`x`, `y`); returns the column after it.
    int32_t paint(int32_t x, int32_t y, std::string_view s, Style style, std::optional<Act> act, std::optional<uint32_t> color) {
        int32_t at = x;
        for (size_t i = 0; i < s.size();) {
            const char32_t ch = utf8::next(s, i);
            set(at, y, Cell{ch, style, act, color});
            at += 1;
            if (ch >= WIDE_FROM) {
                set(at, y, Cell{CONTINUED, style, act, color});
                at += 1;
            }
        }
        return at;
    }

    int32_t put(int32_t x, int32_t y, std::string_view s, Style style) {
        return paint(x, y, s, style, std::nullopt, std::nullopt);
    }

    // Text that does something when pressed.
    int32_t link(int32_t x, int32_t y, std::string_view s, Style style, Act act) {
        return paint(x, y, s, style, act, std::nullopt);
    }

    // Text cut to `w` cells, ending in "…" when it does not fit.
    int32_t put_in(int32_t x, int32_t y, int32_t w, std::string_view s, Style style) {
        return put(x, y, fit(s, w), style);
    }

    // A box with its title cut into the top border.
    void frame(int32_t x, int32_t y, int32_t w, int32_t h, std::string_view title, Lead lead, std::optional<std::string_view> tag) {
        const Style style = lead == Lead::Focused ? Style::Focus : Style::Border;
        const std::string bar = repeat("─", std::max(w - 2, 0));
        put(x, y, "┌" + bar + "┐", style);
        for (int32_t row = 1; row < h - 1; row++) {
            put(x, y + row, "│", style);
            put(x + w - 1, y + row, "│", style);
        }
        put(x, y + h - 1, "└" + bar + "┘", style);
        if (title.empty()) {
            return;
        }
        const Style title_style = lead == Lead::Focused ? Style::Title : Style::Head;
        const int32_t end = put(x + 2, y, " " + fit(title, w - 12) + " ", title_style);
        if (tag) {
            put(end, y, " " + std::string(*tag) + " ", Style::Tag);
        }
    }

    // Digits three rows tall, built from half blocks; returns the column
    // after the number.
    int32_t big(int32_t x, int32_t y, std::string_view number, Style style) {
        static constexpr std::array<std::pair<char, std::array<std::string_view, 3>>, 11> FONT = {{
            {'0', {"█▀█", "█ █", "▀▀▀"}},
            {'1', {"▀█ ", " █ ", "▀▀▀"}},
            {'2', {"▀▀█", "█▀▀", "▀▀▀"}},
            {'3', {"▀▀█", " ▀█", "▀▀▀"}},
            {'4', {"█ █", "▀▀█", "  ▀"}},
            {'5', {"█▀▀", "▀▀█", "▀▀▀"}},
            {'6', {"█▀▀", "█▀█", "▀▀▀"}},
            {'7', {"▀▀█", "  █", "  ▀"}},
            {'8', {"█▀█", "█▀█", "▀▀▀"}},
            {'9', {"█▀█", "▀▀█", "▀▀▀"}},
            {'-', {"   ", "▀▀▀", "   "}},
        }};
        int32_t at = x;
        for (size_t i = 0; i < number.size();) {
            const char32_t ch = utf8::next(number, i);
            // Anything but a digit is a narrow gap.
            const auto* glyph = std::ranges::find_if(FONT, [&](const auto& f) { return static_cast<char32_t>(f.first) == ch; });
            if (glyph == FONT.end()) {
                at += 2;
                continue;
            }
            for (size_t row = 0; row < glyph->second.size(); row++) {
                put(at, y + static_cast<int32_t>(row), glyph->second[row], style);
            }
            at += 4;
        }
        return at;
    }

    // A bar of `w` cells, `frac` of it filled.
    void gauge(int32_t x, int32_t y, int32_t w, float frac, Style style) {
        const int32_t filled = std::clamp(round_i(frac * static_cast<float>(w)), 0, w);
        put(x, y, repeat("█", filled), style);
        put(x + filled, y, repeat("░", w - filled), Style::Faint);
    }

    int32_t radio(int32_t x, int32_t y, std::string_view label, bool on, Act act) {
        const std::string_view mark = on ? "(•) " : "( ) ";
        return link(x, y, std::string(mark) + std::string(label), on ? Style::AccentBold : Style::Text, act);
    }

    // `None` = shown, but nothing to press now.
    int32_t check(int32_t x, int32_t y, std::string_view label, bool on, std::optional<Act> act) {
        const std::string_view mark = on ? "[x] " : "[ ] ";
        const Style style = on && act.has_value() ? Style::Text : Style::Dim;
        return paint(x, y, std::string(mark) + std::string(label), style, act, std::nullopt);
    }

    // A row of the accent ground, for the selected item of a list.
    void selected_row(int32_t x, int32_t y, int32_t w, std::optional<Act> act) {
        paint(x, y, std::string(static_cast<size_t>(std::max(w, 0)), ' '), Style::Selected, act, std::nullopt);
    }

    // Text wrapped at spaces into lines of `w` cells; returns the rows used.
    int32_t wrap(int32_t x, int32_t y, int32_t w, std::string_view text, Style style) {
        int32_t row = 0;
        std::string line;
        // Rust `split_whitespace`: words between runs of whitespace.
        size_t i = 0;
        while (i < text.size()) {
            size_t at = i;
            if (is_whitespace(utf8::next(text, at))) {
                i = at;
                continue;
            }
            size_t end = i;
            while (end < text.size()) {
                size_t next = end;
                if (is_whitespace(utf8::next(text, next))) {
                    break;
                }
                end = next;
            }
            const std::string_view word = text.substr(i, end - i);
            i = end;

            if (!line.empty() && tui::cells(line) + 1 + tui::cells(word) > w) {
                put(x, y + row, line, style);
                row += 1;
                line.clear();
            }
            if (!line.empty()) {
                line.push_back(' ');
            }
            line.append(word);
        }
        if (!line.empty()) {
            put_in(x, y + row, w, line, style);
            row += 1;
        }
        return row;
    }

    // One of a few values in a line: `[6]` selected, ` 7 ` not.
    int32_t choice(int32_t x, int32_t y, std::string_view label, bool on, Act act) {
        const std::string text = on ? "[" + std::string(label) + "]" : " " + std::string(label) + " ";
        return link(x, y, text, on ? Style::Selected : Style::Text, act) + 1;
    }
};

int32_t TextUi::put(int32_t x, int32_t y, std::string_view s, TextStyle style) {
    return g_->put(PAGE_X + x, y, s, style_of(style)) - PAGE_X;
}

int32_t TextUi::put_in(int32_t x, int32_t y, int32_t w, std::string_view s, TextStyle style) {
    return g_->put_in(PAGE_X + x, y, w, s, style_of(style)) - PAGE_X;
}

int32_t TextUi::link(int32_t x, int32_t y, std::string_view s, TextStyle style, uint16_t id) {
    return g_->link(PAGE_X + x, y, s, style_of(style), act::Ext{id}) - PAGE_X;
}

void TextUi::frame(int32_t x, int32_t y, int32_t w, int32_t h, std::string_view title, TextBox kind, std::optional<std::string_view> tag) {
    const Lead lead = kind == TextBox::Lead ? Lead::Focused : Lead::Plain;
    g_->frame(PAGE_X + x, y, w, h, title, lead, tag);
}

int32_t TextUi::check(int32_t x, int32_t y, std::string_view label, bool on, std::optional<uint16_t> id) {
    std::optional<Act> act;
    if (id) {
        act = act::Ext{*id};
    }
    return g_->check(PAGE_X + x, y, label, on, act) - PAGE_X;
}

int32_t TextUi::choice(int32_t x, int32_t y, std::string_view label, bool on, uint16_t id) {
    return g_->choice(PAGE_X + x, y, label, on, act::Ext{id}) - PAGE_X;
}

int32_t TextUi::wrap(int32_t x, int32_t y, int32_t w, std::string_view text, TextStyle style) {
    return g_->wrap(PAGE_X + x, y, w, text, style_of(style));
}

namespace {

// Lets the attached edition fill the Overlay page; false without one.
bool edition_page(Grid& g) {
    return edition::with([&](edition::Edition& e) {
               TextUi ui(g);
               e.text_page(ui);
           })
        .has_value();
}

// ---- the screen -------------------------------------------------------------

// The page of the text mode a GUI page belongs to (its tabs have none
// of their own).
Page text_page(Page p) {
    return nav(p);
}

// Pages in menu order with their numbers: the mouse's own pages, the
// one of the PRO version, Settings.
std::vector<std::pair<size_t, Page>> menu_pages(const View& v) {
    std::vector<Page> pages = nav_pages(v.caps);
    pages.push_back(Page::Overlay);
    pages.push_back(Page::General);
    std::vector<std::pair<size_t, Page>> out;
    for (size_t i = 0; i < pages.size(); i++) {
        out.emplace_back(i + 1, pages[i]);
    }
    return out;
}

// The sidebar: the mouse's pages, the PRO group, Settings pinned at the
// bottom over a line.
void menu(Grid& g, const View& v) {
    constexpr int32_t BOTTOM = ROWS - 2;
    g.frame(0, 1, MENU_W, BOTTOM, "Menu", Lead::Plain, std::nullopt);
    const std::string rule = "├" + repeat("─", MENU_W - 2) + "┤";
    const Page current = text_page(v.page);
    int32_t y = 3;
    for (const auto& [number, page] : menu_pages(v)) {
        if (page == Page::Overlay) {
            g.put(0, y, rule, Style::Border);
            g.put(2, y, " PRO ", Style::Tag);
            y += 1;
        }
        if (page == Page::General) {
            g.put(0, BOTTOM - 2, rule, Style::Border);
            y = BOTTOM - 1;
        }
        const std::string label = fit(tr(title(page)), MENU_W - 6);
        const Act act_ = act::Nav{page};
        if (page == current) {
            g.selected_row(1, y, MENU_W - 2, act_);
            g.link(1, y, " ▸ " + label, Style::Selected, act_);
        } else {
            // The whole row answers a press, not only its letters.
            g.paint(1, y, std::string(static_cast<size_t>(MENU_W - 2), ' '), Style::Text, act_, std::nullopt);
            g.link(1, y, " " + std::to_string(number), Style::Accent, act_);
            g.link(3, y, " " + label, Style::Text, act_);
        }
        y += 1;
    }
}

// The last row, as the status bar: connection and battery on the left
// (a press opens Settings › Mouse), the keys on the right.
void status(Grid& g, const View& v) {
    constexpr std::array<std::pair<std::string_view, std::string_view>, 4> KEYS = {{
        {"1-9", "Page"},
        {"Tab", "Move"},
        {"Ent", "Select"},
        {"F10", "GUI"},
    }};
    const int32_t y = ROWS - 1;
    g.put(0, y, std::string(static_cast<size_t>(COLS), ' '), Style::Bar);

    int32_t keys_w = 0;
    for (const auto& [key, label] : KEYS) {
        keys_w += cells(key) + cells(label) + 3;
    }
    const int32_t keys_x = COLS - keys_w;
    int32_t x = keys_x;
    for (const auto& [key, label] : KEYS) {
        x = g.put(x, y, " " + std::string(key) + " ", Style::FnKey);
        const std::optional<Act> act_ = then_some(key == "F10", act::ToggleTui{});
        x = g.paint(x, y, std::string(label) + " ", Style::FnLabel, act_, std::nullopt);
    }

    const Act act_ = act::Nav{Page::Mouse};
    const auto [text, _] = status_line(v);
    g.link(0, y, " ■ ", v.connected ? Style::BarOk : Style::Bar, act_);
    g.link(3, y, fit(text, keys_x - 5), Style::Bar, act_);
}

// One number of the Overview in `w` cells: caption, the value in big
// digits with its unit, a bar, a note.
//
//  BATTERY
//  ▀▀█ █▀█
//   ▀█ █ █ %
//  ▀▀▀ ▀▀▀
//  ████████░░░░░
//  Lasts about
//  12 more days
void stat_cell(Grid& g, int32_t x, int32_t y, int32_t w, const Stat& stat) {
    constexpr std::string_view APPROX = "≈";
    constexpr int32_t DIGIT_W = 4;
    constexpr int32_t BAR_MAX = 16;
    g.put_in(x, y, w, to_upper(stat.label), Style::Dim);

    // Big digits for a plain number that fits; anything else as text.
    std::string_view rest = stat.value;
    while (rest.starts_with(APPROX)) {
        rest.remove_prefix(APPROX.size());
    }
    const std::string_view trimmed = trim(rest);
    bool plain = !trimmed.empty();
    for (size_t i = 0; i < trimmed.size();) {
        const char32_t c = utf8::next(trimmed, i);
        plain = plain && ((c >= U'0' && c <= U'9') || is_whitespace(c));
    }
    const std::string number = digits(trimmed);
    const bool approx = std::string_view(stat.value).starts_with(APPROX);
    // The last digit has no gap after it unless a unit follows.
    const int32_t unit_w = stat.unit.empty() ? -1 : cells(stat.unit);
    const int32_t big_w = (approx ? 2 : 0) + static_cast<int32_t>(number.size()) * DIGIT_W + unit_w;
    if (plain && big_w <= w) {
        if (approx) {
            g.put(x, y + 2, APPROX, Style::Dim);
        }
        const int32_t end = g.big(x + (approx ? 2 : 0), y + 1, number, Style::Head);
        g.put(end, y + 3, stat.unit, Style::Dim);
    } else {
        const int32_t end = g.put_in(x, y + 2, w, stat.value, Style::Head);
        g.put(end + 1, y + 2, stat.unit, Style::Dim);
    }

    if (stat.bar) {
        const auto [pct, color] = *stat.bar;
        const int32_t bar_w = std::min(w - 2, BAR_MAX);
        const int32_t filled = (static_cast<int32_t>(std::min<uint8_t>(pct, 100)) * bar_w + 50) / 100;
        g.paint(x, y + 4, repeat("█", filled), Style::Text, std::nullopt, color._0);
        g.put(x + filled, y + 4, repeat("░", bar_w - filled), Style::Faint);
    }
    g.wrap(x, y + 5, w, stat.note, Style::Dim);
}

// Overview: the numbers of the graphical Overview, the quick DPI switch
// for a mouse with stages, the profiles for one with button settings.
void overview(Grid& g, const View& v) {
    constexpr int32_t STRIP_H = 9;
    constexpr int32_t PANEL_H = 5;
    const int32_t r = PAGE_X;
    const std::vector<Stat> stats = overview_stats(v);
    g.frame(r, 1, PAGE_W, STRIP_H, "", Lead::Focused, std::nullopt);
    const int32_t step = (PAGE_W - 2) / static_cast<int32_t>(std::max<size_t>(stats.size(), 1));
    for (size_t k = 0; k < stats.size(); k++) {
        stat_cell(g, r + 2 + static_cast<int32_t>(k) * step, 2, step - 2, stats[k]);
    }
    int32_t y = 1 + STRIP_H;

    if (v.caps.dpi == devices::DpiUi::Stages) {
        g.frame(r, y, PAGE_W, PANEL_H, tr(T::QuickDpi), Lead::Plain, std::nullopt);
        const std::string edit = " " + std::string(tr(T::EditStages)) + " ";
        g.link(r + PAGE_W - 3 - cells(edit), y, edit, Style::Accent, act::Nav{Page::Dpi});
        int32_t x = r + 2;
        for (size_t i = 0; i < v.stages.size(); i++) {
            const StageView& s = v.stages[i];
            if (!s.enabled) {
                continue;
            }
            const bool on = i == v.active;
            const std::string text = on ? " ▸" + std::to_string(s.dpi) + " " : "  " + std::to_string(s.dpi) + " ";
            x = g.link(x, y + 2, text, on ? Style::Selected : Style::Text, act::Activate{i}) + 1;
        }
        y += PANEL_H;
    }

    if (!v.caps.buttons) {
        return;
    }
    // One radio per profile, on as many rows as the panel has.
    constexpr int32_t NAME_W = 12;
    constexpr int32_t RADIO_W = 4;
    constexpr int32_t GAP = 3;
    g.frame(r, y, PAGE_W, PANEL_H, tr(T::Profile), Lead::Plain, std::nullopt);
    const std::string manage = " " + std::string(tr(T::ProfileManage)) + " ";
    g.link(r + PAGE_W - 3 - cells(manage), y, manage, Style::Accent, act::Nav{Page::Profiles});
    int32_t x = r + 2, row = y + 1;
    for (size_t i = 0; i < v.profiles.size(); i++) {
        const std::string name = fit(v.profiles[i].name, NAME_W);
        if (x + RADIO_W + cells(name) > r + PAGE_W - 2) {
            x = r + 2;
            row = row + 1;
        }
        x = g.radio(x, row, name, i == v.profile, act::Profile{i}) + GAP;
    }
}

// A chart of `rows` text rows: one column per cell, built from the
// eighth-blocks, with a 100 / 50 / 0 axis on the left.
void chart(Grid& g, int32_t x, int32_t y, int32_t w, int32_t rows, std::span<const std::pair<float, float>> points, std::string_view empty) {
    constexpr int32_t AXIS_W = 5;
    constexpr std::array<std::string_view, 8> LEVELS = {"▁", "▂", "▃", "▄", "▅", "▆", "▇", "█"};
    if (points.size() < 2) {
        g.put_in(x + 2, y + rows / 2, w - 4, empty, Style::Faint);
        return;
    }
    for (const auto& [row, label] : {std::pair<int32_t, std::string_view>{0, "100"}, {rows / 2, " 50"}, {rows - 1, "  0"}}) {
        g.put(x, y + row, label, Style::Faint);
    }
    for (int32_t row = 0; row < rows; row++) {
        g.put(x + AXIS_W - 2, y + row, "┤", Style::Faint);
    }

    const int32_t width = w - AXIS_W;
    for (int32_t col = 0; col < width; col++) {
        // The sample nearest to this column's time.
        const float t = static_cast<float>(col) / static_cast<float>(std::max(width - 1, 1));
        const std::pair<float, float>* nearest = &points[0];
        for (const auto& p : points) {
            if (total_less(std::abs(p.first - t), std::abs(nearest->first - t))) {
                nearest = &p;
            }
        }
        const float pct = nearest->second;
        // Eighths of a row, from the bottom.
        const int32_t height = round_i(std::clamp(pct, 0.0f, 100.0f) / 100.0f * static_cast<float>(rows * 8));
        for (int32_t row = 0; row < rows; row++) {
            const int32_t level = height - (rows - 1 - row) * 8;
            if (level <= 0) {
                continue;
            }
            g.put(x + AXIS_W + col, y + row, LEVELS[static_cast<size_t>(std::min(level, 8) - 1)], Style::Accent);
        }
    }
}

void dpi(Grid& g, const View& v) {
    constexpr int32_t LEVEL_W = 44;
    constexpr int32_t TRACK_W = 58;
    const int32_t r = PAGE_X;
    if (v.caps.dpi == devices::DpiUi::Single) {
        // One value, set with the pointer in the graphical mode.
        g.frame(r, 1, PAGE_W, 8, tr(T::ActiveDpi), Lead::Focused, std::nullopt);
        const std::string value = v.basic.dpi ? std::to_string(*v.basic.dpi) : std::string();
        const int32_t end = g.big(r + 3, 3, value, Style::Head);
        g.put(end, 5, "DPI", Style::Dim);
        return;
    }
    const uint32_t top = std::max<uint32_t>(protocol::dpi_of(util::saturating_sub<size_t>(v.steps, 1)), 1);

    g.frame(r, 1, PAGE_W, 10, tr(T::Stages), Lead::Focused, std::nullopt);
    const std::string cycle = fit(to_upper(tr(T::ColCycle)), 14);
    g.put(r + PAGE_W - 2 - cells(cycle), 2, cycle, Style::Dim);
    for (size_t i = 0; i < v.stages.size(); i++) {
        const StageView& s = v.stages[i];
        const int32_t y = 3 + static_cast<int32_t>(i);
        const bool on = i == v.active;
        const Act act_ = s.enabled ? Act(act::Activate{i}) : Act(act::Toggle{i});
        if (on) {
            g.selected_row(r + 1, y, PAGE_W - 2, std::nullopt);
        }
        const Style style = on ? Style::Selected : s.enabled ? Style::Text : Style::Dim;
        const std::string name = fit(to_lower(fill(tr(T::StageN), {std::to_string(i + 1)})), 10);
        g.link(r + 2, y, std::string(on ? "▸" : " ") + " " + name, style, act_);
        g.link(r + 15, y, util::format("%5u", s.dpi), on ? Style::Selected : Style::Head, act_);
        const int32_t filled = round_i(static_cast<float>(s.dpi) / static_cast<float>(top) * static_cast<float>(LEVEL_W));
        const Style bar = on ? Style::Selected : s.enabled ? Style::Accent : Style::Faint;
        g.put(r + 23, y, repeat("█", std::clamp(filled, 0, LEVEL_W)), bar);
        g.put(r + 23 + filled, y, repeat("░", std::clamp(LEVEL_W - filled, 0, LEVEL_W)), on ? Style::Selected : Style::Faint);
        // The active stage always stays in the cycle.
        const std::string_view mark = s.enabled ? "[x]" : "[ ]";
        g.paint(r + 70, y, mark, style, then_some(!on, act::Toggle{i}), std::nullopt);
    }

    if (v.active >= v.stages.size()) {
        return;
    }
    const StageView& s = v.stages[v.active];
    g.frame(r, 11, PAGE_W, 10, fill(tr(T::StageN), {std::to_string(v.active + 1)}), Lead::Plain, std::nullopt);
    g.link(r + 3, 14, "[ - ]", Style::Accent, act::StageNudge{-1});
    const int32_t end = g.big(r + 28, 13, std::to_string(s.dpi), Style::Head);
    g.put(end, 15, "DPI", Style::Dim);
    g.link(r + 67, 14, "[ + ]", Style::Accent, act::StageNudge{1});

    // The slider as a track: drag or click along it.
    const uint32_t lowest = protocol::dpi_of(0);
    g.put(r + 3, 17, util::format("%4u ├", lowest), Style::Dim);
    const size_t last = std::max<size_t>(util::saturating_sub<size_t>(v.steps, 1), 1);
    const int32_t pos = round_i(static_cast<float>(s.index) / static_cast<float>(last) * static_cast<float>(TRACK_W - 1));
    for (int32_t col = 0; col < TRACK_W; col++) {
        std::string_view ch = "─";
        Style style = Style::Faint;
        if (col < pos) {
            ch = "━";
            style = Style::Accent;
        } else if (col == pos) {
            ch = "■";
            style = Style::Accent;
        }
        g.link(r + 9 + col, 17, ch, style, act::Slider{v.active});
    }
    g.put(r + 9 + TRACK_W, 17, "┤ " + std::to_string(top), Style::Dim);

    // What the DPI button steps through.
    g.frame(r, 21, PAGE_W, 4, tr(T::ColCycle), Lead::Plain, std::nullopt);
    int32_t x = r + 2;
    for (size_t i = 0; i < v.stages.size(); i++) {
        const StageView& st = v.stages[i];
        if (!st.enabled) {
            continue;
        }
        const bool on = i == v.active;
        const std::string text = on ? "[" + std::to_string(st.dpi) + "]" : std::to_string(st.dpi);
        x = g.link(x, 22, text, on ? Style::AccentBold : Style::Text, act::Activate{i});
        x = g.put(x, 22, " → ", Style::Faint);
    }

    g.frame(r, 25, PAGE_W, 5, "", Lead::Plain, std::nullopt);
    g.wrap(r + 2, 26, PAGE_W - 4, tr(T::ActiveLocked), Style::Faint);
}

// Rust `s.replace(".0 ", " ")`.
std::string replace_all(std::string s, std::string_view from, std::string_view to) {
    size_t at = 0;
    while ((at = s.find(from, at)) != std::string::npos) {
        s.replace(at, from.size(), to);
        at += to.size();
    }
    return s;
}

// Rust `s.trim_end_matches(c)`.
std::string_view trim_end_matches(std::string_view s, char c) {
    while (!s.empty() && s.back() == c) {
        s.remove_suffix(1);
    }
    return s;
}

void performance(Grid& g, const View& v) {
    const int32_t r = PAGE_X;
    g.frame(r, 1, PAGE_W, 9, tr(T::PollingRate), Lead::Focused, std::nullopt);
    std::vector<std::tuple<uint32_t, Act, bool>> rates;
    if (v.caps.extras) {
        for (size_t i = 0; i < RATES.size(); i++) {
            rates.emplace_back(RATES[i], act::Polling{i}, v.polling == i);
        }
    } else {
        for (uint32_t hz : v.basic.rates) {
            rates.emplace_back(hz, act::BasicRate{hz}, v.basic.rate == hz);
        }
    }
    uint32_t fastest = 1;
    if (!rates.empty()) {
        fastest = std::get<0>(*std::ranges::max_element(rates, {}, [](const auto& t) { return std::get<0>(t); }));
    }
    fastest = std::max<uint32_t>(fastest, 1);
    for (size_t row = 0; row < std::min<size_t>(rates.size(), 5); row++) {
        const auto& [hz, act, on] = rates[row];
        const int32_t y = 3 + static_cast<int32_t>(row);
        g.radio(r + 2, y, std::to_string(hz) + " Hz", on, act);
        const std::string ms = replace_all(util::format("%.1f ms", static_cast<double>(1000.0f / static_cast<float>(std::max<uint32_t>(hz, 1)))), ".0 ", " ");
        g.put(r + 17, y, ms, Style::Dim);
        g.gauge(r + 25, y, 16, static_cast<float>(hz) / static_cast<float>(fastest), on ? Style::Accent : Style::Faint);
    }
    // What Raw Input measures while the mouse moves.
    const std::string measured = fill(tr(T::MeasuredValue), {""});
    g.put_in(r + 46, 2, 28, to_upper(trim_end_matches(trim(measured), ':')), Style::Dim);
    if (v.measured) {
        const int32_t end = g.big(r + 46, 3, std::to_string(*v.measured), Style::Head);
        g.put(end, 5, "Hz", Style::Dim);
    } else {
        g.wrap(r + 46, 4, 28, tr(T::MoveMouse), Style::Faint);
    }
    if (!v.caps.extras) {
        g.frame(r, 10, PAGE_W, 6, "", Lead::Plain, std::nullopt);
        g.wrap(r + 2, 11, PAGE_W - 4, tr(T::PollingHelp), Style::Dim);
        return;
    }

    g.frame(r, 10, HALF_W, 10, tr(T::Debounce), Lead::Plain, std::nullopt);
    for (size_t i = 0; i < DEBOUNCE_CHOICES.size(); i++) {
        const uint8_t ms = DEBOUNCE_CHOICES[i];
        g.radio(r + 2, 11 + static_cast<int32_t>(i), std::to_string(ms) + " ms", v.debounce == ms, act::Debounce{i});
    }

    g.frame(r + HALF_W, 10, HALF_W, 5, tr(T::LiftOff), Lead::Plain, std::nullopt);
    constexpr std::array<Lod, 2> LODS = {Lod::Mm1, Lod::Mm2};
    for (size_t k = 0; k < LODS.size(); k++) {
        const Lod lod = LODS[k];
        g.radio(r + HALF_W + 2 + static_cast<int32_t>(k) * 12, 12, std::to_string(static_cast<uint8_t>(lod)) + " mm", v.lod == lod, act::Lod{lod});
    }

    const std::string minutes = fill(tr(T::Minutes), {""});
    g.frame(r + HALF_W, 15, HALF_W, 5, std::string(tr(T::SleepAfter)) + " (" + std::string(trim(minutes)) + ")", Lead::Plain, std::nullopt);
    int32_t x = r + HALF_W + 2;
    for (size_t i = 0; i < SLEEP_CHOICES.size(); i++) {
        const uint8_t m = SLEEP_CHOICES[i];
        x = g.choice(x, 17, std::to_string(m), v.power.sleep_min == m, act::Sleep{i});
    }

    g.frame(r, 20, PAGE_W, 10, "", Lead::Plain, std::nullopt);
    const int32_t used = g.wrap(r + 2, 22, PAGE_W - 4, tr(T::PollingHelp), Style::Dim);
    g.wrap(r + 2, 23 + used, PAGE_W - 4, tr(T::DebounceHelp), Style::Dim);
}

void lighting(Grid& g, const View& v) {
    const int32_t r = PAGE_X;
    const protocol::Lighting& l = v.lighting;
    g.frame(r, 1, HALF_W, 11, tr(T::EffectCaption), Lead::Focused, std::nullopt);
    for (size_t i = 0; i < protocol::effect::ALL.size(); i++) {
        g.radio(r + 2, 3 + static_cast<int32_t>(i), fit(tr(EFFECT_NAMES[i]), HALF_W - 8), l.effect == protocol::effect::ALL[i], act::Effect{i});
    }

    // Colors as real colored blocks; the chosen ones in brackets.
    const bool multi = l.effect == Effect::Breathing;
    const bool has_colors = l.effect == Effect::Steady || l.effect == Effect::Breathing;
    g.frame(r + HALF_W, 1, HALF_W, 11, tr(multi ? T::ColorsCaption : T::ColorCaption), Lead::Plain, std::nullopt);
    if (has_colors) {
        for (size_t i = 0; i < PALETTE.size(); i++) {
            const uint32_t color = PALETTE[i];
            const int32_t x = r + HALF_W + 3 + (static_cast<int32_t>(i) % 4) * 8, y = 3 + (static_cast<int32_t>(i) / 4) * 2;
            const Act act_ = multi ? Act(act::Breath{i}) : Act(act::Steady{i});
            const bool on = multi ? std::ranges::find(l.breathing, color) != l.breathing.end() : l.steady == color;
            g.put(x, y, on ? "[" : " ", Style::Accent);
            g.paint(x + 1, y, "████", Style::Text, act_, color);
            g.put(x + 5, y, on ? "]" : " ", Style::Accent);
        }
    }

    g.frame(r, 12, PAGE_W, 5, tr(T::Brightness), Lead::Plain, std::nullopt);
    int32_t x = r + 2;
    for (uint8_t b = 1; b <= BRIGHTNESS_MAX; b++) {
        x = g.choice(x, 14, std::to_string(b), l.brightness == b, act::Brightness{b});
    }
    g.gauge(r + 30, 14, 40, static_cast<float>(l.brightness) / static_cast<float>(BRIGHTNESS_MAX), Style::Accent);

    g.frame(r, 17, PAGE_W, 5, tr(T::Speed), Lead::Plain, std::nullopt);
    if (protocol::effect::has_speed(l.effect)) {
        int32_t sx = r + 2;
        for (uint8_t sp = 1; sp <= SPEED_MAX; sp++) {
            sx = g.choice(sx, 19, std::to_string(sp), l.speed == sp, act::Speed{sp});
        }
        g.gauge(r + 30, 19, 40, static_cast<float>(l.speed) / static_cast<float>(SPEED_MAX), Style::Accent);
    }
    if (l.effect == Effect::Streaming) {
        const int32_t dx = g.radio(r + 2, 20, "→ " + std::string(tr(T::DirForward)), l.direction == Direction::Forward, act::Direction{Direction::Forward});
        g.radio(dx + 3, 20, "← " + std::string(tr(T::DirReverse)), l.direction == Direction::Reverse, act::Direction{Direction::Reverse});
    }

    g.frame(r, 22, PAGE_W, 8, "", Lead::Plain, std::nullopt);
    g.check(r + 2, 24, fit(tr(T::DarkMoving), PAGE_W - 10), v.power.dark_while_moving, act::DarkMoving{});
    g.wrap(r + 2, 26, PAGE_W - 4, tr(T::LightingNote), Style::Faint);
}

void buttons_(Grid& g, const View& v) {
    constexpr int32_t MAP_W = 30;
    constexpr std::array<std::string_view, 15> ART = {
        "   ┌────────┬────────┐ ",
        "  ┌┘        │        └┐",
        "  │         │         │",
        "  │         │         │",
        "  │         │         │",
        "  │         │         │",
        "  ├─────────┴─────────┤",
        "  │                   │",
        "  │                   │",
        "  │                   │",
        "  │                   │",
        "  │                   │",
        "  │                   │",
        "  └┐                 ┌┘",
        "   └─────────────────┘ ",
    };
    const int32_t r = PAGE_X;
    // The button the pointer or the keyboard is on.
    std::optional<size_t> lit;
    if (v.focus) {
        if (const auto* e = std::get_if<act::EditButton>(&v.focus->act)) {
            lit = e->index;
        }
    }

    g.frame(r, 1, MAP_W, 20, tr(T::PageButtons), Lead::Focused, std::nullopt);
    const int32_t mx = r + 3, my = 3;
    for (size_t row = 0; row < ART.size(); row++) {
        g.put(mx, my + static_cast<int32_t>(row), ART[row], Style::Border);
    }
    // The two main buttons shade when lit.
    for (const auto& [button, from, to] : {std::tuple<size_t, int32_t, int32_t>{0, 3, 11}, {1, 13, 21}}) {
        if (lit != button) {
            continue;
        }
        g.put(mx + (from == 3 ? 4 : 13), my + 1, repeat("▒", 8), Style::Accent);
        for (int32_t row = 2; row <= 5; row++) {
            g.put(mx + from, my + row, repeat("▒", to - from + 1), Style::Accent);
        }
    }
    auto part = [&](size_t button) { return lit == button ? Style::AccentBold : Style::Head; };
    // Wheel, DPI button, the two side buttons: forward above back.
    g.put(mx + 12, my + 2, "┃", part(2));
    g.put(mx + 12, my + 3, "┃", part(2));
    g.put(mx + 12, my + 5, "■", part(5));
    for (int32_t row : {8, 9}) {
        g.put(mx + 1, my + row, "▐", part(4));
    }
    for (int32_t row : {11, 12}) {
        g.put(mx + 1, my + row, "▐", part(3));
    }
    auto label = [&](int32_t x, int32_t y, size_t button) {
        const Style style = lit == button ? Style::Tag : Style::Head;
        g.link(x, y, " " + std::to_string(button + 1) + " ", style, act::EditButton{button});
    };
    label(mx + 5, my + 3, 0);
    label(mx + 15, my + 3, 1);
    label(mx + 23, my + 2, 2);
    label(mx + 23, my + 5, 5);
    label(mx - 2, my + 8, 4);
    label(mx - 2, my + 11, 3);

    // What each button does; a press opens the picker.
    g.frame(r + MAP_W, 1, PAGE_W - MAP_W, 20, "", Lead::Plain, std::nullopt);
    for (size_t i = 0; i < v.buttons.size(); i++) {
        const int32_t y = 3 + static_cast<int32_t>(i) * 2;
        const bool on = lit == i;
        const Act act_ = act::EditButton{i};
        if (on) {
            g.selected_row(r + MAP_W + 1, y, PAGE_W - MAP_W - 2, act_);
        }
        const Style style = on ? Style::Selected : Style::Text;
        g.link(r + MAP_W + 2, y, std::to_string(i + 1), on ? Style::Selected : Style::Accent, act_);
        g.link(r + MAP_W + 5, y, fit(button_name(i), 19), style, act_);
        g.link(r + MAP_W + 26, y, fit(action_label(v.buttons[i]), 16) + " ▾", on ? Style::Selected : Style::Head, act_);
    }

    g.frame(r, 21, PAGE_W, 9, "", Lead::Plain, std::nullopt);
    const int32_t used = g.wrap(r + 2, 23, PAGE_W - 4, tr(T::ButtonsNote), Style::Dim);
    g.link(r + 2, 24 + used, "[ " + std::string(tr(T::PageMacros)) + " ]", Style::Accent, act::Nav{Page::Macros});
    if (v.buttons != protocol::DEFAULT_ACTIONS) {
        g.link(r + 22, 24 + used, "[ " + fit(tr(T::ResetAll), 30) + " ]", Style::Accent, act::ResetButtons{});
    }
    if (!v.notice.empty()) {
        g.put_in(r + 2, 26 + used, PAGE_W - 4, v.notice, Style::Warn);
    }
}

void statistics(Grid& g, const View& v) {
    constexpr std::array<T, 3> PERIODS = {T::PeriodToday, T::PeriodWeek, T::PeriodAll};
    const int32_t r = PAGE_X;
    auto tile = [&](size_t i) -> std::pair<std::string_view, std::string_view> {
        if (i >= v.tiles.size()) {
            return {"", ""};
        }
        return {v.tiles[i].first, v.tiles[i].second};
    };

    // Total clicks and distance of the chosen period, as big numbers.
    const auto [clicks_label, clicks] = tile(0);
    g.frame(r, 1, HALF_W, 7, clicks_label, Lead::Focused, std::nullopt);
    g.big(r + 2, 3, digits(clicks), Style::Head);
    const auto [distance_label, distance] = tile(5);
    g.frame(r + HALF_W, 1, HALF_W, 7, distance_label, Lead::Plain, std::nullopt);
    std::string_view number = distance, unit;
    if (const size_t at = distance.rfind(' '); at != std::string_view::npos) {
        number = distance.substr(0, at);
        unit = distance.substr(at + 1);
    }
    const int32_t end = g.big(r + HALF_W + 2, 3, digits(number), Style::Head);
    g.put(end, 5, unit, Style::Dim);

    // The period, in the border between the boxes and the chart.
    int32_t x = r + 2;
    for (size_t i = 0; i < PERIODS.size(); i++) {
        x = g.choice(x, 8, tr(PERIODS[i]), v.period == i, act::Period{i}) + 1;
    }

    constexpr std::array<T, 3> TITLES = {T::ChartToday, T::ChartTitle, T::ChartAll};
    g.frame(r, 9, PAGE_W, 13, tr(TITLES[std::min<size_t>(v.period, 2)]), Lead::Plain, std::nullopt);
    chart(g, r + 1, 10, PAGE_W - 8, 10, v.chart, tr(T::ChartEmpty));

    // Left, right, middle + side, wheel: each against the total.
    g.frame(r, 22, PAGE_W, 8, "", Lead::Plain, std::nullopt);
    const float total = std::max(parse_digits(digits(clicks)).value_or(0.0f), 1.0f);
    constexpr std::array<size_t, 4> SHARES = {1, 2, 3, 4};
    for (size_t row = 0; row < SHARES.size(); row++) {
        const size_t i = SHARES[row];
        const auto [label, value] = tile(i);
        const int32_t y = 24 + static_cast<int32_t>(row);
        g.put_in(r + 2, y, 18, label, Style::Dim);
        // The wheel counts notches, not clicks: no share of the total.
        if (i != 4) {
            g.gauge(r + 21, y, 40, parse_digits(digits(value)).value_or(0.0f) / total, Style::Accent);
        }
        g.put(r + 64, y, pad_left(value, 10), Style::Text);
    }
}

// Profiles: the list, its buttons, and the switching by the app in focus.
void profiles(Grid& g, const View& v) {
    constexpr int32_t NAME_X = 5;
    constexpr int32_t NAME_W = 21;
    constexpr int32_t APP_X = 27;
    constexpr int32_t APP_W = 20;
    constexpr int32_t BUTTONS_X = 48;
    constexpr int32_t MACROS_X = 58;
    const int32_t r = PAGE_X;
    const int32_t count = static_cast<int32_t>(v.profiles.size());
    auto count_text = [](size_t n) { return n == 0 ? std::string("—") : std::to_string(n); };

    // Border, header, rows, a gap, two rows of buttons, border.
    const int32_t list_h = count + 6;
    g.frame(r, 1, PAGE_W, list_h, tr(T::PageProfiles), Lead::Focused, std::nullopt);
    g.put_in(r + NAME_X, 2, NAME_W, to_upper(tr(T::ColName)), Style::Dim);
    g.put_in(r + APP_X, 2, APP_W, to_upper(tr(T::ColApp)), Style::Dim);
    g.put_in(r + BUTTONS_X, 2, MACROS_X - BUTTONS_X - 1, to_upper(tr(T::PageButtons)), Style::Dim);
    g.put_in(r + MACROS_X, 2, 12, to_upper(tr(T::PageMacros)), Style::Dim);
    for (size_t i = 0; i < v.profiles.size(); i++) {
        const ProfileRow& p = v.profiles[i];
        const int32_t y = 3 + static_cast<int32_t>(i);
        const Act act_ = act::Profile{i};
        const bool active = i == v.profile;
        const Style style = active ? Style::Selected : Style::Text;
        if (active) {
            g.selected_row(r + 1, y, PAGE_W - 2, act_);
        } else {
            // The whole row answers a press, not only its letters.
            g.paint(r + 1, y, std::string(static_cast<size_t>(PAGE_W - 2), ' '), Style::Text, act_, std::nullopt);
        }
        g.link(r + 2, y, active ? "▸" : " ", style, act_);
        // The active row while it is renamed: what was typed, and how to end.
        if (v.rename && active) {
            const std::string& typed = *v.rename;
            const std::string shown = typed.empty() ? "▏" + fit(p.name, NAME_W - 1) : fit(typed, NAME_W - 1) + "▏";
            g.link(r + NAME_X, y, shown, style, act_);
            g.link(r + APP_X, y, fit(tr(T::RenameHint), PAGE_W - APP_X - 2), style, act_);
            continue;
        }
        g.link(r + NAME_X, y, fit(p.name, NAME_W), style, act_);
        g.link(r + APP_X, y, p.app.empty() ? std::string("—") : fit(p.app, APP_W), style, act_);
        g.link(r + BUTTONS_X, y, count_text(p.remapped), style, act_);
        g.link(r + MACROS_X, y, count_text(p.macros), style, act_);
        if (active) {
            const std::string tag = fit(tr(T::ProfileActive), 14);
            g.link(r + PAGE_W - 2 - cells(tag), y, tag, style, act_);
        }
    }
    const bool room = v.profiles.size() < PROFILE_MAX;
    const std::array<std::pair<T, std::optional<Act>>, 4> buttons = {{
        {T::ProfileNew, then_some(room, act::ProfileNew{})},
        {T::ProfileDuplicate, then_some(room, act::ProfileDuplicate{})},
        {T::ProfileRename, act::ProfileRename{}},
        {T::ProfileDelete, then_some(v.profiles.size() > 1, act::ProfileDelete{})},
    }};
    int32_t x = r + 2;
    for (const auto& [label, act] : buttons) {
        const std::string text = "[ " + std::string(tr(label)) + " ]";
        x = (act ? g.link(x, list_h - 2, text, Style::Accent, *act) : g.put(x, list_h - 2, text, Style::Faint)) + 2;
    }
    // The file buttons, and whose profiles these are.
    x = r + 2;
    const std::array<std::pair<T, Act>, 3> files = {{
        {T::ProfileExport, act::ProfileExport{}},
        {T::ProfileExportAll, act::ProfileExportAll{}},
        {T::ProfileImport, act::ProfileImport{}},
    }};
    for (const auto& [label, act] : files) {
        x = g.link(x, list_h - 1, "[ " + std::string(tr(label)) + " ]", Style::Accent, act) + 2;
    }
    const std::string mouse = fit(v.device_name, r + PAGE_W - 2 - x);
    g.put(r + PAGE_W - 2 - cells(mouse), list_h - 1, mouse, Style::Dim);

    const int32_t y = 1 + list_h;
    // The switch, the app buttons of the active profile on their own row
    // (long translations), the note.
    g.frame(r, y, PAGE_W, 5, tr(T::AutoSwitch), Lead::Plain, std::nullopt);
    g.check(r + 2, y + 1, fit(tr(T::AutoSwitchOn), PAGE_W - 8), v.auto_profiles, then_some(v.auto_known, act::AutoSwitch{}));
    const bool has_app = v.profile < v.profiles.size() && !v.profiles[v.profile].app.empty();
    x = r + 2;
    const std::array<std::pair<T, std::optional<Act>>, 2> apps = {{
        {T::AppChoose, then_some(v.auto_known, act::AppChoose{})},
        {T::AppClear, then_some(has_app, act::AppClear{})},
    }};
    for (const auto& [label, act] : apps) {
        const std::string text = "[ " + fit(tr(label), (PAGE_W - 8) / 2 - 4) + " ]";
        x = (act ? g.link(x, y + 2, text, Style::Accent, *act) : g.put(x, y + 2, text, Style::Faint)) + 2;
    }
    g.put_in(r + 2, y + 3, PAGE_W - 4, tr(v.auto_known ? T::AutoNote : T::AutoUnknown), Style::Faint);

    g.wrap(r + 1, y + 6, PAGE_W - 2, tr(T::ProfileNote), Style::Faint);
}

// The in-game overlay of the PRO version: a veiled frame, as the
// graphical mode shows it. The panels of the page stay, as shaded
// boxes; nothing in them is to be read.
//
//  ┌ Overlay PRO ─────────┐
//  │░░░░░░ preview ░░░░░░░│
//  ├──────────┬───────────┤
//  │░ style ░░│░ position │
//  ├──────────┴───────────┤
//  │░░░░░░░ shows ░░░░░░░░│
//  └──────────────────────┘
void overlay(Grid& g) {
    constexpr int32_t NOTE_ROW = 13;
    const int32_t r = PAGE_X;
    // x, y, w, h of each panel; the first carries the page title.
    const std::array<std::array<int32_t, 4>, 4> panels = {{
        {r, 1, PAGE_W, 8},
        {r, 9, HALF_W, 9},
        {r + HALF_W, 9, HALF_W, 9},
        {r, 18, PAGE_W, 7},
    }};
    for (size_t i = 0; i < panels.size(); i++) {
        const auto [x, y, w, h] = panels[i];
        if (i == 0) {
            g.frame(x, y, w, h, "Overlay", Lead::Focused, "PRO");
        } else {
            g.frame(x, y, w, h, "", Lead::Plain, std::nullopt);
        }
        const std::string shade = repeat("░", w - 2);
        for (int32_t row = y + 1; row < y + h - 1; row++) {
            g.put(x + 1, row, shade, Style::Faint);
        }
    }
    const std::string note = "  " + fit(tr(T::ProOnly), PAGE_W - 8) + "  ";
    g.put(r + (PAGE_W - cells(note)) / 2, NOTE_ROW, note, Style::Text);
}

void settings(Grid& g, const View& v) {
    constexpr size_t LANG_COLS = 4;
    constexpr int32_t LANG_STEP = 18;
    const int32_t r = PAGE_X;

    // Themes: "system" first, each with blocks in its own colors.
    g.frame(r, 1, PAGE_W, 6, tr(T::Theme), Lead::Focused, std::nullopt);
    std::vector<std::pair<std::string, const theme::Theme*>> themes;
    themes.emplace_back(std::string(tr(T::FollowSystem)), nullptr);
    for (const theme::Theme& t : THEMES) {
        themes.emplace_back(std::string(t.name), &t);
    }
    for (size_t i = 0; i < themes.size(); i++) {
        const auto& [name, theme] = themes[i];
        const int32_t x = r + 2 + static_cast<int32_t>(i) * 15;
        g.radio(x, 3, fit(name, 10), v.theme_pick == i, act::Theme{i});
        const theme::Theme& t = theme != nullptr ? *theme : th();
        const std::array<Color, 4> colors = {t.bg, t.side, t.text, t.acc_fill};
        for (size_t k = 0; k < colors.size(); k++) {
            g.paint(x + 4 + static_cast<int32_t>(k) * 2, 4, "██", Style::Text, act::Theme{i}, colors[k]._0);
        }
    }

    g.frame(r, 7, HALF_W, 8, tr(T::TabGeneral), Lead::Plain, std::nullopt);
    g.check(r + 2, 9, fit(tr(T::Autostart), HALF_W - 8), v.autostart, then_some(v.installed, act::Autostart{}));
    // An attached edition has its own release channel: no checks to switch.
    const bool free = !edition::updates_off();
    g.check(r + 2, 10, fit(tr(T::UpdateAuto), HALF_W - 8), free && v.update.auto_, then_some(free, act::UpdateAuto{}));
    const T state = v.installed ? T::Installed : T::NotInstalled;
    const Act install = v.installed ? Act(act::Uninstall{}) : Act(act::Install{});
    const T label = v.installed ? T::Uninstall : T::Install;
    g.put_in(r + 2, 12, HALF_W - 4, tr(state), Style::Dim);
    g.link(r + 2, 13, "[ " + fit(tr(label), HALF_W - 10) + " ]", Style::Accent, install);

    // The look itself: graphical or text, and the effects.
    g.frame(r + HALF_W, 7, HALF_W, 8, tr(T::PageAppearance), Lead::Plain, std::nullopt);
    g.radio(r + HALF_W + 2, 9, "GUI", false, act::ToggleTui{});
    g.radio(r + HALF_W + 12, 9, "TUI", true, act::ToggleTui{});
    g.check(r + HALF_W + 2, 11, fit(tr(T::FxMotion), HALF_W - 8), v.fx_motion, act::FxMotion{});
    g.check(r + HALF_W + 2, 12, fit(tr(T::FxTexture), HALF_W - 8), v.fx_texture, act::FxTexture{});

    // Languages by their own names.
    g.frame(r, 15, PAGE_W, 7, tr(T::Language), Lead::Plain, std::nullopt);
    std::vector<std::string_view> names = {tr(T::FollowSystem)};
    for (i18n::Lang l : i18n::LANG_ALL) {
        names.push_back(i18n::native(l));
    }
    for (size_t i = 0; i < names.size(); i++) {
        const int32_t x = r + 2 + static_cast<int32_t>(i % LANG_COLS) * LANG_STEP, y = 17 + static_cast<int32_t>(i / LANG_COLS);
        g.radio(x, y, fit(names[i], LANG_STEP - 6), v.lang_pick == i, act::Lang{i});
    }

    // The mouse as Settings › Mouse lists it: the status bar leads here.
    constexpr size_t FACTS = 5;
    constexpr int32_t CAPTION_W = 13;
    g.frame(r, 22, HALF_W, 8, tr(T::TabMouse), Lead::Plain, std::nullopt);
    for (size_t row = 0; row < std::min(FACTS, v.device.rows.size()); row++) {
        const auto& [caption, value] = v.device.rows[row];
        const int32_t y = 23 + static_cast<int32_t>(row);
        g.put_in(r + 2, y, CAPTION_W - 1, tr(caption), Style::Dim);
        const std::string_view text = value.empty() ? tr(T::NotReported) : std::string_view(value);
        const Style style = value.empty() ? Style::Faint : Style::Text;
        g.put_in(r + 2 + CAPTION_W, y, HALF_W - 4 - CAPTION_W, text, style);
    }
    g.link(r + 2, 28, "[ " + fit(tr(T::ChangeMouse), HALF_W - 8) + " ]", Style::Accent, act::ChangeMouse{});

    const int32_t x = r + HALF_W + 2;
    g.frame(r + HALF_W, 22, HALF_W, 8, tr(T::About), Lead::Plain, std::nullopt);
    g.put_in(x, 23, HALF_W - 4, std::string(APP_NAME) + " " + std::string(VERSION) + " · GPL-3.0-or-later", Style::Text);
    const std::array<std::pair<T, Act>, 3> links = {{
        {T::UpdateCheck, act::UpdateCheck{}},
        {T::HelpAddMouse, act::ReportOpen{}},
        {T::ShowLog, act::ShowLog{}},
    }};
    for (size_t k = 0; k < links.size(); k++) {
        const auto& [label, act_] = links[k];
        const std::string text = "[ " + fit(tr(label), HALF_W - 8) + " ]";
        if (act_ == Act(act::UpdateCheck{}) && !free) {
            g.put(x, 24 + static_cast<int32_t>(k), text, Style::Faint);
            continue;
        }
        g.link(x, 24 + static_cast<int32_t>(k), text, Style::Accent, act_);
    }
    g.put_in(x, 28, HALF_W - 4, fill(tr(T::DataDir), {v.data_dir}), Style::Faint);
}

Grid build(const View& v) {
    Grid g = Grid::new_();
    const Page page = text_page(v.page);
    g.put(PAGE_X + 1, 0, tr(title(page)), Style::Head);
    menu(g, v);
    status(g, v);
    switch (page) {
    case Page::Overview:
        overview(g, v);
        break;
    case Page::Dpi:
        dpi(g, v);
        break;
    case Page::Polling:
        performance(g, v);
        break;
    case Page::Lighting:
        lighting(g, v);
        break;
    case Page::Buttons:
        buttons_(g, v);
        break;
    case Page::Stats:
        statistics(g, v);
        break;
    case Page::Profiles:
        profiles(g, v);
        break;
    case Page::Overlay:
        if (!edition_page(g)) {
            overlay(g);
        }
        break;
    default:
        settings(g, v);
        break;
    }
    return g;
}

// ---- drawing ----------------------------------------------------------------

struct Look {
    Color fg;
    std::optional<Color> bg;
    Weight weight;
};

// Colors of a style: text, and the ground if it has one.
Look colors(Style style) {
    const theme::Theme& t = th();
    switch (style) {
    case Style::Text:
        return {t.text, std::nullopt, Weight::Medium};
    case Style::Dim:
        return {t.muted, std::nullopt, Weight::Medium};
    case Style::Faint:
    case Style::Border:
        return {t.line2, std::nullopt, Weight::Medium};
    case Style::Head:
        return {t.text, std::nullopt, Weight::Semibold};
    case Style::Accent:
        return {t.acc, std::nullopt, Weight::Medium};
    case Style::AccentBold:
    case Style::Title:
        return {t.acc, std::nullopt, Weight::Semibold};
    case Style::Warn:
        return {t.warn, std::nullopt, Weight::Medium};
    case Style::Focus:
        return {t.acc_fill, std::nullopt, Weight::Medium};
    case Style::Tag:
    case Style::Selected:
        return {t.acc_on, t.acc_fill, Weight::Semibold};
    case Style::Bar:
    case Style::FnLabel:
        return {t.text, t.sel, Weight::Medium};
    case Style::BarOk:
        return {t.ok, t.sel, Weight::Medium};
    case Style::FnKey:
        return {t.text, std::nullopt, Weight::Semibold};
    }
    return {t.text, std::nullopt, Weight::Medium};
}

// Where the grid sits in the window: centred, its last row on the
// window's bottom edge like the status bar.
std::pair<float, float> origin() {
    return {(WIDTH - static_cast<float>(COLS) * CELL_W) / 2.0f, HEIGHT - static_cast<float>(ROWS) * CELL_H};
}

// The box of a cell, its edges on whole pixels: a cell is 8.4 px wide,
// and blocks drawn at fractions would leave seams between them.
Rect cell_rect(int32_t x, int32_t y) {
    const auto [ox, oy] = origin();
    auto edge = [&](int32_t col) { return std::round(ox + static_cast<float>(col) * CELL_W); };
    return Rect::new_(edge(x), oy + static_cast<float>(y) * CELL_H, edge(x + 1) - edge(x), CELL_H);
}

// Characters drawn as geometry: box lines, blocks, marks. Whatever a
// font may lack or draw at another width never goes through the font.
bool shape(Frame& f, char32_t ch, Rect r, Color c) {
    constexpr float THIN = 1.0f;
    constexpr float THICK = 2.0f;
    const float cx = r.x + r.w / 2.0f, cy = r.y + r.h / 2.0f;
    const float left = r.x, right = r.x + r.w, top = r.y, bottom = r.y + r.h;
    // Arms of a box-drawing character from the middle of its cell.
    auto arms = [&](bool l, bool rt, bool u, bool d, float w) {
        const float half = w / 2.0f;
        if (l) {
            f.g.fill(Rect::new_(left, cy - half, cx - left + half, w), 0.0f, c);
        }
        if (rt) {
            f.g.fill(Rect::new_(cx - half, cy - half, right - cx + half, w), 0.0f, c);
        }
        if (u) {
            f.g.fill(Rect::new_(cx - half, top, w, cy - top + half), 0.0f, c);
        }
        if (d) {
            f.g.fill(Rect::new_(cx - half, cy - half, w, bottom - cy + half), 0.0f, c);
        }
    };
    auto shade = [&](uint8_t a) { return Color{c._0, static_cast<uint8_t>((static_cast<uint16_t>(c._1) * static_cast<uint16_t>(a)) / 255)}; };
    switch (ch) {
    case U'─':
        arms(true, true, false, false, THIN);
        return true;
    case U'━':
        arms(true, true, false, false, THICK);
        return true;
    case U'│':
        arms(false, false, true, true, THIN);
        return true;
    case U'┃':
        arms(false, false, true, true, THICK);
        return true;
    case U'┌':
        arms(false, true, false, true, THIN);
        return true;
    case U'┐':
        arms(true, false, false, true, THIN);
        return true;
    case U'└':
        arms(false, true, true, false, THIN);
        return true;
    case U'┘':
        arms(true, false, true, false, THIN);
        return true;
    case U'├':
        arms(false, true, true, true, THIN);
        return true;
    case U'┤':
        arms(true, false, true, true, THIN);
        return true;
    case U'┬':
        arms(true, true, false, true, THIN);
        return true;
    case U'┴':
        arms(true, true, true, false, THIN);
        return true;
    case U'┼':
        arms(true, true, true, true, THIN);
        return true;
    case U'█':
        f.g.fill(r, 0.0f, c);
        return true;
    case U'▒':
        f.g.fill(r, 0.0f, shade(0x80));
        return true;
    case U'░':
        f.g.fill(r, 0.0f, shade(0x38));
        return true;
    case U'▀':
        f.g.fill(Rect::new_(left, top, r.w, r.h / 2.0f), 0.0f, c);
        return true;
    case U'▐':
        f.g.fill(Rect::new_(cx, top, r.w / 2.0f, r.h), 0.0f, c);
        return true;
    case U'■':
        f.g.fill(Rect::new_(cx - 2.5f, cy - 2.5f, 5.0f, 5.0f), 0.0f, c);
        return true;
    case U'•':
        f.g.fill(Rect::new_(cx - 1.5f, cy - 1.5f, 3.0f, 3.0f), 0.0f, c);
        return true;
    case U'▸': {
        const std::array<Seg, 4> path = {gfx::seg::Move{cx - 2.0f, cy - 3.5f}, gfx::seg::Line{cx + 2.5f, cy}, gfx::seg::Line{cx - 2.0f, cy + 3.5f},
                                         gfx::seg::Close{}};
        f.g.fill_path(path, c);
        return true;
    }
    case U'▾': {
        const std::array<Seg, 4> path = {gfx::seg::Move{cx - 3.0f, cy - 1.5f}, gfx::seg::Line{cx + 3.0f, cy - 1.5f}, gfx::seg::Line{cx, cy + 2.5f},
                                         gfx::seg::Close{}};
        f.g.fill_path(path, c);
        return true;
    }
    case U'≡':
        for (float dy : {-3.0f, 0.0f, 3.0f}) {
            f.g.fill(Rect::new_(left + 1.0f, cy + dy - 0.5f, r.w - 2.0f, 1.0f), 0.0f, c);
        }
        return true;
    default:
        break;
    }
    if (ch >= U'▁' && ch <= U'▇') {
        const float eighths = static_cast<float>(ch - U'▁' + 1);
        const float h = r.h * eighths / 8.0f;
        f.g.fill(Rect::new_(left, bottom - h, r.w, h), 0.0f, c);
        return true;
    }
    return false;
}

// Cells that can share a run: same look, same action, plain letters.
bool same_run(const Cell& a, const Cell& b) {
    return a.style == b.style && a.act == b.act && a.color == b.color;
}

// Steps of the DPI slider: as many as the sensor has; the track only
// shows them coarser.
size_t slider_steps() {
    return protocol::dpi_steps();
}

// Draws the letters gathered so far, starting at their own cell, so a
// font that runs wide or narrow cannot shift what follows.
void flush(Frame& f, std::string& word, int32_t x, int32_t y, Weight weight, Color c) {
    if (word.empty()) {
        return;
    }
    const Rect r = cell_rect(x, y);
    const float w = static_cast<float>(cells(word)) * CELL_W + CELL_W;
    f.g.text(word, Rect::new_(r.x, r.y, w, CELL_H), Size::Term, weight, Align::Left, c);
    word.clear();
}

void draw_run(Frame& f, std::span<const Cell> run, int32_t x, int32_t y) {
    const Cell& first = run[0];
    const Look look = colors(first.style);
    const Color fg = first.color ? Color::rgb(*first.color) : look.fg;
    const Rect start = cell_rect(x, y), last = cell_rect(x + static_cast<int32_t>(run.size()) - 1, y);
    const Rect area = Rect::new_(start.x, start.y, last.x + last.w - start.x, CELL_H);
    if (look.bg) {
        f.g.fill(area, 0.0f, *look.bg);
    }

    // What can be pressed answers the pointer with an underline.
    bool hot = false;
    if (first.act) {
        const Act act_ = *first.act;
        const bool slider = std::holds_alternative<act::Slider>(act_);
        Kind kind_ = kind::Button{};
        if (slider) {
            // The whole track is one slider.
            kind_ = kind::Slider{.x0 = area.x + CELL_W / 2.0f, .x1 = area.x + area.w - CELL_W / 2.0f, .steps = slider_steps()};
        }
        f.hits.push_back(Hit{.act = act_, .rect = area, .kind = kind_});
        hot = f.hot == act_ && !look.bg && !slider;
    }

    // Letters go through the font word by word; everything else is drawn.
    std::string word;
    size_t word_x = 0;
    for (size_t k = 0; k < run.size(); k++) {
        const Cell& cell = run[k];
        const Rect r = cell_rect(x + static_cast<int32_t>(k), y);
        const bool plain = cell.ch != U' ' && cell.ch != CONTINUED && !shape(f, cell.ch, r, fg);
        if (plain) {
            if (word.empty()) {
                word_x = k;
            }
            utf8::push(word, cell.ch);
            continue;
        }
        flush(f, word, x + static_cast<int32_t>(word_x), y, look.weight, fg);
    }
    flush(f, word, x + static_cast<int32_t>(word_x), y, look.weight, fg);
    if (hot) {
        f.g.fill(Rect::new_(area.x, area.y + CELL_H - 1.5f, area.w, 1.0f), 0.0f, fg);
    }
}

} // namespace

std::optional<Page> page_of_key(const View& v, size_t number) {
    for (const auto& [n, p] : menu_pages(v)) {
        if (n == number) {
            return p;
        }
    }
    return std::nullopt;
}

void draw(Frame& f, const View& v) {
    const Grid grid = build(v);
    f.g.fill(Rect::new_(0.0f, TITLE_H, WIDTH, HEIGHT - TITLE_H), 0.0f, th().bg);

    for (int32_t y = 0; y < ROWS; y++) {
        const std::span<const Cell> row(grid.cells.data() + static_cast<size_t>(y * COLS), static_cast<size_t>(COLS));
        int32_t x = 0;
        while (x < COLS) {
            const Cell& cell = row[static_cast<size_t>(x)];
            // A run: neighbours of one style, one action, drawn as one text.
            int32_t end = x + 1;
            while (end < COLS && same_run(cell, row[static_cast<size_t>(end)])) {
                end += 1;
            }
            draw_run(f, row.subspan(static_cast<size_t>(x), static_cast<size_t>(end - x)), x, y);
            x = end;
        }
    }
}

} // namespace view::tui

#ifdef WHISKER_TESTS
#include "test.hpp"

namespace view::tui {
namespace {

// Rust `char::to_string` of the cells of a row.
std::string row_text(const Grid& g, int32_t y, int32_t w) {
    std::string out;
    for (int32_t x = 0; x < w; x++) {
        utf8::push(out, g.cells[static_cast<size_t>(y * COLS + x)].ch);
    }
    return out;
}

TEST(text_is_cut_to_its_cells) {
    CHECK_EQ(fit("Overview", 10), "Overview");
    CHECK_EQ(fit("Forward side button", 10), "Forward s…");
    // A wide character takes two cells.
    CHECK_EQ(cells("日本語"), 6);
    CHECK_EQ(fit("日本語日本語", 7), "日本語…");
}

TEST(writing_never_leaves_the_grid) {
    Grid g = Grid::new_();
    const int32_t end = g.put(COLS - 3, 0, "abcdef", Style::Text);
    CHECK_EQ(end, COLS + 3);
    g.put(0, ROWS + 5, "below", Style::Text);
    g.put(-4, 0, "left", Style::Text);
    CHECK_EQ(g.cells.size(), static_cast<size_t>(COLS * ROWS));
    CHECK(g.cells[static_cast<size_t>(COLS - 1)].ch == U'c');
}

TEST(big_numbers_are_three_rows_of_blocks) {
    Grid g = Grid::new_();
    const int32_t end = g.big(0, 0, "78", Style::Head);
    CHECK_EQ(end, 8);
    CHECK_EQ(row_text(g, 0, 7), "▀▀█ █▀█");
    CHECK_EQ(row_text(g, 1, 7), "  █ █▀█");
    CHECK_EQ(row_text(g, 2, 7), "  ▀ ▀▀▀");
}

TEST(a_gauge_fills_its_share) {
    Grid g = Grid::new_();
    g.gauge(0, 0, 10, 0.78f, Style::Accent);
    int filled = 0;
    for (size_t x = 0; x < 10; x++) {
        filled += g.cells[x].ch == U'█' ? 1 : 0;
    }
    CHECK_EQ(filled, 8);
    CHECK(g.cells[9].ch == U'░');
}

TEST(long_text_wraps_at_spaces) {
    Grid g = Grid::new_();
    const int32_t rows = g.wrap(0, 0, 12, "one two three four five", Style::Dim);
    CHECK_EQ(rows, 3);
    auto row = [&](int32_t y) {
        std::string s = row_text(g, y, 12);
        while (!s.empty() && s.back() == ' ') {
            s.pop_back();
        }
        return s;
    };
    CHECK_EQ(row(0), "one two");
    CHECK_EQ(row(1), "three four");
    CHECK_EQ(row(2), "five");
}

} // namespace
} // namespace view::tui

#endif
