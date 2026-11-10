// Generic top-down mouse drawing: Buttons page (with numbered button
// markers), Overview hero and the detect dialog. Drawn in a 100 x 150
// unit box, scaled into the target rect.
//
//          .--+--.
//        /  1 |3| 2 \       1 left   2 right   3 wheel
//       |     |6|    |      6 DPI button behind the wheel
//      5|----------- |      5 forward, 4 back (left side)
//      4|            |
//        \__________/
//
// Marker numbers are button indices + 1, as listed on the Buttons page.
#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "gfx.hpp"
#include "protocol.hpp"
#include "util.hpp"
#include "view/internal.hpp"

namespace view::art {

using gfx::Align;
using gfx::Color;
using gfx::Rect;
using gfx::Seg;
using gfx::Size;
using gfx::Weight;
namespace seg = gfx::seg;

namespace {

constexpr float UNIT_W = 100.0f;
constexpr float UNIT_H = 150.0f;
constexpr float OUTLINE = 1.5f;
constexpr float MARK_R = 10.0f;

// Marker centers per button index: left, right, middle, back, forward, DPI.
constexpr std::array<std::pair<float, float>, protocol::BUTTON_COUNT> MARKERS = {
    {{27.0f, 30.0f}, {73.0f, 30.0f}, {50.0f, 22.0f}, {17.0f, 96.0f}, {17.0f, 70.0f}, {50.0f, 48.0f}}};
constexpr size_t MIDDLE = 2;
constexpr size_t BACK = 3;
constexpr size_t FORWARD = 4;
constexpr size_t DPI = 5;

// Body outline, clockwise from the front center.
const std::array<Seg, 8> BODY = {
    Seg{seg::Move{50.0f, 2.0f}},
    Seg{seg::Curve{76.0f, 2.0f, 92.0f, 18.0f, 94.0f, 48.0f}},
    Seg{seg::Curve{97.0f, 80.0f, 98.0f, 110.0f, 90.0f, 130.0f}},
    Seg{seg::Curve{82.0f, 146.0f, 66.0f, 150.0f, 50.0f, 150.0f}},
    Seg{seg::Curve{34.0f, 150.0f, 18.0f, 146.0f, 10.0f, 130.0f}},
    Seg{seg::Curve{2.0f, 110.0f, 3.0f, 80.0f, 6.0f, 48.0f}},
    Seg{seg::Curve{8.0f, 18.0f, 24.0f, 2.0f, 50.0f, 2.0f}},
    Seg{seg::Close{}},
};

// Left button area; the right one is its mirror image.
const std::array<Seg, 5> LEFT_KEY = {
    Seg{seg::Move{50.0f, 2.0f}},
    Seg{seg::Curve{24.0f, 2.0f, 8.0f, 18.0f, 6.0f, 48.0f}},
    Seg{seg::Line{5.0f, 52.0f}},
    Seg{seg::Curve{15.0f, 56.0f, 32.5f, 58.0f, 50.0f, 58.0f}},
    Seg{seg::Close{}},
};

// Line between the buttons and the palm rest.
const std::array<Seg, 2> SPLIT = {
    Seg{seg::Move{5.0f, 52.0f}},
    Seg{seg::Curve{25.0f, 60.0f, 75.0f, 60.0f, 95.0f, 52.0f}},
};

// Small parts as unit rects: wheel, DPI button, side buttons.
constexpr Rect WHEEL = Rect::new_(44.5f, 11.0f, 11.0f, 24.0f);
constexpr Rect DPI_KEY = Rect::new_(45.5f, 41.0f, 9.0f, 12.0f);
constexpr Rect FORWARD_KEY = Rect::new_(1.0f, 62.0f, 7.0f, 16.0f);
constexpr Rect BACK_KEY = Rect::new_(1.0f, 84.0f, 7.0f, 16.0f);

enum class Mirror {
    None,
    X,
};

// Unit box -> screen: scale and offset of the largest fit centered in `r`.
struct Fit {
    float k;
    float x;
    float y;

    // Rust `Fit::new`.
    static Fit new_(Rect r) {
        const float k = std::min(r.w / UNIT_W, r.h / UNIT_H);
        return Fit{k, r.x + (r.w - UNIT_W * k) / 2.0f, r.y + (r.h - UNIT_H * k) / 2.0f};
    }

    std::pair<float, float> pt(float px, float py) const {
        return {x + px * k, y + py * k};
    }

    Rect rect(Rect r) const {
        const auto [rx, ry] = pt(r.x, r.y);
        return Rect::new_(rx, ry, r.w * k, r.h * k);
    }

    // Path in screen space; `Mirror::X` flips it around the center line.
    std::vector<Seg> path(std::span<const Seg> segs, Mirror m) const {
        const auto fx = [m](float v) { return m == Mirror::X ? UNIT_W - v : v; };
        const auto p = [&](float px, float py) { return pt(fx(px), py); };
        std::vector<Seg> out;
        for (const Seg& s : segs) {
            out.push_back(std::visit(
                util::overloaded{
                    [&](const seg::Move& v) {
                        const auto [mx, my] = p(v._0, v._1);
                        return Seg{seg::Move{mx, my}};
                    },
                    [&](const seg::Line& v) {
                        const auto [lx, ly] = p(v._0, v._1);
                        return Seg{seg::Line{lx, ly}};
                    },
                    [&](const seg::Curve& v) {
                        const auto [x1, y1] = p(v._0, v._1);
                        const auto [x2, y2] = p(v._2, v._3);
                        const auto [ex, ey] = p(v._4, v._5);
                        return Seg{seg::Curve{x1, y1, x2, y2, ex, ey}};
                    },
                    [](const seg::Close&) { return Seg{seg::Close{}}; },
                },
                static_cast<const Seg::variant&>(s)));
        }
        return out;
    }
};

// Numbered markers; each is a click target for its button.
void markers(Frame& f, Fit fit, std::optional<size_t> lit) {
    for (size_t i = 0; i < MARKERS.size(); i++) {
        const auto [cx, cy] = fit.pt(MARKERS[i].first, MARKERS[i].second);
        const Rect hit = Rect::new_(cx - MARK_R - 2.0f, cy - MARK_R - 2.0f, 2.0f * MARK_R + 4.0f, 2.0f * MARK_R + 4.0f);
        f.button(act::EditButton{i}, hit);
        marker(f, cx, cy, i, lit == i);
    }
}

} // namespace

void mouse(Frame& f, Rect r, Marks marks) {
    const Fit fit = Fit::new_(r);
    const auto* buttons = std::get_if<marks::Buttons>(&marks);
    const std::optional<size_t> lit = buttons ? buttons->lit : std::nullopt;
    const Color line = th().muted;
    const Color fill = th().card_hi;

    const std::vector<Seg> body = fit.path(BODY, Mirror::None);
    f.g.fill_path(body, fill);

    // Lit main button: soft accent over its area.
    constexpr std::array<std::pair<size_t, Mirror>, 2> keys = {{{0, Mirror::None}, {1, Mirror::X}}};
    for (const auto& [i, m] : keys) {
        if (lit == i) {
            f.g.fill_path(fit.path(LEFT_KEY, m), th().accent_soft);
        }
    }
    f.g.stroke_path(fit.path(SPLIT, Mirror::None), OUTLINE, line);
    const auto [cx, top] = fit.pt(50.0f, 2.0f);
    const float bottom = fit.pt(50.0f, 57.0f).second;
    f.g.line(cx, top, cx, bottom, OUTLINE, line);

    // Small parts sit on top of the outline (side keys stick out of it).
    f.g.stroke_path(body, OUTLINE, line);
    constexpr std::array<std::pair<size_t, Rect>, 4> parts = {
        {{MIDDLE, WHEEL}, {DPI, DPI_KEY}, {FORWARD, FORWARD_KEY}, {BACK, BACK_KEY}}};
    for (const auto& [i, part] : parts) {
        const Rect pr = fit.rect(part);
        const float radius = std::min(pr.w, pr.h) / 2.0f;
        const Color c = lit == i ? th().accent : fill;
        f.g.fill(pr, radius, c);
        f.g.stroke(pr, radius, OUTLINE, line);
    }

    if (buttons) {
        markers(f, fit, lit);
    }
}

void marker(Frame& f, float cx, float cy, size_t index, bool lit) {
    const Color bg = lit ? th().accent : th().card;
    const Color fg = lit ? th().on_accent : th().text;
    f.g.circle(cx, cy, MARK_R, bg);
    if (!lit) {
        f.g.ring(cx, cy, MARK_R, 1.0f, th().muted);
    }
    const Rect r = Rect::new_(cx - MARK_R, cy - MARK_R, 2.0f * MARK_R, 2.0f * MARK_R);
    f.g.text(std::to_string(index + 1), r, Size::Caption, Weight::Semibold, Align::Center, fg);
}

} // namespace view::art
