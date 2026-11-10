// Stand-ins for the t1 test binary (i18n, keys, theme, tray, shell, store,
// stats) until the platform backends and devices.cpp exist. Delete once
// src/platform/{windows,linux} and src/devices.cpp are in.
#include "devices.hpp"
#include "platform/platform.hpp"
#include "stats.hpp"

namespace platform {

// Tests never touch the user's real folders.
std::optional<std::filesystem::path> config_dir() {
    return std::nullopt;
}

bool dark_mode() {
    return true;
}

std::optional<std::string> user_locale() {
    return std::nullopt;
}

std::tuple<int64_t, int64_t, int64_t> today() {
    return {2026, 11, 10};
}

namespace input {

void start(void (*)(const ::stats::MouseInput&)) {}

bool has_vendor(size_t, uint16_t) {
    return false;
}

} // namespace input

} // namespace platform

namespace devices {

// Copy of the Rust `OLD_IDS` / `migrate_id` (devices.rs), which store's
// tests exercise.
std::string_view migrate_id(std::string_view id) {
    constexpr std::pair<std::string_view, std::string_view> OLD_IDS[] = {
        {"whiteshark-lionel", "whiteshark/lionel"},
        {"logitech-hidpp", "logitech/auto"},
        {"razer", "razer/auto"},
        {"eternico-ms480b", "eternico/aet-ms480b"},
        {"eternico-mvs490b", "eternico/aet-mvs490b"},
        {"steelseries", "steelseries/auto"},
        {"sinowealth", "sinowealth/auto"},
        {"glorious", "glorious/auto"},
        {"atk", "atk/auto"},
        {"vxe-vgn-lamzu", "vxe-vgn-lamzu/auto"},
        {"asus", "asus/auto"},
        {"corsair", "corsair/auto"},
        {"roccat", "roccat/auto"},
    };
    for (const auto& [old, new_] : OLD_IDS) {
        if (old == id) {
            return new_;
        }
    }
    return id;
}

} // namespace devices
