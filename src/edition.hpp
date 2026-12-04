// The seam another edition of the app attaches to. An executable that
// calls `run_edition` gets the Overlay page to draw, the presses and
// keys on it, the live numbers of the mouse, and a few services of the
// app (its data folder, HTTPS, the clipboard, off-window drawing).
// Nothing here knows what the edition does with them.
//
//  executable ── run_edition(Box<dyn Edition>) ──> app (this library)
//
//  app ──> Edition::start               the window exists
//      ──> Edition::page / text_page    draw the Overlay page
//      ──> Edition::press / key         input on that page
//      ──> Edition::quit                the app ends
//  edition ──> live()                   battery, DPI, rate, clicks
//          ──> load_text / post_json / Canvas / on_ui …
//
// Without an edition the Overlay page stays the veiled mock-up.
//
// Rust `Box<dyn Edition>` is `std::unique_ptr<Edition>` of an abstract
// class (see PORTING.md, "Trait objects").
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "gfx.hpp"
#include "platform/platform.hpp"
#include "update/json.hpp"
#include "view.hpp"
#include "view/kit.hpp"

namespace edition {

// Rust `pub use`: what an edition draws and parses with.
using ::gfx::Align;
using ::gfx::Color;
using ::gfx::Rect;
using ::gfx::Size;
using ::gfx::Weight;
using ::update::json::Json;
// Rust `update::json::parse as parse_json`.
inline std::optional<Json> parse_json(std::string_view text) {
    return ::update::json::parse(text);
}
using ::view::kit::CHECK_H;
using ::view::kit::Choice;
using ::view::kit::Mark;
using ::view::kit::Order;
using ::view::kit::PANEL_GAP;
using ::view::kit::PANEL_HEAD;
using ::view::kit::PANEL_PAD;
using ::view::kit::Palette;
using ::view::kit::palette;
using ::view::kit::Rank;
using ::view::kit::Row;
using ::view::kit::SEGMENT_H;
using ::view::kit::text_w;
using ::view::kit::Ui;
using ::view::TextBox;
using ::view::TextStyle;
using ::view::TextUi;

// A key press on the edition's page.
struct Key {
    // Windows virtual-key code.
    uint16_t vk = 0;
    bool ctrl = false;
    bool shift = false;
    bool alt = false;

    bool operator==(const Key&) const = default;
};

// Whether the edition took a key.
enum class Used {
    Yes,
    No,
};

// The release channel of an edition. Its files are signed like the
// app's own, over `<product>|<platform>|<version>|<day>|<sha256>`: a
// file of one edition is never taken for another's, and the day a
// release is offered by cannot be changed in the manifest.
struct Channel {
    // The edition's name in the signed statement. Owned (Rust
    // `&'static str`): update threads keep a channel past the call.
    std::string product;
    // `https://…/latest.json`, on a host the updater allows.
    std::string manifest;
    // Public half of the edition's release key: x || y, P-256.
    std::array<uint8_t, 64> key{};
    // Page opened where the app cannot replace its own file.
    std::string page;
    // Last release day (`YYYY-MM-DD`) that is offered; `None` = all.
    std::optional<std::string> until;

    bool operator==(const Channel&) const = default;
};

// What an edition adds to the app. Every call comes on the UI thread.
// Rust trait `Edition`; `Box<dyn Edition>` is `std::unique_ptr<Edition>`.
class Edition {
public:
    virtual ~Edition() = default;

    // The app's window exists and its loop is about to run.
    virtual void start() = 0;
    // Draws the Overlay page in the graphical mode.
    virtual void page(Ui& ui) = 0;
    // Fills the Overlay page in the text mode.
    virtual void text_page(TextUi& ui) = 0;
    // The control with this id was pressed; the window is redrawn after.
    virtual void press(uint16_t id) = 0;
    // A key went down while the Overlay page was open.
    virtual Used key(Key key) = 0;
    // The app is about to end.
    virtual void quit() = 0;
    // Names of the text files this edition keeps in the app's data
    // folder; uninstalling removes them with the app's own. Literals
    // (Rust `&'static str`): the views must outlive the call.
    virtual std::vector<std::string_view> data_files() const = 0;
    // Where this edition's releases come from, as of now; `None` and
    // the app never updates itself while the edition is attached.
    virtual std::optional<Channel> channel() const = 0;
};

// Rust `pub(crate)`: the app's side of the seam.
void attach(std::unique_ptr<Edition> edition);

bool attached();

// An edition without a channel is attached: the app must not update.
bool updates_off();

// The edition's channel right now; `None` also while it is busy.
std::optional<Channel> channel();

// The attached edition, marked busy until `give_back`; null without
// one, or while it is busy (Rust `RefCell::try_borrow_mut`). For `with`.
Edition* lend();
void give_back();

// Runs `f` on the edition; `None` without one, or while it is busy.
// A `void` `f` gives `std::optional<std::monostate>` (Rust `Option<()>`).
template <class F>
auto with(F f) {
    using R = std::invoke_result_t<F&, Edition&>;
    using Out = std::conditional_t<std::is_void_v<R>, std::monostate, R>;

    Edition* e = lend();
    if (e == nullptr) {
        return std::optional<Out>();
    }
    if constexpr (std::is_void_v<R>) {
        f(*e);
        give_back();
        return std::optional<Out>(std::monostate{});
    } else {
        std::optional<Out> r(f(*e));
        give_back();
        return r;
    }
}

// The numbers of the mouse right now.
struct Live {
    bool connected = false;
    // Percent; `None` for a mouse that reports none.
    std::optional<uint8_t> battery;
    bool charging = false;
    std::optional<uint32_t> dpi;
    // Report rate the mouse is set to.
    std::optional<uint32_t> rate_hz;
    // Report rate measured while the mouse moved, if recent.
    std::optional<uint32_t> measured_hz;
    // Presses since the app started: left button, right button, the others.
    uint64_t left = 0;
    uint64_t right = 0;
    uint64_t other = 0;
    // Sensor counts travelled since the app started.
    uint64_t travel = 0;

    bool operator==(const Live&) const = default;
};

// The part of `Live` the controller knows; the rest is counted as it
// happens. Rust `pub(crate)`.
struct Slow {
    bool connected = false;
    std::optional<uint8_t> battery;
    bool charging = false;
    std::optional<uint32_t> dpi;
    std::optional<uint32_t> rate_hz;

    bool operator==(const Slow&) const = default;
};

// Rust `pub(crate)`.
void publish(Slow slow);

// Presses of one mouse report, by button. Rust `pub(crate)`.
struct Presses {
    uint64_t left = 0;
    uint64_t right = 0;
    uint64_t other = 0;
};

// One mouse report of the chosen mouse: its presses and its motion.
// Rust `pub(crate)`.
void count(Presses presses, uint64_t travel);

// The numbers of the mouse right now. From any thread.
Live live();

// Runs `f` on the UI thread. From any thread.
void on_ui(util::Job f);

// Asks for a new frame of the window. UI thread only; from another
// thread: `on_ui(redraw)`.
void redraw();

// A text file in the app's data folder, e.g. `load_text("licence.txt")`.
// `None` for a name that is not a plain file name.
std::optional<std::string> load_text(std::string_view name);

// Writes a text file in the app's data folder; a name that is not a
// plain file name writes nothing.
void save_text(std::string_view name, std::string_view text);

// Files of the attached edition to delete with the app's data. Rust
// `pub(crate)`.
std::vector<std::string_view> data_files();

// Language of the UI as a code, e.g. `"sk"`.
std::string_view lang();

// Text on the clipboard, cut to a line's worth. UI thread only.
std::optional<std::string> clipboard_text();

// Opens a page in the user's browser.
bool open_url(std::string_view url);

// Debug builds started for screenshots: no hardware, no input hook.
bool demo();

std::array<uint8_t, 32> sha256(std::span<const uint8_t> data);

// Answer of the server to `post_json`.
struct HttpReply {
    uint16_t status = 0;
    std::vector<uint8_t> body;
};

// No answer: no connection, TLS error, timeout, or a body too large.
struct HttpFail {
    bool operator==(const HttpFail&) const = default;
};

// One HTTPS POST of a JSON body to `https://<host><path>`. Blocking:
// call it off the UI thread. Redirects are not followed.
std::expected<HttpReply, HttpFail> post_json(std::string_view host, std::string_view path, std::string_view body);

// A frame of a `Canvas` while it is drawn; coordinates in DIPs.
class Paint {
public:
    void text(std::string_view s, Rect r, Size size, Weight weight, Align align, Color c);

    void fill(Rect r, Color c);

    // 1 px outline inside `r`.
    void stroke(Rect r, Color c);

    void polyline(std::span<const std::pair<float, float>> pts, float width, Color c);

private:
    friend class Canvas;

    explicit Paint(::platform::gfx::Gfx& g) : g_(&g) {}

    ::platform::gfx::Gfx* g_;
};

// Off-window drawing with the app's fonts, for a window of the
// edition's own. Belongs to the thread that made it.
class Canvas {
public:
    static std::optional<Canvas> new_();

    // Draws a frame of `w` x `h` physical pixels on a clear ground, with
    // `scale` physical pixels to a DIP. Returns its pixels: B, G, R, A
    // bytes with the alpha multiplied in, rows from the top; valid until
    // the next `render`.
    std::optional<std::span<const uint8_t>> render(uint32_t w, uint32_t h, float scale, util::MoveFn<void(Paint&)> draw);

private:
    explicit Canvas(::platform::gfx::Gfx gfx) : gfx_(std::move(gfx)) {}

    ::platform::gfx::Gfx gfx_;
    // A frame is being drawn: no second one inside it.
    bool rendering_ = false;
};

} // namespace edition
