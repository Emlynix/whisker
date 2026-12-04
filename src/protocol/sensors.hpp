// DPI tables of the sensors the vendor app supports, extracted by running
// its table builder (0x408760) under emulation for each sensor id.
// A stage stores an index into its sensor's table; the wire carries the
// table's code and the DPI is `value * 50`.
//
//   status[0x0F] = 0x25 -> PAW3325: index 0 -> code 1, 4 * 50 = 200 DPI
#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

namespace protocol::sensors {

struct Sensor {
    // Sensor id byte of the status reply.
    uint8_t id = 0;
    std::string_view name;
    // Wire code of index 0; codes then count up by one.
    uint16_t first_code = 0;
    // DPI / 50 per index.
    std::span<const uint16_t> values;
};

// Defined in sensors.cpp next to the private value tables.
extern const std::array<Sensor, 10> SENSORS;

} // namespace protocol::sensors
