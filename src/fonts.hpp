// The two bundled typefaces, subset to Latin (SIL Open Font License,
// texts in `assets/fonts`). Scripts they lack (Japanese, Korean,
// Chinese) fall back to the system's fonts.
#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string_view>
#include <utility>

namespace fonts {

// Family names as the files declare them.
inline constexpr std::string_view UI_FAMILY = "Inter";
inline constexpr std::string_view MONO_FAMILY = "JetBrains Mono";

// File name (for backends that load fonts from disk) and content
// (`build/gen/embed_*_ttf.inc`).
extern const std::array<std::pair<std::string_view, std::span<const uint8_t>>, 5> FILES;

} // namespace fonts
