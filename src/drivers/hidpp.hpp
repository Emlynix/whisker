// Logitech HID++ 2.0 (Lightspeed, Bolt, Unifying receivers and cable).
// Spec background: Solaar / libratbag docs.
//
//   long report (20 B):  11 | device | feature index | fn<<4 | sw | params[16]
//   error:               11 | device | FF | feature index | fn<<4|sw | code
//
// Feature indexes are per device and looked up through the root feature.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include "drivers/drivers.hpp"
#include "hid_link.hpp"

namespace drivers::hidpp {

inline constexpr uint16_t VID = 0x046D;

// Private in Rust; here because `request` returns an array of this size.
inline constexpr size_t LONG_LEN = 20;

// Request frame: `[11, device, feature, fn<<4|sw, params…]`.
std::array<uint8_t, LONG_LEN> request(uint8_t device, uint8_t feature, uint8_t func, std::span<const uint8_t> params);

// Reply to our request: `Some(Ok(params))`, `Some(Err(code))`, or `None`
// for unrelated reports (notifications, other requests).
std::optional<std::expected<std::vector<uint8_t>, uint8_t>> parse_reply(std::span<const uint8_t> r, uint8_t device, uint8_t feature,
                                                                        uint8_t func);

// `getSensorDpiList` payload after the sensor byte: big-endian values,
// `0xE000 | step` marks a range between neighbours, 0 ends the list.
// E.g. `00C8 E032 3E80` = 200..16000 step 50.
std::optional<DpiRange> parse_dpi_list(std::span<const uint8_t> b);

// Report-rate bitmask: bit n set = (n+1) ms supported. Returns Hz ascending.
std::vector<uint32_t> parse_rates(uint8_t mask);

class Hidpp {
public:
    // Finds a Logitech HID++ 2.0 mouse: every long collection, direct
    // (cable / Bluetooth) or receiver slots 1..6. A pointing device wins;
    // a device of unknown type is the fallback; a keyboard or other known
    // non-pointer is never opened (it must not get DPI or rate commands).
    static std::optional<std::pair<Hidpp, hid_link::DeviceInfo>> open(const Pick& pick);

    Ident ident();
    Ability ability();
    // `None` when the mouse does not answer (asleep or off).
    std::optional<Reading> read();
    bool set_dpi(uint32_t dpi);
    bool set_rate(uint32_t hz);

private:
    Hidpp(hid_link::raw::Channel ch, uint8_t device, std::unordered_map<uint16_t, uint8_t> features)
        : ch_(std::move(ch)), device_(device), features_(std::move(features)) {}

    // DeviceName.getDeviceType: 0 keyboard … 3 mouse.
    std::optional<uint8_t> kind();
    std::optional<std::vector<uint8_t>> call(uint8_t feature, uint8_t func, std::span<const uint8_t> params) const;
    // Root `getProtocolVersion`: answers only for a HID++ 2.0 device.
    bool ping() const;
    std::optional<uint8_t> feature(uint16_t id);

    hid_link::raw::Channel ch_;
    uint8_t device_;
    std::unordered_map<uint16_t, uint8_t> features_;
};

} // namespace drivers::hidpp
