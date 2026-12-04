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
//
// A private module of the view (Rust `mod mesh`): included only by
// view/internal.hpp.
#pragma once

#include <array>
#include <cstddef>
#include <optional>
#include <utility>
#include <vector>

#include "devices.hpp"

namespace view {

// view/internal.hpp
struct Frame;

} // namespace view

namespace view::mesh {

// The drawing fits a box of this size; callouts end at its sides.
inline constexpr float WIDTH = 220.0f;
inline constexpr float HEIGHT = 200.0f;

// Private to the module in Rust; here at namespace scope so the helpers
// of mesh.cpp can name them. Only `Mesh` holds them.
struct Tri {
    std::array<std::pair<float, float>, 3> pts;
    float depth;
    float shade;
    std::optional<size_t> button;
    // A button or wheel, not the shell.
    bool part;
};

struct Callout {
    size_t button;
    std::pair<float, float> anchor;
    // Height of the label and the level part of the leader.
    float y;
    bool left;
};

class Mesh;

// Builds the mesh of a mouse with the buttons of `layout`.
Mesh build(const devices::Layout& layout);

// Draws the mesh with its top-left corner at (`x`, `y`); `lit` is the
// button to highlight. The numbers at the sides are click targets.
void draw(Frame& f, const Mesh& mesh, float x, float y, std::optional<size_t> lit);

// The tests at the bottom of mesh.cpp read the private parts.
struct Tests;

class Mesh {
private:
    std::vector<Tri> tris_;
    std::vector<std::vector<std::pair<float, float>>> seams_;
    std::vector<Callout> callouts_;

    friend Mesh build(const devices::Layout& layout);
    friend void draw(Frame& f, const Mesh& mesh, float x, float y, std::optional<size_t> lit);
    friend struct Tests;
};

} // namespace view::mesh
