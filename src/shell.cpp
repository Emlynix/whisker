// Portable half of the window shell: the app's hooks, key and modifier
// events, and the pointer logic that turns presses on the hits of the
// last frame into `Act`s. The platform window feeds it pointer
// positions in DIPs and carries out what it returns.
#include "shell.hpp"

#include <algorithm>
#include <ranges>

#include "util.hpp"

namespace shell {

namespace {

size_t slider_value(const view::Hit& h, float x) {
    const auto* s = std::get_if<view::kind::Slider>(&h.kind);
    if (s == nullptr) {
        return 0;
    }
    const float t = std::clamp((x - s->x0) / (s->x1 - s->x0), 0.0f, 1.0f);
    return util::to_int<size_t>(util::round(t * static_cast<float>(s->steps - 1)));
}

} // namespace

void Pointer::set_hits(std::vector<view::Hit> hits) {
    hits_ = std::move(hits);
}

// Hovered element, drawn highlighted.
std::optional<view::Act> Pointer::hot() const {
    return hot_;
}

// Something is under or held by the pointer (hand cursor).
bool Pointer::busy() const {
    return hot_.has_value() || drag_.has_value();
}

Moved Pointer::moved(float x, float y) {
    if (drag_) {
        return moved::Drag{drag_->act, slider_value(*drag_, x)};
    }
    const std::optional<view::Act> hot = control_at(x, y).transform([](const view::Hit& h) { return h.act; });
    if (hot == hot_) {
        return moved::Nothing{};
    }
    hot_ = hot;
    return moved::Redraw{};
}

// Button down; a value starts a slider drag (capture the pointer, call
// `Hooks::drag` with `Phase::Move`).
std::optional<std::pair<view::Act, size_t>> Pointer::down(float x, float y) {
    const std::optional<view::Hit> h = control_at(x, y);
    if (!h) {
        return std::nullopt;
    }
    if (std::holds_alternative<view::kind::Slider>(h->kind)) {
        drag_ = h;
        return std::pair{h->act, slider_value(*h, x)};
    }
    pressed_ = h->act;
    return std::nullopt;
}

Released Pointer::up(float x, float y) {
    if (drag_) {
        const view::Hit h = std::move(*drag_);
        drag_.reset();
        return released::Drag{h.act, slider_value(h, x)};
    }
    const std::optional<view::Act> pressed = std::exchange(pressed_, std::nullopt);
    const std::optional<view::Act> under = control_at(x, y).transform([](const view::Hit& h) { return h.act; });
    if (pressed && pressed == under) {
        return released::Click{*pressed};
    }
    return released::Nothing{};
}

// The pointer left the window.
void Pointer::leave() {
    hot_.reset();
}

// The point is on the empty part of the title bar: a press there
// moves the window (the platform window does that, not the app).
bool Pointer::caption_at(float x, float y) const {
    const std::optional<view::Hit> h = hit_at(x, y);
    return h && std::holds_alternative<view::kind::Caption>(h->kind);
}

// Something to press at the point; the caption is not.
std::optional<view::Hit> Pointer::control_at(float x, float y) const {
    std::optional<view::Hit> h = hit_at(x, y);
    if (h && std::holds_alternative<view::kind::Caption>(h->kind)) {
        return std::nullopt;
    }
    return h;
}

std::optional<view::Hit> Pointer::hit_at(float x, float y) const {
    // Last pushed is drawn on top, so search from the end.
    for (const view::Hit& h : std::views::reverse(hits_)) {
        if (h.rect.contains(x, y)) {
            return h;
        }
    }
    return std::nullopt;
}

} // namespace shell

#ifdef WHISKER_TESTS
#include "test.hpp"

namespace shell {
namespace {

using gfx::Rect;
using view::Act;
using view::Hit;

// A title bar with one button on its right end.
Pointer title_bar() {
    Pointer p;
    p.set_hits({
        Hit{.act = view::act::Caption{}, .rect = Rect::new_(0.0f, 0.0f, 800.0f, 32.0f), .kind = view::kind::Caption{}},
        Hit{.act = view::act::WinClose{}, .rect = Rect::new_(760.0f, 0.0f, 40.0f, 32.0f), .kind = view::kind::Button{}},
    });
    return p;
}

} // namespace
} // namespace shell

using namespace shell;

TEST_CASE("the_empty_title_bar_drags_and_its_buttons_click") {
    Pointer p = title_bar();
    CHECK(p.caption_at(300.0f, 10.0f));
    CHECK(!p.caption_at(780.0f, 10.0f)); // a button on the bar is no caption
    CHECK(!p.caption_at(300.0f, 100.0f)); // below the bar

    // The caption itself is never hovered, pressed or clicked.
    CHECK(std::holds_alternative<moved::Nothing>(p.moved(300.0f, 10.0f)));
    CHECK(!p.busy());
    CHECK(!p.down(300.0f, 10.0f).has_value());
    CHECK(std::holds_alternative<released::Nothing>(p.up(300.0f, 10.0f)));

    CHECK(!p.down(780.0f, 10.0f).has_value());
    const Released r = p.up(780.0f, 10.0f);
    const auto* c = std::get_if<released::Click>(&r);
    CHECK((c != nullptr && c->_0 == Act{view::act::WinClose{}}));
}
#endif
