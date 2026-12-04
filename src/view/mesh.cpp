// The mouse on the Buttons page: a low-poly mesh of a classic
// right-handed mouse, seen from the front-left above, with its buttons
// as parts; those the page can set light up.
//
//   body   a height field over a rounded footprint, 12 x 16 cells, the
//          inner vertices nudged so the triangles look hand-made
//   parts  1 left, 2 right (the shell in front of the seam), 3 wheel
//          (cylinder), 4 DPI button (box), 5 and 6 side buttons (boxes)
//   more   what the model's `Layout` adds: further side and top
//          buttons, a thumb grid, a sniper paddle, a thumb wheel, edge
//          buttons; parts without a number
//   view   orthographic, painter-sorted, back faces dropped, flat shading
//
// Geometry and numbers follow `mesh()` of the design mock-up. Building
// it is pure and done once; drawing only picks colors.
#include "view/mesh.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numbers>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "gfx.hpp"
#include "util.hpp"
#include "view/internal.hpp"

namespace view::mesh {

using devices::Hand;
using devices::Layout;
using gfx::Align;
using gfx::Color;
using gfx::Rect;
using gfx::Seg;
using gfx::Size;
using gfx::Weight;

namespace {

using P3 = std::array<float, 3>;

// Camera: turned and tilted toward the viewer.
constexpr float YAW = -0.62f;
constexpr float PITCH = 0.8f;
constexpr float SCALE = 1.45f;
constexpr std::pair<float, float> CENTER = {112.0f, 104.0f};
// Light from the top-front-left.
constexpr P3 LIGHT = {-0.35f, 0.45f, 0.82f};

// Footprint half-width, half-length, hump height, base height.
constexpr float HALF_W = 34.0f;
constexpr float HALF_L = 58.0f;
constexpr float HUMP = 30.0f;
constexpr float BASE = 2.0f;
// Grid of the body in (u, v), each in -1..=1.
constexpr size_t NU = 12;
constexpr size_t NV = 16;
// The seam behind the two main buttons.
constexpr float SEAM_V = -0.05f;
constexpr uint64_t JITTER_SEED = 5;

// Mesh regions (the mock-up's part numbers) to the app's button order:
// left, right, middle, back, forward, DPI. The last region is a part
// the page has no button for.
constexpr size_t REGIONS = 8;
constexpr std::array<std::optional<size_t>, REGIONS> REGION_BUTTON = {
    std::nullopt, 0, 1, 2, 5, 3, 4, std::nullopt,
};
constexpr size_t WHEEL = 3;
constexpr size_t TOP_KEY = 4;
constexpr size_t BACK_KEY = 5;
constexpr size_t FORWARD_KEY = 6;
constexpr size_t OTHER_PART = 7;
// Parts of one kind that are drawn; a mouse with more shows these.
constexpr uint8_t SIDE_MAX = 4;
constexpr uint8_t TOP_MAX = 3;
constexpr uint8_t EDGE_MAX = 2;
constexpr uint8_t GRID_MAX = 12;
// The flank of the shell, in u: where side parts sit.
constexpr float FLANK_U = 0.93f;
// Buttons whose callout goes to the left side.
constexpr std::array<size_t, 3> LEFT_CALLOUTS = {0, 3, 4};
// Callout labels keep this distance from each other.
constexpr float CALLOUT_STEP = 18.0f;

// Rust `f32::total_cmp(a, b) == Less`.
bool total_less(float a, float b) {
    auto key = [](float f) {
        int32_t bits = std::bit_cast<int32_t>(f);
        return bits ^ static_cast<int32_t>(static_cast<uint32_t>(bits >> 31) >> 1);
    };
    return key(a) < key(b);
}

P3 sub(P3 a, P3 b) {
    return {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
}

P3 cross(P3 a, P3 b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}

float dot(P3 a, P3 b) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

float len(P3 a) {
    return std::sqrt(dot(a, a));
}

// Model point to (screen x, screen y, depth).
P3 project(P3 p) {
    const float cy = std::cos(YAW), sy = std::sin(YAW), cp = std::cos(PITCH), sp = std::sin(PITCH);
    const float x = (p[0] * cy - p[1] * sy) * SCALE;
    const float y = (p[0] * sy + p[1] * cy) * SCALE;
    return {CENTER.first + x, CENTER.second + y * cp - p[2] * SCALE * sp, y * sp + p[2] * SCALE * cp};
}

// A normal that points toward the camera.
bool facing(P3 n) {
    const float cy = std::cos(YAW), sy = std::sin(YAW), cp = std::cos(PITCH), sp = std::sin(PITCH);
    return (n[0] * sy + n[1] * cy) * sp + n[2] * cp > 0.0f;
}

// Half-width of the footprint at `v`: wider at the back, ends rounded
// by a superellipse.
float half_width(float v) {
    const float a = std::abs(v);
    return HALF_W * (0.82f + 0.18f * (v + 1.0f) / 2.0f) * std::cbrt(std::max(1.0f - a * a * a, 0.0f));
}

// The thumb groove: the left side is a tenth narrower around v = 0.15.
float groove(float u, float v) {
    if (u >= 0.0f) {
        return 1.0f;
    }
    const float t = (v - 0.15f) / 0.3f;
    return 1.0f - 0.1f * std::exp(-(t * t));
}

// Height of the shell: the hump sits left of centre and toward the back.
float height(float u, float v) {
    const float up = u < 0.0f ? (u + 0.12f) / 0.88f : (u + 0.12f) / 1.12f;
    const float vp = (v - 0.22f) / 1.22f;
    return BASE + HUMP * std::pow(std::max(1.0f - vp * vp, 0.0f), 0.55f) * std::pow(std::max(1.0f - up * up, 0.0f), 0.32f);
}

P3 shell(float u, float v) {
    return {u * half_width(v) * groove(u, v), v * HALF_L, height(u, v)};
}

// The face of a box that is left out: it sits against the shell.
enum class Open {
    None,
    // +x: a part on the left flank.
    Px,
    // -x: a part on the right flank.
    Nx,
};

// The axis a cylinder turns around.
enum class Axis {
    // The scroll wheel.
    X,
    // A thumb wheel.
    Z,
};

// Which flank of the shell.
enum class Side {
    Left,
    Right,
};

// Sign of x on this side.
float sign(Side self) {
    return self == Side::Left ? -1.0f : 1.0f;
}

Open open(Side self) {
    return self == Side::Left ? Open::Px : Open::Nx;
}

// Rust `(f32, f32, f32)`: sum of x, sum of y, count.
struct Center {
    float x = 0.0f;
    float y = 0.0f;
    float n = 0.0f;
};

// Collects triangles that face the camera.
struct Builder {
    std::vector<Tri> tris;
    // Sum of the screen centres of each region's triangles, and their count.
    std::array<Center, REGIONS> centers{};
    P3 light;

    // `inside` is a point within the solid: normals point away from it.
    void tri(P3 a, P3 b, P3 c, size_t region, P3 inside) {
        P3 n = cross(sub(b, a), sub(c, a));
        const float nl = len(n);
        if (nl < 1e-6f) {
            return;
        }
        if (dot(n, sub(a, inside)) < 0.0f) {
            n = {-n[0], -n[1], -n[2]};
        }
        if (!facing(n)) {
            return;
        }
        const float shade = std::max(dot(n, light) / nl, 0.0f);
        const P3 pa = project(a), pb = project(b), pc = project(c);
        if (region != 0) {
            Center& k = centers[region];
            k = {k.x + (pa[0] + pb[0] + pc[0]) / 3.0f, k.y + (pa[1] + pb[1] + pc[1]) / 3.0f, k.n + 1.0f};
        }
        const float depth = (pa[2] + pb[2] + pc[2]) / 3.0f;
        tris.push_back(Tri{
            .pts = {{{pa[0], pa[1]}, {pb[0], pb[1]}, {pc[0], pc[1]}}},
            .depth = depth,
            .shade = shade,
            .button = REGION_BUTTON[region],
            .part = region != 0,
        });
    }

    void quad(const std::array<P3, 4>& q, size_t region, P3 inside) {
        tri(q[0], q[1], q[2], region, inside);
        tri(q[0], q[2], q[3], region, inside);
    }

    // A box around `c` with half-sizes `h`, without its `open` face.
    void block(P3 c, P3 h, size_t region, Open open) {
        auto v = [&](float dx, float dy, float dz) { return P3{c[0] + dx * h[0], c[1] + dy * h[1], c[2] + dz * h[2]}; };
        const std::array<P3, 4> top = {v(-1.0f, -1.0f, 1.0f), v(1.0f, -1.0f, 1.0f), v(1.0f, 1.0f, 1.0f), v(-1.0f, 1.0f, 1.0f)};
        const std::array<P3, 4> nx = {v(-1.0f, -1.0f, -1.0f), v(-1.0f, 1.0f, -1.0f), v(-1.0f, 1.0f, 1.0f), v(-1.0f, -1.0f, 1.0f)};
        const std::array<P3, 4> px = {v(1.0f, -1.0f, -1.0f), v(1.0f, -1.0f, 1.0f), v(1.0f, 1.0f, 1.0f), v(1.0f, 1.0f, -1.0f)};
        const std::array<P3, 4> ny = {v(-1.0f, -1.0f, -1.0f), v(-1.0f, -1.0f, 1.0f), v(1.0f, -1.0f, 1.0f), v(1.0f, -1.0f, -1.0f)};
        const std::array<P3, 4> py = {v(-1.0f, 1.0f, -1.0f), v(1.0f, 1.0f, -1.0f), v(1.0f, 1.0f, 1.0f), v(-1.0f, 1.0f, 1.0f)};
        for (const auto& face : {top, ny, py}) {
            quad(face, region, c);
        }
        if (open != Open::Nx) {
            quad(nx, region, c);
        }
        if (open != Open::Px) {
            quad(px, region, c);
        }
    }

    // A cylinder around `c` turning on `axis`: a wheel.
    void cylinder(P3 c, float radius, float half, Axis axis, size_t region, size_t sides) {
        auto p = [&](float a, float w) {
            if (axis == Axis::X) {
                return P3{c[0] + w, c[1] + radius * std::cos(a), c[2] + radius * std::sin(a)};
            }
            return P3{c[0] + radius * std::cos(a), c[1] + radius * std::sin(a), c[2] + w};
        };
        auto hub = [&](float w) { return axis == Axis::X ? P3{c[0] + w, c[1], c[2]} : P3{c[0], c[1], c[2] + w}; };
        constexpr float TAU = 2.0f * std::numbers::pi_v<float>;
        for (size_t k = 0; k < sides; k++) {
            const float a0 = TAU * static_cast<float>(k) / static_cast<float>(sides);
            const float a1 = TAU * static_cast<float>(k + 1) / static_cast<float>(sides);
            quad({p(a0, -half), p(a0, half), p(a1, half), p(a1, -half)}, region, c);
            for (float w : {-half, half}) {
                tri(hub(w), p(a0, w), p(a1, w), region, c);
            }
        }
    }

    // `count` side buttons in a row along one flank, front to back.
    //
    //   v: -0.21 ........ 0.31     two: centres -0.08 and 0.18
    //      [ forward ][ back ]
    void side_keys(Side side, uint8_t count) {
        constexpr float FROM_V = -0.21f;
        constexpr float SPAN_V = 0.52f;
        constexpr float GAP = 1.54f;
        const uint8_t n = std::min(count, SIDE_MAX);
        const float slot = SPAN_V / static_cast<float>(std::max<uint8_t>(n, 1));
        for (uint8_t k = 0; k < n; k++) {
            const P3 q = shell(sign(side) * FLANK_U, FROM_V + slot * (static_cast<float>(k) + 0.5f));
            // The page's Forward and Back are the first two on the left.
            size_t region = OTHER_PART;
            if (side == Side::Left && k == 0) {
                region = FORWARD_KEY;
            } else if (side == Side::Left && k == 1) {
                region = BACK_KEY;
            }
            block({q[0] + sign(side), q[1], q[2]}, {1.2f, slot * HALF_L / 2.0f - GAP, 1.8f}, region, open(side));
        }
    }

    // The buttons behind the wheel; returns the v where they start and
    // end (the middle seam leaves that out).
    std::optional<std::pair<float, float>> top_keys(uint8_t count) {
        constexpr float ONE_V = -0.25f;
        constexpr float FROM_V = -0.37f;
        constexpr float SPAN_V = 0.3f;
        const uint8_t n = std::min(count, TOP_MAX);
        if (n == 0) {
            return std::nullopt;
        }
        const float slot = n == 1 ? 0.12f : SPAN_V / static_cast<float>(n);
        const float first = n == 1 ? ONE_V : FROM_V + slot / 2.0f;
        for (uint8_t k = 0; k < n; k++) {
            const P3 q = shell(0.0f, first + slot * static_cast<float>(k));
            const size_t region = k == 0 ? TOP_KEY : OTHER_PART;
            block({0.0f, q[1], q[2] + 0.4f}, {2.4f, slot * HALF_L / 2.0f - 0.5f, 1.2f}, region, Open::None);
        }
        return std::pair{first - slot / 2.0f, first + slot * (static_cast<float>(n) - 0.5f)};
    }

    // A thumb grid on a flank: rows of small buttons, top row first.
    //
    //   12 -> 3 rows of 4      7, 8 -> 2 rows of 4      6 -> 2 rows of 3
    void grid_keys(Side side, uint8_t count) {
        constexpr float FROM_V = -0.2f;
        constexpr float SPAN_V = 0.56f;
        // Rows go down the flank: toward the edge of the footprint.
        constexpr std::array<float, 3> ROW_U = {0.9f, 0.955f, 0.99f};
        constexpr float LOWEST_Z = 3.2f;
        count = std::min(count, GRID_MAX);
        const uint8_t rows = count > 8 ? 3 : 2;
        const uint8_t cols = std::max<uint8_t>(static_cast<uint8_t>((count + rows - 1) / rows), 1);
        const float slot = SPAN_V / static_cast<float>(cols);
        const uint8_t total = std::min<uint8_t>(count, static_cast<uint8_t>(rows * cols));
        for (uint8_t k = 0; k < total; k++) {
            const size_t row = k / cols;
            const uint8_t col = k % cols;
            const P3 q = shell(sign(side) * ROW_U[row], FROM_V + slot * (static_cast<float>(col) + 0.5f));
            block({q[0] + 0.8f * sign(side), q[1], std::max(q[2], LOWEST_Z)}, {1.0f, slot * HALF_L / 2.0f - 0.8f, 1.5f}, OTHER_PART,
                  open(side));
        }
    }
};

// The body's grid in (u, v), its inner points nudged by up to a quarter
// of a cell; points near the seam are pulled onto it.
std::vector<std::vector<std::pair<float, float>>> grid() {
    constexpr uint64_t MODULUS = 2'147'483'647;
    uint64_t seed = JITTER_SEED;
    // Lehmer generator, as in the mock-up: the same mesh every time.
    auto rnd = [&] {
        seed = seed * 16'807 % MODULUS;
        return static_cast<float>(seed) / static_cast<float>(MODULUS);
    };
    std::vector<std::vector<std::pair<float, float>>> rows;
    for (size_t j = 0; j <= NV; j++) {
        std::vector<std::pair<float, float>> row;
        for (size_t i = 0; i <= NU; i++) {
            float u = -1.0f + 2.0f * static_cast<float>(i) / static_cast<float>(NU);
            float v = -1.0f + 2.0f * static_cast<float>(j) / static_cast<float>(NV);
            if (i > 0 && i < NU) {
                u += (rnd() - 0.5f) * 0.5f / static_cast<float>(NU) * 2.0f;
            }
            if (j > 0 && j < NV) {
                v += (rnd() - 0.5f) * 0.5f / static_cast<float>(NV) * 2.0f;
            }
            if (std::abs(v - SEAM_V) < 0.07f) {
                v = SEAM_V;
            }
            row.emplace_back(u, v);
        }
        rows.push_back(std::move(row));
    }
    return rows;
}

// A line on the shell, lifted a little so it is not buried in it.
std::vector<std::pair<float, float>> seam(std::pair<float, float> from, std::pair<float, float> to, size_t steps) {
    std::vector<std::pair<float, float>> out;
    for (size_t k = 0; k <= steps; k++) {
        const float t = static_cast<float>(k) / static_cast<float>(steps);
        const P3 p = shell(from.first + (to.first - from.first) * t, from.second + (to.second - from.second) * t);
        const P3 q = project({p[0], p[1], p[2] + 0.3f});
        out.emplace_back(q[0], q[1]);
    }
    return out;
}

// One callout per button, from the middle of its part to a number at
// the side; labels of one side keep their distance.
std::vector<Callout> callouts(const std::array<Center, REGIONS>& centers) {
    std::vector<std::pair<size_t, std::pair<float, float>>> anchors;
    for (size_t r = 1; r < centers.size(); r++) {
        if (!(centers[r].n > 0.0f) || !REGION_BUTTON[r]) {
            continue;
        }
        anchors.emplace_back(*REGION_BUTTON[r], std::pair{centers[r].x / centers[r].n, centers[r].y / centers[r].n});
    }
    std::stable_sort(anchors.begin(), anchors.end(), [](const auto& a, const auto& b) { return total_less(a.second.second, b.second.second); });

    std::vector<Callout> out;
    for (bool left : {true, false}) {
        float last = std::numeric_limits<float>::lowest();
        for (const auto& [button, anchor] : anchors) {
            const bool on_left = std::ranges::find(LEFT_CALLOUTS, button) != LEFT_CALLOUTS.end();
            if (on_left != left) {
                continue;
            }
            const float y = std::max(anchor.second, last + CALLOUT_STEP);
            last = y;
            out.push_back(Callout{.button = button, .anchor = anchor, .y = y, .left = left});
        }
    }
    return out;
}

// A level line from `x0` to `x1` in 2 px dashes.
void dashed(Frame& f, float x0, float x1, float y, Color c) {
    constexpr float DASH = 2.0f;
    const float from = std::min(x0, x1), to = std::max(x0, x1);
    float x = from;
    while (x < to) {
        f.g.fill(Rect::new_(x, y - 0.5f, std::min(DASH, to - x), 1.0f), 0.0f, c);
        x += 2.0f * DASH;
    }
}

} // namespace

Mesh build(const Layout& layout) {
    const float l = len(LIGHT);
    Builder b{.tris = {}, .centers = {}, .light = {LIGHT[0] / l, LIGHT[1] / l, LIGHT[2] / l}};
    const P3 origin = {0.0f, 0.0f, 0.0f};
    const auto g = grid();

    // The shell: two triangles per cell, the diagonal alternating.
    for (size_t j = 0; j < NV; j++) {
        for (size_t i = 0; i < NU; i++) {
            const auto a = g[j][i], bb = g[j][i + 1], c = g[j + 1][i + 1], d = g[j + 1][i];
            const std::pair<float, float> mid = {(a.first + c.first) / 2.0f, (a.second + c.second) / 2.0f};
            const size_t region = mid.second >= SEAM_V ? 0 : mid.first < 0.0f ? 1 : 2;
            const P3 pa = shell(a.first, a.second), pb = shell(bb.first, bb.second), pc = shell(c.first, c.second),
                     pd = shell(d.first, d.second);
            if ((i + j) % 2 == 0) {
                b.tri(pa, pb, pc, region, origin);
                b.tri(pa, pc, pd, region, origin);
            } else {
                b.tri(pa, pb, pd, region, origin);
                b.tri(pb, pc, pd, region, origin);
            }
        }
    }
    // A thin skirt down to the desk along both sides.
    for (size_t j = 0; j < NV; j++) {
        for (size_t i : {size_t{0}, NU}) {
            const P3 a = shell(g[j][i].first, g[j][i].second), c = shell(g[j + 1][i].first, g[j + 1][i].second);
            b.quad({a, c, P3{c[0] * 0.97f, c[1] * 0.99f, 0.0f}, P3{a[0] * 0.97f, a[1] * 0.99f, 0.0f}}, 0, origin);
        }
    }

    // The wheel, the buttons behind it, those on the flanks.
    constexpr float WHEEL_END_V = -0.4f;
    const P3 wheel = shell(0.0f, -0.5f);
    b.cylinder({0.0f, wheel[1], wheel[2] + 0.8f}, 5.5f, 2.8f, Axis::X, WHEEL, 12);
    const auto top = b.top_keys(layout.top);

    // What the thumb has more: on the right for a left-handed mouse. A
    // grid takes the whole flank: no plain side buttons beside it.
    const Side thumb = layout.hand == Hand::Left ? Side::Right : Side::Left;
    for (const auto& [side, count] : {std::pair{Side::Left, layout.left}, std::pair{Side::Right, layout.right}}) {
        if (layout.grid == 0 || side != thumb) {
            b.side_keys(side, count);
        }
    }
    b.grid_keys(thumb, layout.grid);
    if (layout.sniper) {
        const P3 q = shell(sign(thumb) * FLANK_U, -0.31f);
        b.block({q[0] + sign(thumb), q[1], q[2] - 1.0f}, {1.2f, 3.6f, 1.6f}, OTHER_PART, open(thumb));
    }
    if (layout.thumb_wheel) {
        const P3 q = shell(sign(thumb) * FLANK_U, 0.44f);
        b.cylinder({q[0] + 0.6f * sign(thumb), q[1], q[2] - 1.0f}, 4.2f, 1.6f, Axis::Z, OTHER_PART, 10);
    }
    // Edge buttons: on the left main button, by its outer edge.
    const uint8_t edges = std::min(layout.edge, EDGE_MAX);
    for (uint8_t k = 0; k < edges; k++) {
        const P3 q = shell(-0.74f, -0.5f + 0.2f * static_cast<float>(k));
        b.block({q[0], q[1], q[2] + 0.3f}, {1.8f, 4.2f, 1.0f}, OTHER_PART, Open::None);
    }
    // Painter's order: far first.
    std::stable_sort(b.tris.begin(), b.tris.end(), [](const Tri& x, const Tri& y) { return total_less(x.depth, y.depth); });

    // Seams: across behind the buttons, and along the middle with gaps
    // for the wheel and the buttons behind it.
    std::vector<std::vector<std::pair<float, float>>> seams = {seam({-0.98f, SEAM_V}, {0.98f, SEAM_V}, 24), seam({0.0f, -0.99f}, {0.0f, -0.6f}, 4)};
    const auto [keys_from, keys_to] = top.value_or(std::pair{SEAM_V, SEAM_V});
    for (const auto& [from, to] : {std::pair{WHEEL_END_V, keys_from}, std::pair{keys_to, SEAM_V}}) {
        if (to - from > 0.02f) {
            seams.push_back(seam({0.0f, from}, {0.0f, to}, 2));
        }
    }

    Mesh m;
    m.callouts_ = callouts(b.centers);
    m.tris_ = std::move(b.tris);
    m.seams_ = std::move(seams);
    return m;
}

void draw(Frame& f, const Mesh& mesh, float x, float y, std::optional<size_t> lit) {
    constexpr float LEFT_END = 18.0f;
    constexpr float RIGHT_END = 202.0f;
    constexpr float ELBOW = 10.0f;
    auto at = [&](std::pair<float, float> p) { return std::pair{x + p.first, y + p.second}; };
    auto alpha = [](float a) { return util::to_int<uint8_t>(std::clamp(a, 0.0f, 1.0f) * 255.0f); };

    for (const Tri& t : mesh.tris_) {
        const std::array<std::pair<float, float>, 3> pts = {at(t.pts[0]), at(t.pts[1]), at(t.pts[2])};
        const std::array<Seg, 4> path = {
            gfx::seg::Move{pts[0].first, pts[0].second},
            gfx::seg::Line{pts[1].first, pts[1].second},
            gfx::seg::Line{pts[2].first, pts[2].second},
            gfx::seg::Close{},
        };
        // The lit part in the accent; the rest in the text color, the
        // button parts a shade stronger.
        if (t.button.has_value() && t.button == lit) {
            f.g.fill_path(path, Color{th().acc_fill._0, alpha(0.3f + 0.55f * t.shade)});
            f.g.stroke_path(path, 0.6f, Color{th().acc_fill._0, alpha(0.95f)});
            continue;
        }
        const bool part = t.part;
        f.g.fill_path(path, Color{th().text._0, alpha((part ? 0.08f : 0.04f) + 0.42f * t.shade * t.shade)});
        f.g.stroke_path(path, 0.55f, Color{th().text._0, alpha(part ? 0.5f : 0.32f)});
    }
    for (const auto& s : mesh.seams_) {
        std::vector<std::pair<float, float>> pts;
        pts.reserve(s.size());
        for (const auto& p : s) {
            pts.push_back(at(p));
        }
        f.g.polyline(pts, 1.2f, Color{th().text._0, alpha(0.9f)});
    }

    for (const Callout& c : mesh.callouts_) {
        const bool on = lit == c.button;
        const Color ink = on ? th().acc_fill : th().muted;
        const auto [ax, ay] = at(c.anchor);
        const float level = y + c.y;
        const float elbow = c.left ? ax - ELBOW : ax + ELBOW;
        const float end = c.left ? x + LEFT_END : x + RIGHT_END;
        f.g.line(ax, ay, elbow, level, on ? 1.0f : 0.7f, ink);
        if (on) {
            f.g.fill(Rect::new_(std::min(elbow, end), level - 0.5f, std::abs(elbow - end), 1.0f), 0.0f, ink);
        } else {
            dashed(f, elbow, end, level, ink);
        }
        f.g.fill(Rect::new_(ax - 1.5f, ay - 1.5f, 3.0f, 3.0f), 0.0f, on ? th().acc_fill : th().panel);
        f.g.stroke(Rect::new_(ax - 1.5f, ay - 1.5f, 3.0f, 3.0f), 0.0f, 1.0f, ink);

        // The number: also a way to pick the button.
        const Rect label = c.left ? Rect::new_(x, level - 9.0f, LEFT_END - 4.0f, 18.0f)
                                  : Rect::new_(x + RIGHT_END + 4.0f, level - 9.0f, WIDTH - RIGHT_END - 4.0f, 18.0f);
        f.button(act::EditButton{c.button}, Rect::new_(label.x - 2.0f, label.y, label.w + 4.0f, label.h));
        const Align align = c.left ? Align::Right : Align::Left;
        f.g.text(std::to_string(c.button + 1), label, Size::Key, Weight::Semibold, align, on ? th().acc : th().text);
    }
}

} // namespace view::mesh

#ifdef WHISKER_TESTS
#include "test.hpp"

namespace view::mesh {

// Reads the private parts of a `Mesh`.
struct Tests {
    static const std::vector<Tri>& tris(const Mesh& m) {
        return m.tris_;
    }
    static const std::vector<Callout>& callouts(const Mesh& m) {
        return m.callouts_;
    }
};

} // namespace view::mesh

namespace {

using view::mesh::build;
using view::mesh::Callout;
using view::mesh::HEIGHT;
using view::mesh::Tests;
using view::mesh::Tri;
using view::mesh::WIDTH;
namespace layout = devices::layout;

// Rust `(0.0..=WIDTH).contains(&x) && (0.0..=HEIGHT).contains(&y)`.
bool in_box(std::pair<float, float> p) {
    return p.first >= 0.0f && p.first <= WIDTH && p.second >= 0.0f && p.second <= HEIGHT;
}

size_t parts(const devices::Layout& l) {
    const auto m = build(l);
    return static_cast<size_t>(std::ranges::count_if(Tests::tris(m), [](const Tri& t) { return t.part; }));
}

} // namespace

TEST_CASE("mesh_is_the_same_every_time_and_has_all_six_buttons") {
    const auto a = build(layout::GENERIC), b = build(layout::GENERIC);
    CHECK_EQ(Tests::tris(a).size(), Tests::tris(b).size());
    CHECK(Tests::tris(a).size() > 300);
    for (size_t button = 0; button < 6; button++) {
        CHECK(std::ranges::any_of(Tests::tris(a), [&](const Tri& t) { return t.button == button; }));
        CHECK_EQ(std::ranges::count_if(Tests::callouts(a), [&](const Callout& c) { return c.button == button; }), 1);
    }
}

TEST_CASE("drawing_fits_its_box_and_labels_keep_apart") {
    const auto m = build(layout::GENERIC);
    for (const Tri& t : Tests::tris(m)) {
        for (const auto& p : t.pts) {
            CHECK(in_box(p));
        }
    }
    for (bool left : {true, false}) {
        std::vector<float> ys;
        for (const Callout& c : Tests::callouts(m)) {
            if (c.left == left) {
                ys.push_back(c.y);
            }
        }
        std::ranges::sort(ys);
        CHECK_EQ(ys.size(), size_t{3});
        bool apart = true;
        for (size_t k = 1; k < ys.size(); k++) {
            apart = apart && ys[k] - ys[k - 1] >= view::mesh::CALLOUT_STEP - 0.01f;
        }
        CHECK(apart);
    }
}

TEST_CASE("far_triangles_are_drawn_first") {
    const auto m = build(layout::GENERIC);
    const auto& tris = Tests::tris(m);
    bool sorted = true;
    for (size_t k = 1; k < tris.size(); k++) {
        sorted = sorted && tris[k - 1].depth <= tris[k].depth;
    }
    CHECK(sorted);
}

TEST_CASE("every_part_of_a_layout_is_drawn_inside_the_box") {
    const devices::Layout plain = layout::PLAIN;
    const devices::Layout all = {.left = 255, .right = 255, .top = 255, .edge = 255, .grid = 255, .tilt = true, .thumb_wheel = true, .sniper = true, .hand = devices::Hand::Right};
    const auto full = build(all);
    for (const Tri& t : Tests::tris(full)) {
        for (const auto& p : t.pts) {
            CHECK(in_box(p));
        }
    }

    // Each kind of part adds triangles to the plain mouse.
    auto with = [&](auto set) {
        devices::Layout l = plain;
        set(l);
        return l;
    };
    const std::array<devices::Layout, 6> more = {
        with([](auto& l) { l.left = 1; }),
        with([](auto& l) { l.top = 1; }),
        with([](auto& l) { l.edge = 1; }),
        with([](auto& l) { l.grid = 6; }),
        with([](auto& l) { l.thumb_wheel = true; }),
        with([](auto& l) { l.sniper = true; }),
    };
    for (const auto& l : more) {
        CHECK(parts(l) > parts(plain));
    }
    CHECK(parts(with([](auto& l) { l.left = 4; })) > parts(with([](auto& l) { l.left = 2; })));
    CHECK(parts(with([](auto& l) { l.grid = 12; })) > parts(with([](auto& l) { l.grid = 6; })));

    // No side buttons: no callouts for Back and Forward.
    CHECK_EQ(Tests::callouts(build(plain)).size(), size_t{3});
    CHECK_EQ(Tests::callouts(build(layout::GENERIC)).size(), size_t{6});
}

#endif
