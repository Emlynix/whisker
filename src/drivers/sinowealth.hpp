// Sinowealth-based OEM mice (Glorious, Genesis, Marvo, Mad Dog, ...).
// Protocol as documented by libratbag `driver-sinowealth.c` (MIT),
// collection split on Windows as used by OpenRGB. Experimental: never
// run on hardware.
//
//    command collection (feature 05, 6 B)   config collection (feature 04|06, 520 B)
//
//    firmware: SET 05 01 ..  GET 05 -> 05 01 'V' '1' '0' '3'
//    read:     SET 05 11 ..  ─────────> GET 04 -> config block
//    write:                             SET 04 11 00 LL <rest as read>
//                                       LL = config size - 8
//
//    block: 0 id | 1 cmd | 3 LL (0 on read) | 9 sensor
//           10 flags:4 rate:4 | 11 active:4 count:4 | 12 disabled slots
//           13..29 eight DPI slots (one byte, or X,Y pairs when flag XY)
//
// Vendor and product ids are reused by unrelated devices (OpenRGB
// bricked keyboards that way), so a mouse is only driven when its
// firmware version is in `MODELS`.
//
// Fields marked "private in Rust" are public here so sinowealth.cpp can
// build the constant tables as aggregates; only sinowealth.cpp touches them.
#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "drivers/drivers.hpp"
#include "hid_link.hpp"

namespace drivers::sinowealth {

// Sinowealth's own id, and the one Glorious moved to (Model O Eternal).
inline constexpr std::array<uint16_t, 2> VIDS = {0x258A, 0x3794};

// Config report with its id byte.
inline constexpr size_t BLOCK_LEN = 520;

// Sensor id at byte 9 of the block.
enum class Sensor {
    Pmw3360,
    Pmw3212,
    Pmw3327,
    Pmw3389,
};

// `impl Sensor` (private `from_raw` / `bias` live in sinowealth.cpp).
namespace sensor {
uint32_t max_dpi(Sensor self);
// Raw slot value to DPI, e.g. 3360: 7 -> 800.
uint32_t dpi(Sensor self, uint8_t raw);
// DPI to raw slot value, clamped and rounded down to the step.
uint8_t raw(Sensor self, uint32_t dpi);
} // namespace sensor

// One supported firmware (libratbag `data/devices/*.device`).
struct Model {
    uint16_t vid = 0;
    uint16_t pid = 0;
    // Firmware version string the mouse reports.
    std::string_view fw;
    std::string_view name;
    // private in Rust:
    // Config size to write back; `None` = unknown, read-only.
    std::optional<size_t> write_len;
    uint8_t profiles = 0;
};

// Sizes: 131 from gloriousctl / OpenRGB (Glorious, DM5) and the 0029
// device file, 123 from the 0051 and 1007 device files.
// Defined in sinowealth.cpp (Rust `pub const MODELS: &[Model]`).
extern const std::span<const Model> MODELS;

// The settings of a validated block.
struct Config {
    Sensor sensor = Sensor::Pmw3360;
    uint32_t rate_hz = 0;
    uint32_t dpi = 0;
    // private in Rust:
    // Slot (0..8) of the active DPI stage.
    size_t slot = 0;
    bool xy = false;

    bool operator==(const Config&) const = default;
};

// Firmware version from a `05 01` reply, e.g. `05 01 56 31 30 33` -> "V103".
std::optional<std::string> parse_fw(std::span<const uint8_t> r);

// Validates a block read with report `id` after command `cmd`.
//
//   04 11 00 00 .. .. .. .. .. 06 04 26 C0 03 07 0F ..
//               3360 ─┘ 1000 Hz ┘  │  └ slots 6,7 off
//                   stage 2 of 6 ──┘   slot 1 = 07 -> 800 DPI
std::optional<Config> decode(std::span<const uint8_t> b, uint8_t id, uint8_t cmd);

// Sets the active stage's DPI (X and Y) in a decoded block.
void encode_dpi(std::span<uint8_t> b, const Config& c, uint32_t dpi);

// Sets the nearest supported rate, keeping the flag nibble.
void encode_rate(std::span<uint8_t> b, uint32_t hz);

// False when the bytes past the settings are all zero: a premature read
// (see `SETTLE`) that, written back, would wipe buttons, RGB and macros.
bool tail_intact(std::span<const uint8_t> b, size_t config_len);

// Turns a read block into a write: id, command and payload size.
void seal(std::span<uint8_t> b, uint8_t id, uint8_t cmd, size_t config_len);

class Sinowealth {
public:
    // Finds a listed mouse by firmware version and reads its config
    // block once. Sends read commands only; never writes a block.
    static std::optional<std::pair<Sinowealth, hid_link::DeviceInfo>> open(const Pick& pick);

    Ident ident();
    // Read-only models (unknown config size) offer no DPI or rates.
    Ability ability();
    // `None` when the block cannot be read or does not validate.
    std::optional<Reading> read();
    // DPI of the active stage, read-modify-write.
    bool set_dpi(uint32_t dpi);
    // Report rate, read-modify-write.
    bool set_rate(uint32_t hz);

private:
    Sinowealth(hid_link::raw::Channel cmd, size_t cmd_len, hid_link::raw::Channel data, uint8_t id, const Model& model, std::string fw,
               Sensor sensor, std::optional<std::chrono::steady_clock::time_point> wrote)
        : cmd_(std::move(cmd)), cmd_len_(cmd_len), data_(std::move(data)), id_(id), model_(&model), fw_(std::move(fw)), sensor_(sensor),
          wrote_(wrote) {}

    static std::optional<std::pair<Sinowealth, hid_link::DeviceInfo>> probe(std::span<const hid_link::Interface> all, uint16_t vid,
                                                                           uint16_t pid);
    // Config command of the active profile.
    std::optional<uint8_t> config_cmd() const;
    // Reads and validates the active profile's block.
    std::optional<std::tuple<std::vector<uint8_t>, Config, uint8_t>> fetch();
    // Block for read-modify-write: two equal reads with an intact tail,
    // so a glitched read is never written back to flash.
    std::optional<std::tuple<std::vector<uint8_t>, Config, uint8_t>> fetch_stable();
    // Writes back a block `fetch_stable` returned (libratbag `write_configs`).
    bool store(std::vector<uint8_t> b, uint8_t cmd);

    hid_link::raw::Channel cmd_;
    size_t cmd_len_;
    hid_link::raw::Channel data_;
    uint8_t id_;
    // Rust `&'static Model`: a row of `MODELS`, never null.
    const Model* model_;
    std::string fw_;
    Sensor sensor_;
    std::optional<std::chrono::steady_clock::time_point> wrote_;
};

} // namespace drivers::sinowealth
