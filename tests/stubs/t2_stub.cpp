// Stand-ins for the t2 test binary (hid_link, protocol, drivers, mouse)
// until the platform backends and the other drivers exist. Nothing here
// touches a device: enumeration finds nothing, channels never open.
// Delete once src/platform/*/ and src/drivers/{asus,corsair,oemhid,
// roccat,sinowealth,steelseries}.cpp are in.
#include "drivers/asus.hpp"
#include "drivers/corsair.hpp"
#include "drivers/oemhid.hpp"
#include "drivers/roccat.hpp"
#include "drivers/sinowealth.hpp"
#include "drivers/steelseries.hpp"
#include "hid_link.hpp"
#include "platform/platform.hpp"

// ---- platform::hid / platform::bluetooth -----------------------------------

namespace platform::hid {

struct Channel::Impl {};

Channel::Channel(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Channel::Channel(Channel&&) noexcept = default;
Channel& Channel::operator=(Channel&&) noexcept = default;
Channel::~Channel() = default;

std::optional<Channel> Channel::open(std::string_view) {
    return std::nullopt;
}

bool Channel::write(std::span<const uint8_t>, std::chrono::milliseconds) const {
    return false;
}

std::optional<std::vector<uint8_t>> Channel::read(size_t, std::chrono::milliseconds) const {
    return std::nullopt;
}

bool Channel::set_feature(std::span<const uint8_t>) const {
    return false;
}

bool Channel::get_feature(std::span<uint8_t>) const {
    return false;
}

std::optional<::hid_link::ReportLayout> layout(std::string_view) {
    return std::nullopt;
}

std::vector<::hid_link::Interface> interfaces(uint16_t) {
    return {};
}

std::vector<::hid_link::Interface> mice() {
    return {};
}

} // namespace platform::hid

namespace platform::bluetooth {

std::optional<uint8_t> battery(std::string_view) {
    return std::nullopt;
}

std::optional<std::string> name(std::string_view) {
    return std::nullopt;
}

} // namespace platform::bluetooth

// ---- other drivers: never open ----------------------------------------------

#define T2_STUB_DRIVER(ns, Cls)                                                          \
    std::optional<std::pair<drivers::ns::Cls, hid_link::DeviceInfo>> drivers::ns::Cls::open(const Pick&) { \
        return std::nullopt;                                                             \
    }                                                                                    \
    drivers::Ident drivers::ns::Cls::ident() {                                           \
        return {};                                                                       \
    }                                                                                    \
    drivers::Ability drivers::ns::Cls::ability() {                                       \
        return {};                                                                       \
    }                                                                                    \
    std::optional<drivers::Reading> drivers::ns::Cls::read() {                           \
        return std::nullopt;                                                             \
    }                                                                                    \
    bool drivers::ns::Cls::set_dpi(uint32_t) {                                           \
        return false;                                                                    \
    }                                                                                    \
    bool drivers::ns::Cls::set_rate(uint32_t) {                                          \
        return false;                                                                    \
    }

T2_STUB_DRIVER(asus, Asus)
T2_STUB_DRIVER(corsair, Corsair)
T2_STUB_DRIVER(oemhid, OemHid)
T2_STUB_DRIVER(roccat, Roccat)
T2_STUB_DRIVER(sinowealth, Sinowealth)
T2_STUB_DRIVER(steelseries, SteelSeries)
