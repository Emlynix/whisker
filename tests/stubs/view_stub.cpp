// Stand-ins for what the view modules call but is not linkable yet in
// their test binary (the platform's Gfx and theme query, edition). Only
// for linking with tools/check.sh; delete once those modules link.
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "edition.hpp"
#include "gfx.hpp"
#include "platform/platform.hpp"

namespace platform {

bool dark_mode() {
    return false;
}

std::optional<std::string> user_locale() {
    return std::nullopt;
}

} // namespace platform

namespace platform::gfx {

void Gfx::clear(::gfx::Color) const {}
void Gfx::fill(::gfx::Rect, float, ::gfx::Color) const {}
void Gfx::stroke(::gfx::Rect, float, float, ::gfx::Color) const {}
void Gfx::line(float, float, float, float, float, ::gfx::Color) const {}
void Gfx::polyline(std::span<const std::pair<float, float>>, float, ::gfx::Color) const {}
void Gfx::fill_path(std::span<const ::gfx::Seg>, ::gfx::Color) const {}
void Gfx::stroke_path(std::span<const ::gfx::Seg>, float, ::gfx::Color) const {}
void Gfx::text(std::string_view, ::gfx::Rect, ::gfx::Size, ::gfx::Weight, ::gfx::Align, ::gfx::Color) {}

} // namespace platform::gfx

namespace edition {

Edition* lend() {
    return nullptr;
}

void give_back() {}

bool updates_off() {
    return false;
}

} // namespace edition
