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
//
// `tui::draw` (pub(super)) is in view/internal.hpp.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace view {

// Defined in view.hpp, which includes this header first.
enum class Page;
struct View;

} // namespace view

namespace view::tui {

// The cells of a page (private to tui.cpp); `TextUi` only holds it.
struct Grid;

// Style of text on an edition's text-mode page.
enum class TextStyle {
    Text,
    Dim,
    Faint,
    Head,
    Accent,
    Warn,
    // Accent ground: tags.
    Tag,
    // Accent ground: the chosen item.
    Selected,
};

// Which box of a text-mode page carries the page title.
enum class TextBox {
    Lead,
    Plain,
};

// The text-mode page of an attached edition (`crate::edition`) while
// it is filled: cells of the grid right of the menu.
//
//  column 0 = first cell right of the menu, `TextUi::COLS` cells wide
//  row 1    = first row under the page title, `TextUi::ROWS` rows
//
// Rust `TextUi<'a> { g: &mut Grid }`: borrows the grid for the call of
// the edition's page.
class TextUi {
public:
    // Cells across the page area. Rust `PAGE_W` = `COLS - MENU_W` (94 - 18).
    static constexpr int32_t COLS = 94 - 18;
    // Rows of the page area, above the status row. Rust `ROWS - 2` (31 - 2).
    static constexpr int32_t ROWS = 31 - 2;

    // Only tui.cpp can make one: `Grid` is private to it.
    explicit TextUi(Grid& g) : g_(&g) {}

    // Writes `s`; returns the column after it.
    int32_t put(int32_t x, int32_t y, std::string_view s, TextStyle style);

    // Text cut to `w` cells, ending in "…" when it does not fit.
    int32_t put_in(int32_t x, int32_t y, int32_t w, std::string_view s, TextStyle style);

    // Text that sends `id` when pressed.
    int32_t link(int32_t x, int32_t y, std::string_view s, TextStyle style, uint16_t id);

    // A box with its title cut into the top border.
    void frame(int32_t x, int32_t y, int32_t w, int32_t h, std::string_view title, TextBox kind,
               std::optional<std::string_view> tag);

    // `[x] label`; `None` = shown, but nothing to press now.
    int32_t check(int32_t x, int32_t y, std::string_view label, bool on, std::optional<uint16_t> id);

    // One of a few values in a line: `[6]` chosen, ` 7 ` not.
    int32_t choice(int32_t x, int32_t y, std::string_view label, bool on, uint16_t id);

    // Text wrapped at spaces into lines of `w` cells; returns the rows used.
    int32_t wrap(int32_t x, int32_t y, int32_t w, std::string_view text, TextStyle style);

private:
    Grid* g_;
};

// Page of a number key in the text mode.
std::optional<Page> page_of_key(const View& v, size_t number);

} // namespace view::tui
