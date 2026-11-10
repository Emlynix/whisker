// Drivers for mice beyond the Lionel family. Each driver owns a HID
// channel and offers the same small surface: identify, read status,
// set DPI and report rate.
//
//   mouse service ──> Driver::{Hidpp, Razer} ──> hid_link::raw::Channel
//
// Rust `pub mod asus; …`: each driver has its own header,
// `drivers/<name>.hpp` (namespace `drivers::<name>`); this header does not
// include them (they include it).
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "hid_link.hpp"

namespace drivers {

// Which USB device a driver may open: the chosen mouse's vendor and
// product ids. Empty `pids` = any product of the vendor (auto-detect);
// `vid: None` = any vendor the driver knows. Two mice of one vendor
// then open the chosen one, not the first match.
struct Pick {
    std::optional<uint16_t> vid;
    std::vector<uint16_t> pids;

    bool operator==(const Pick&) const = default;

    bool allows(uint16_t vid, uint16_t pid) const;

    // HID collections of `vid` this pick allows.
    std::vector<hid_link::Interface> interfaces(uint16_t vid) const;
};

namespace dpi_range {
struct Steps {
    uint32_t min_ = 0;
    uint32_t max_ = 0;
    uint32_t step = 0;
    bool operator==(const Steps&) const = default;
};
struct List {
    std::vector<uint32_t> _0;
    bool operator==(const List&) const = default;
};
} // namespace dpi_range

// DPI values a mouse accepts.
struct DpiRange : std::variant<dpi_range::Steps, dpi_range::List> {
    using variant::variant;
    bool operator==(const DpiRange&) const = default;

    // All selectable values in order (for a slider).
    std::vector<uint32_t> values() const;
};

// What the opened mouse can do, learned when it is opened.
struct Ability {
    std::optional<DpiRange> dpi;
    // Report rates in Hz, ascending.
    std::vector<uint32_t> rates;
    bool battery = false;
    // Number of DPI stages, for mice that only report the stage.
    std::optional<uint8_t> stages;

    bool operator==(const Ability&) const = default;
};

// Identity details for the Device page.
struct Ident {
    std::string name;
    std::string firmware;
    std::string serial;
    std::string protocol;

    bool operator==(const Ident&) const = default;
};

// One status poll.
struct Reading {
    std::optional<uint8_t> battery;
    bool charging = false;
    std::optional<uint32_t> dpi;
    std::optional<uint32_t> rate_hz;
    // Current DPI stage (1-based), for mice that only report the stage.
    std::optional<uint8_t> stage;
    // Battery comes in coarse steps (Logitech M705: 90 / 50 / 20 / 5 %)
    // or from a voltage curve: show it as "≈ 50 %".
    bool battery_approx = false;

    bool operator==(const Reading&) const = default;
};

// Battery % from a Li-ion cell voltage (rough discharge curve).
uint8_t percent_from_mv(uint16_t mv);

} // namespace drivers
