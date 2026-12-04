// Wire format of the Lionel mouse configuration channel.
//
// Recovered from the vendor app (`LIONEL BLACK.exe`). Every message is a
// 33-byte HID feature report on usage page 0xFF00:
//
//    0     1     2     3     4     5      6     7 ..
//   +-----+-----+-----+-----+-----+------+-----+---------------+
//   | 0C  | 01  | cmd | 00  | seq | 01   | len | data[len]     |
//   +-----+-----+-----+-----+-----+------+-----+---------------+
//
// Status is read by writing `cmd = 0x20` and reading the report back.
// Pure code only: no I/O here.
//
// Rust `pub use buttons::*` / `pub use sensors::{SENSORS, Sensor}`: the
// submodules' items are reachable as `protocol::Action`, `protocol::SENSORS`.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "protocol/sensors.hpp"

namespace protocol {

inline constexpr uint8_t REPORT_ID = 0x0C;
inline constexpr size_t REPORT_LEN = 33;
inline constexpr uint16_t VENDOR_ID = 0x248A;
inline constexpr uint16_t PID_WIRED = 0x5B2E;
inline constexpr uint16_t CONFIG_USAGE_PAGE = 0xFF00;
inline constexpr size_t STAGE_COUNT = 6;

using sensors::SENSORS;
using sensors::Sensor;

// Selects the DPI table by the sensor id from the status reply.
// Unknown ids keep the current table.
void set_sensor(uint8_t id);

// Table of the current sensor; points into `SENSORS` (static).
const Sensor& sensor();

// Number of DPI steps of the current sensor, e.g. 59 for PAW3325.
size_t dpi_steps();

// DPI value of a table index, e.g. `dpi_of(0) == 200`, `dpi_of(58) == 10000` (PAW3325).
uint32_t dpi_of(size_t index);

enum class PollingRate {
    Hz125,
    Hz250,
    Hz500,
    Hz1000,
};

// `impl PollingRate`.
namespace polling_rate {
inline constexpr std::array<PollingRate, 4> ALL = {PollingRate::Hz125, PollingRate::Hz250, PollingRate::Hz500, PollingRate::Hz1000};
uint32_t hz(PollingRate self);
} // namespace polling_rate

// DPI stage setup. `stages` hold table indices, `enabled` is a bit mask.
struct DpiConfig {
    std::array<size_t, STAGE_COUNT> stages{};
    uint8_t enabled = 0;
    size_t active = 0;

    bool operator==(const DpiConfig&) const = default;
};

enum class Charge {
    Discharging,
    Charging,
    Full,
};

struct Status {
    uint8_t battery = 0;
    Charge charge = Charge::Discharging;
    // Active DPI stage, 0-based. Changes when the DPI button is pressed.
    size_t active_stage = 0;
    uint8_t sensor = 0;
    // Whole reply, shown as diagnostics.
    std::array<uint8_t, REPORT_LEN> raw{};

    bool operator==(const Status&) const = default;
};

std::array<uint8_t, REPORT_LEN> status_request(uint8_t seq);

std::array<uint8_t, REPORT_LEN> polling_frame(PollingRate rate, uint8_t seq);

// Builds the DPI frame: `[(active+1)<<4 | count, mask, 6 x u16 LE code, pad]`.
std::array<uint8_t, REPORT_LEN> dpi_frame(const DpiConfig& cfg, uint8_t seq);

inline constexpr size_t DPI_COLOR_SLOTS = 8;
inline constexpr size_t BREATHING_MAX = 7;
inline constexpr size_t COLORFUL_SLOTS = 7;
inline constexpr uint8_t BRIGHTNESS_MAX = 4;
inline constexpr uint8_t SPEED_MAX = 3;

// Lighting effects offered by the vendor app, with their wire ids.
enum class Effect {
    Off = 0,
    Streaming = 1,
    Breathing = 2,
    Steady = 3,
    Neon = 4,
    Snake = 5,
    ColorfulSteady = 6,
    Wave = 9,
};

// `impl Effect`.
namespace effect {
inline constexpr std::array<Effect, 8> ALL = {
    Effect::Off, Effect::Streaming, Effect::Breathing, Effect::Steady,
    Effect::Neon, Effect::Snake, Effect::ColorfulSteady, Effect::Wave,
};
uint8_t id(Effect self);
std::optional<Effect> from_id(uint8_t id);
// Effects whose animation speed matters (vendor UI hides it for the rest).
bool has_speed(Effect self);
} // namespace effect

enum class Direction {
    Forward = 0,
    Reverse = 1,
};

// Lighting setup. Colors are `0xRRGGBB`; brightness 1..=4, speed 1..=3.
// Default member initialisers = `impl Default`: vendor defaults, rainbow
// streaming, medium brightness and speed.
struct Lighting {
    Effect effect = Effect::Streaming;
    uint8_t brightness = 2;
    uint8_t speed = 2;
    Direction direction = Direction::Forward;
    uint32_t steady = 0xFF00FF;
    std::vector<uint32_t> breathing = {0xFF0000, 0x00FF00, 0x0000FF};
    std::array<uint32_t, COLORFUL_SLOTS> colorful = {0xFF0000, 0x00FF00, 0x0000FF, 0xFFFF00, 0x00FFFF, 0xFA00FA, 0xFFFFFF};

    bool operator==(const Lighting&) const = default;
};

enum class Lod {
    Mm1 = 1,
    Mm2 = 2,
};

// Sleep timer and whether the lights go dark while the mouse moves.
struct Power {
    uint8_t sleep_min = 0;
    bool dark_while_moving = false;

    bool operator==(const Power&) const = default;
};

// `[effect, brightness<<4 | speed, params…]`; params depend on the effect.
std::array<uint8_t, REPORT_LEN> lighting_frame(const Lighting& l, uint8_t seq);

// Colors of the DPI indicator LED, one per stage (8 slots, 6 used).
std::array<uint8_t, REPORT_LEN> dpi_colors_frame(const std::array<uint32_t, DPI_COLOR_SLOTS>& colors, uint8_t seq);

// Button debounce in milliseconds (vendor default 12).
std::array<uint8_t, REPORT_LEN> debounce_frame(uint8_t ms, uint8_t seq);

std::array<uint8_t, REPORT_LEN> lod_frame(Lod lod, uint8_t seq);

std::array<uint8_t, REPORT_LEN> power_frame(const Power& p, uint8_t seq);

// Parses a status reply. `None` when the mouse is off or out of range.
std::optional<Status> parse_status(std::span<const uint8_t> r);

// `pub use buttons::*` (buttons.hpp is included below and includes this
// header first, so either include order works).
namespace buttons {}
using namespace buttons;

} // namespace protocol

#include "protocol/buttons.hpp"
