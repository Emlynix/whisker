// Logitech HID++ 2.0 (Lightspeed, Bolt, Unifying receivers and cable).
// Spec background: Solaar / libratbag docs.
//
//   long report (20 B):  11 | device | feature index | fn<<4 | sw | params[16]
//   error:               11 | device | FF | feature index | fn<<4|sw | code
//
// Feature indexes are per device and looked up through the root feature.
#pragma once

#include <array>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "drivers/drivers.hpp"
#include "hid_link.hpp"

namespace drivers::hidpp {

inline constexpr uint16_t VID = 0x046D;

// Private in Rust; here because `request` returns an array of this size.
inline constexpr size_t LONG_LEN = 20;

// Function and software id as one byte: `fn<<4 | sw`.
uint8_t tag(uint8_t func, uint8_t sw);

// Request frame: `[11, device, feature, tag, params…]`.
std::array<uint8_t, LONG_LEN> request(uint8_t device, uint8_t feature, uint8_t tag, std::span<const uint8_t> params);

// Reply to our request: `Some(Ok(params))`, `Some(Err(code))`, or `None`
// for unrelated reports (notifications, other requests).
std::optional<std::expected<std::vector<uint8_t>, uint8_t>> parse_reply(std::span<const uint8_t> r, uint8_t device, uint8_t feature,
                                                                        uint8_t tag);

// `getSensorDpiList` payload after the sensor byte: big-endian values,
// `0xE000 | step` marks a range between neighbours, 0 ends the list.
// E.g. `00C8 E032 3E80` = 200..16000 step 50.
std::optional<DpiRange> parse_dpi_list(std::span<const uint8_t> b);

// Report-rate bitmask: bit n set = (n+1) ms supported. Returns Hz ascending.
std::vector<uint32_t> parse_rates(uint8_t mask);

// The reports of one HID++ collection: the device, or a test double.
// Rust trait `Wire`, implemented by `Channel` as it is.
template <class W>
concept Wire = requires(const W& w, std::span<const uint8_t> report, size_t len, std::chrono::milliseconds timeout) {
    { w.write(report, timeout) } -> std::same_as<bool>;
    { w.read(len, timeout) } -> std::same_as<std::optional<std::vector<uint8_t>>>;
};

// Rust `Hidpp<W: Wire = Channel>`. Members are defined in hidpp.cpp and
// instantiated there for `Channel` (and the tests' double).
template <Wire W = hid_link::raw::Channel>
class Hidpp {
public:
    // Finds a Logitech HID++ 2.0 mouse: every long collection, direct
    // (cable / Bluetooth) or receiver slots 1..6. A pointing device wins;
    // a device of unknown type is the fallback; a keyboard or other known
    // non-pointer is never opened (it must not get DPI or rate commands).
    // `impl Hidpp` (the `Channel` one only).
    static std::optional<std::pair<Hidpp, hid_link::DeviceInfo>> open(const Pick& pick)
        requires std::same_as<W, hid_link::raw::Channel>;

    Ident ident();
    // Who is in charge of DPI and report rate, for the log and bug
    // reports; `None` without onboard profiles. A read request only.
    std::optional<std::string> onboard_note();
    // Lines for a bug report: the feature table and the onboard mode.
    // Read requests only.
    std::vector<std::string> details();
    Ability ability();
    // `None` when the mouse does not answer (asleep or off).
    std::optional<Reading> read();
    bool set_dpi(uint32_t dpi);
    bool set_rate(uint32_t hz);

private:
#ifdef WHISKER_TESTS
    // The ported tests drive a double through `on` and the private calls.
    friend struct HidppTest;
#endif

    // When a call sends the extra request that releases a held reply.
    enum class Nudge {
        // Only after the device stayed silent: a prompt device gets one request.
        IfSilent,
        // Right away: an empty receiver slot then costs one timeout, not two.
        Always,
    };

    Hidpp(W ch, uint8_t device) : ch_(std::move(ch)), device_(device) {}

    // Starts the software ids after the last opened device's.
    static Hidpp on(W ch, uint8_t device);

    // DeviceName.getDeviceType: 0 keyboard … 3 mouse. `Some(None)` when
    // the device has no name feature, `None` when it gave no clean answer.
    std::optional<std::optional<uint8_t>> kind();
    std::optional<std::vector<uint8_t>> call(uint8_t feature, uint8_t func, std::span<const uint8_t> params) const;
    // One request and its reply.
    //
    // A receiver may hand each reply over only when the next request
    // arrives (seen with an M705 on a Unifying receiver):
    //
    //   request A ──>            request A ──>
    //             <── reply A    nudge     ──>
    //   request B ──>                      <── reply A
    //             <── reply B    (reply to the nudge waits for the next request)
    //     prompt device              late device
    //
    // Every request has its own software id, so a reply that comes late is
    // never taken for the answer to the request after it.
    std::optional<std::vector<uint8_t>> exchange(uint8_t feature, uint8_t func, std::span<const uint8_t> params, Nudge nudge) const;
    // The tag of a new request: the next software id, `SW_FIRST..=SW_LAST`.
    uint8_t next_tag(uint8_t func) const;
    // A ping whose only job is to make the device send what it holds.
    void nudge() const;
    // The reply to the request `tag`; other reports are skipped.
    std::optional<std::expected<std::vector<uint8_t>, uint8_t>> reply(uint8_t feature, uint8_t tag) const;
    // Root `getProtocolVersion`: answers only for a HID++ 2.0 device.
    bool ping() const;
    std::optional<uint8_t> feature(uint16_t id);
    // (index, feature id) of every feature the device lists.
    std::vector<std::pair<uint8_t, uint16_t>> feature_table();

    W ch_;
    uint8_t device_;
    std::unordered_map<uint16_t, uint8_t> features_;
    // Software id of the last request (Rust `Cell`).
    mutable uint8_t sw_ = 0;
    // The device holds each reply until the next request arrives.
    mutable bool late_ = false;
};

} // namespace drivers::hidpp
