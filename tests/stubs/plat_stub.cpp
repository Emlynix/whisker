// Stand-ins for core modules the platform backends call that have no
// working .cpp yet, so the backend test binaries link. Delete each once
// its module is ported. Never linked into the app.
#include <cstdarg>

#include "fonts.hpp"
#include "i18n.hpp"
#include "log.hpp"
#include "shell.hpp"
#include "store.hpp"
#include "tray.hpp"

// ---- fonts (fonts.cpp) ------------------------------------------------------

namespace fonts {
// No bytes: a backend loading them gets an empty font set.
const std::array<std::pair<std::string_view, std::span<const uint8_t>>, 5> FILES = {{
    {"Inter-Regular.ttf", {}},
    {"Inter-Medium.ttf", {}},
    {"Inter-SemiBold.ttf", {}},
    {"JetBrainsMono-Medium.ttf", {}},
    {"JetBrainsMono-SemiBold.ttf", {}},
}};
} // namespace fonts

// ---- i18n (i18n.cpp) --------------------------------------------------------

namespace i18n {
std::string_view tr(T) {
    return "";
}
} // namespace i18n

// ---- log_ (log.cpp) ---------------------------------------------------------

namespace log_ {
void log(const char*, ...) {}

bool crash_raw(std::span<const uint8_t>) {
    return true;
}
} // namespace log_

// ---- store (store.cpp) ------------------------------------------------------

namespace store {
void remove_data() {}
} // namespace store

// ---- tray (tray.cpp) --------------------------------------------------------

namespace tray {
std::vector<uint32_t> glyph(Level) {
    return std::vector<uint32_t>(ICON_SIZE * ICON_SIZE, 0);
}
} // namespace tray

// ---- shell (shell.cpp) ------------------------------------------------------

namespace shell {
void Pointer::set_hits(std::vector<view::Hit>) {}

std::optional<view::Act> Pointer::hot() const {
    return std::nullopt;
}

bool Pointer::busy() const {
    return false;
}

Moved Pointer::moved(float, float) {
    return moved::Redraw{};
}

std::optional<std::pair<view::Act, size_t>> Pointer::down(float, float) {
    return std::nullopt;
}

Released Pointer::up(float, float) {
    return released::Nothing{};
}

void Pointer::leave() {}

bool Pointer::caption_at(float, float) const {
    return false;
}
} // namespace shell

#ifdef __linux__
// ---- Linux backend only: log_::name (log.cpp), for hid_link.cpp ----------

namespace log_ {
std::string name(std::string_view s) {
    return std::string(s);
}
} // namespace log_
#endif
