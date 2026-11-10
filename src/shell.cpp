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
    const std::optional<view::Act> hot = hit_at(x, y).transform([](const view::Hit& h) { return h.act; });
    if (hot == hot_) {
        return moved::Nothing{};
    }
    hot_ = hot;
    return moved::Redraw{};
}

// Button down; a value starts a slider drag (capture the pointer, call
// `Hooks::drag` with `Phase::Move`).
std::optional<std::pair<view::Act, size_t>> Pointer::down(float x, float y) {
    const std::optional<view::Hit> h = hit_at(x, y);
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
    const std::optional<view::Act> under = hit_at(x, y).transform([](const view::Hit& h) { return h.act; });
    if (pressed && pressed == under) {
        return released::Click{*pressed};
    }
    return released::Nothing{};
}

// The pointer left the window.
void Pointer::leave() {
    hot_.reset();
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
