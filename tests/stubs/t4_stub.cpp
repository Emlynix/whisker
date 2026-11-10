// Stand-ins for the t4 test binary (devices, update) until the platform
// backends exist. Delete once src/platform/{windows,linux} are in.
#include "platform/platform.hpp"

namespace platform {

std::optional<std::filesystem::path> current_exe() {
    return std::nullopt;
}

bool spawn(const std::filesystem::path&, std::string_view) {
    return false;
}

namespace net {

// No network in tests.
std::expected<Reply, NetError> get(const Fetch&) {
    return std::unexpected(NetError::Failed);
}

} // namespace net

namespace sign {

// The real verifier is CNG (Windows); Linux refuses everything.
bool verify_p256(const std::array<uint8_t, 64>&, const std::array<uint8_t, 32>&, const std::array<uint8_t, 64>&) {
    return false;
}

} // namespace sign

} // namespace platform

#include "drivers/oemhid.hpp"

namespace platform {

// i18n::system_lang asks the OS; tests run in English.
std::optional<std::string> user_locale() {
    return std::nullopt;
}

} // namespace platform

namespace drivers::oemhid {

// Same values as drivers/oemhid.rs (`[VID_ATK, VID_COMPX]`).
const std::array<uint16_t, 2> VIDS = {0x373B, 0x3554};

} // namespace drivers::oemhid

#include "hid_link.hpp"

namespace platform::hid {

// drivers::Pick::interfaces; no devices in tests.
std::vector<::hid_link::Interface> interfaces(uint16_t) {
    return {};
}

} // namespace platform::hid
