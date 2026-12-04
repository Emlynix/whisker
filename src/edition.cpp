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
#include "edition.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>

#include "i18n.hpp"
#include "stats.hpp"
#include "store.hpp"
#include "update/sha256.hpp"

namespace edition {

namespace {

using platform::Content;
using platform::Fetch;
using platform::NetError;
namespace net = platform::net;
namespace window = platform::window;

// Longest side of a `Canvas` frame, in pixels.
constexpr uint32_t CANVAS_MAX = 8192;
// Longest name of a text file of the edition.
constexpr size_t NAME_MAX_ = 64;
// Most characters `clipboard_text` returns.
constexpr size_t CLIPBOARD_MAX = 256;
// Most bytes of an HTTPS answer.
constexpr size_t REPLY_MAX = 64 * 1024;
constexpr std::chrono::milliseconds HTTP_TIMEOUT{15'000};
constexpr std::string_view AGENT = "Whisker/" WHISKER_VERSION;

// The attached edition; lives on the UI thread. Rust
// `thread_local! { static SLOT: RefCell<Option<Box<dyn Edition>>> }`:
// `BUSY` is the `RefCell`'s borrow flag.
thread_local std::unique_ptr<Edition> SLOT;
thread_local bool BUSY = false;

// An edition is attached (readable from any thread).
std::atomic<bool> ATTACHED{false};
// The attached edition has a release channel.
std::atomic<bool> HAS_CHANNEL{false};

std::mutex SLOW_LOCK;
Slow SLOW;
std::atomic<uint64_t> LEFT{0};
std::atomic<uint64_t> RIGHT{0};
std::atomic<uint64_t> OTHER{0};
std::atomic<uint64_t> TRAVEL{0};

// A plain file name, e.g. `licence.txt`: letters, digits, `.`, `_`
// and `-` only, so it cannot name a place outside the data folder.
bool plain_name(std::string_view name) {
    const auto plain = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
    };
    return !name.empty() && name.size() <= NAME_MAX_ && !name.starts_with('.') && std::ranges::all_of(name, plain);
}

} // namespace

void attach(std::unique_ptr<Edition> edition) {
    HAS_CHANNEL.store(edition->channel().has_value(), std::memory_order_relaxed);
    SLOT = std::move(edition);
    ATTACHED.store(true, std::memory_order_relaxed);
}

bool attached() {
    return ATTACHED.load(std::memory_order_relaxed);
}

// An edition without a channel is attached: the app must not update.
bool updates_off() {
    return attached() && !HAS_CHANNEL.load(std::memory_order_relaxed);
}

// The edition's channel right now; `None` also while it is busy.
std::optional<Channel> channel() {
    return with([](Edition& e) { return e.channel(); }).value_or(std::nullopt);
}

Edition* lend() {
    if (BUSY || !SLOT) {
        return nullptr;
    }
    BUSY = true;
    return SLOT.get();
}

void give_back() {
    BUSY = false;
}

void publish(Slow slow) {
    std::lock_guard lock(SLOW_LOCK);
    SLOW = slow;
}

// One mouse report of the chosen mouse: its presses and its motion.
void count(Presses presses, uint64_t travel) {
    LEFT.fetch_add(presses.left, std::memory_order_relaxed);
    RIGHT.fetch_add(presses.right, std::memory_order_relaxed);
    OTHER.fetch_add(presses.other, std::memory_order_relaxed);
    TRAVEL.fetch_add(travel, std::memory_order_relaxed);
}

// The numbers of the mouse right now. From any thread.
Live live() {
    Slow slow;
    {
        std::lock_guard lock(SLOW_LOCK);
        slow = SLOW;
    }
    return Live{
        .connected = slow.connected,
        .battery = slow.battery,
        .charging = slow.charging,
        .dpi = slow.dpi,
        .rate_hz = slow.rate_hz,
        .measured_hz = stats::measured_now(),
        .left = LEFT.load(std::memory_order_relaxed),
        .right = RIGHT.load(std::memory_order_relaxed),
        .other = OTHER.load(std::memory_order_relaxed),
        .travel = TRAVEL.load(std::memory_order_relaxed),
    };
}

// Runs `f` on the UI thread. From any thread.
void on_ui(util::Job f) {
    window::post(std::move(f));
}

// Asks for a new frame of the window. UI thread only; from another
// thread: `on_ui(redraw)`.
void redraw() {
    window::invalidate();
}

// A text file in the app's data folder, e.g. `load_text("licence.txt")`.
// `None` for a name that is not a plain file name.
std::optional<std::string> load_text(std::string_view name) {
    if (!plain_name(name)) {
        return std::nullopt;
    }
    return store::load_text(name);
}

// Writes a text file in the app's data folder; a name that is not a
// plain file name writes nothing.
void save_text(std::string_view name, std::string_view text) {
    if (!plain_name(name)) {
        return;
    }
    store::save_text(name, text);
}

// Files of the attached edition to delete with the app's data.
std::vector<std::string_view> data_files() {
    const std::vector<std::string_view> names = with([](Edition& e) { return e.data_files(); }).value_or(std::vector<std::string_view>{});
    std::vector<std::string_view> out;
    for (const std::string_view n : names) {
        if (plain_name(n)) {
            out.push_back(n);
        }
    }
    return out;
}

// Language of the UI as a code, e.g. `"sk"`.
std::string_view lang() {
    return i18n::code(i18n::lang());
}

// Text on the clipboard, cut to a line's worth. UI thread only.
std::optional<std::string> clipboard_text() {
    return window::clipboard_text(CLIPBOARD_MAX);
}

// Opens a page in the user's browser.
bool open_url(std::string_view url) {
    return platform::open_url(url);
}

// Debug builds started for screenshots: no hardware, no input hook.
bool demo() {
    return platform::demo();
}

std::array<uint8_t, 32> sha256(std::span<const uint8_t> data) {
    return update::sha256::digest(data);
}

// One HTTPS POST of a JSON body to `https://<host><path>`. Blocking:
// call it off the UI thread. Redirects are not followed.
std::expected<HttpReply, HttpFail> post_json(std::string_view host, std::string_view path, std::string_view body) {
    const Fetch req{host, path, AGENT, REPLY_MAX, HTTP_TIMEOUT};
    auto reply = net::post_as(req, std::span(reinterpret_cast<const uint8_t*>(body.data()), body.size()), Content::Json);
    if (!reply) {
        // `NetError::Failed | NetError::TooLarge`.
        return std::unexpected(HttpFail{});
    }
    return HttpReply{.status = reply->status, .body = std::move(reply->body)};
}

std::optional<Canvas> Canvas::new_() {
    std::optional<::platform::gfx::Gfx> g = ::platform::gfx::Gfx::offscreen();
    if (!g) {
        return std::nullopt;
    }
    return Canvas(std::move(*g));
}

// Draws a frame of `w` x `h` physical pixels on a clear ground, with
// `scale` physical pixels to a DIP. Returns its pixels: B, G, R, A
// bytes with the alpha multiplied in, rows from the top.
std::optional<std::span<const uint8_t>> Canvas::render(uint32_t w, uint32_t h, float scale, util::MoveFn<void(Paint&)> draw) {
    const bool sized = w >= 1 && w <= CANVAS_MAX && h >= 1 && h <= CANVAS_MAX;
    // A frame drawn from inside `draw` would free the one in progress
    // (Rust's `&mut self` rules that out).
    if (!sized || rendering_ || !gfx_.begin_offscreen(w, h, scale)) {
        return std::nullopt;
    }
    rendering_ = true;
    Paint p(gfx_);
    draw(p);
    rendering_ = false;
    return gfx_.end_offscreen();
}

void Paint::text(std::string_view s, Rect r, Size size, Weight weight, Align align, Color c) {
    g_->text(s, r, size, weight, align, c);
}

void Paint::fill(Rect r, Color c) {
    g_->fill(r, 0.0f, c);
}

// 1 px outline inside `r`.
void Paint::stroke(Rect r, Color c) {
    g_->stroke(r, 0.0f, 1.0f, c);
}

void Paint::polyline(std::span<const std::pair<float, float>> pts, float width, Color c) {
    g_->polyline(pts, width, c);
}

} // namespace edition
