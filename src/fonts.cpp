// The two bundled typefaces, subset to Latin (SIL Open Font License,
// texts in `assets/fonts`). Scripts they lack (Japanese, Korean,
// Chinese) fall back to the system's fonts.
#include "fonts.hpp"

namespace fonts {

namespace {

constexpr uint8_t INTER_REGULAR[] = {
#embed "assets/fonts/Inter-Regular.ttf"
};
constexpr uint8_t INTER_MEDIUM[] = {
#embed "assets/fonts/Inter-Medium.ttf"
};
constexpr uint8_t INTER_SEMIBOLD[] = {
#embed "assets/fonts/Inter-SemiBold.ttf"
};
constexpr uint8_t MONO_MEDIUM[] = {
#embed "assets/fonts/JetBrainsMono-Medium.ttf"
};
constexpr uint8_t MONO_SEMIBOLD[] = {
#embed "assets/fonts/JetBrainsMono-SemiBold.ttf"
};

} // namespace

// File name (for backends that load fonts from disk) and content.
const std::array<std::pair<std::string_view, std::span<const uint8_t>>, 5> FILES = {{
    {"Inter-Regular.ttf", INTER_REGULAR},
    {"Inter-Medium.ttf", INTER_MEDIUM},
    {"Inter-SemiBold.ttf", INTER_SEMIBOLD},
    {"JetBrainsMono-Medium.ttf", MONO_MEDIUM},
    {"JetBrainsMono-SemiBold.ttf", MONO_SEMIBOLD},
}};

} // namespace fonts
