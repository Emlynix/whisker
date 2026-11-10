// Eternico AET-MS480B 2.4 GHz receiver (1D57:FA60). Listen-only: the
// receiver reports on its own, nothing is ever sent to it.
//
//   collection usage page 0x0A, input report 03 (5 bytes):
//     03 10 40 01 BB   every ~2 s while the mouse is on; BB = battery / 10
//     03 00 10 0N 00   DPI button pressed, N = stage 1..4
//
// Battery meaning is inferred: 09 matched 90 % read over Bluetooth.
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <variant>

#include "drivers/drivers.hpp"
#include "hid_link.hpp"

namespace drivers::eternico {

inline constexpr uint16_t VID = 0x1D57;
inline constexpr uint16_t PID = 0xFA60;
inline constexpr uint8_t STAGES = 4;

namespace report {
// Mouse alive, battery in %.
struct Heartbeat {
    uint8_t _0 = 0;
    bool operator==(const Heartbeat&) const = default;
};
// DPI stage 1..=STAGES.
struct Stage {
    uint8_t _0 = 0;
    bool operator==(const Stage&) const = default;
};
} // namespace report

struct Report : std::variant<report::Heartbeat, report::Stage> {
    using variant::variant;
    bool operator==(const Report&) const = default;
};

std::optional<Report> parse(std::span<const uint8_t> r);

class Eternico {
public:
    static std::optional<std::pair<Eternico, hid_link::DeviceInfo>> open(const Pick& pick);

    Ident ident();
    Ability ability();
    // Drains queued reports and waits for one heartbeat; `None` when the
    // mouse is off (no heartbeat).
    std::optional<Reading> read();

private:
    Eternico(hid_link::raw::Channel ch, std::optional<uint8_t> stage) : ch_(std::move(ch)), stage_(stage) {}

    hid_link::raw::Channel ch_;
    std::optional<uint8_t> stage_;
};

} // namespace drivers::eternico
