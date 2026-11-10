// Razer mice (protocol as documented by OpenRazer). 90-byte feature
// report, report id 0:
//
//    0       1    2..3       4      5     6      7    8..87   88   89
//   status | tid | remaining | proto | size | class | id | args | crc | 0
//   crc = xor of bytes 2..=87; reply status 02 = ok, 01 = busy
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <utility>

#include "drivers/drivers.hpp"
#include "hid_link.hpp"

namespace drivers::razer {

inline constexpr uint16_t VID = 0x1532;

// Private in Rust; here because the public signatures use them.
inline constexpr size_t REPORT_LEN = 90;
inline constexpr size_t BUF_LEN = REPORT_LEN + 1;
inline constexpr size_t ARGS = 80;

// Request: `[report id 0, report…]` ready for HidD_SetFeature.
// (`class_`: Rust `class`, a C++ keyword.)
std::array<uint8_t, BUF_LEN> request(uint8_t tid, uint8_t class_, uint8_t id, uint8_t size, std::span<const uint8_t> args);

// XOR of bytes 2..=87 of the 90-byte report.
uint8_t crc(std::span<const uint8_t> r);

// Reply args if the status is OK and it answers `class`/`id`.
std::expected<std::array<uint8_t, ARGS>, uint8_t> parse_reply(const std::array<uint8_t, BUF_LEN>& b, uint8_t class_, uint8_t id);

class Razer {
public:
    // Opens the collection that carries the 90-byte feature report and
    // finds the transaction id this model answers to.
    static std::optional<std::pair<Razer, hid_link::DeviceInfo>> open(const Pick& pick);

    Ident ident();
    Ability ability();
    // `None` when the mouse does not answer (asleep or off).
    std::optional<Reading> read();
    bool set_dpi(uint32_t dpi);
    bool set_rate(uint32_t hz);

private:
    Razer(hid_link::raw::Channel ch, uint8_t tid) : ch_(std::move(ch)), tid_(tid) {}

    std::expected<std::array<uint8_t, ARGS>, uint8_t> call(uint8_t class_, uint8_t id, uint8_t size, std::span<const uint8_t> args) const;

    hid_link::raw::Channel ch_;
    uint8_t tid_;
};

} // namespace drivers::razer
