// Roccat Kone mice (experimental, never run on hardware). Feature-report
// protocol shared by the Kone+ generation, read-modify-write of the
// active profile's settings block.
//
// Sources (facts and constants only, no code copied):
// - libratbag `src/driver-roccat.c`, `driver-roccat-kone-pure.c`,
//   `driver-roccat-kone-emp.c`, `data/devices/roccat-*.device` (MIT).
// - Linux `drivers/hid/hid-roccat-common.c`, `hid-roccat-koneplus.h`
//   (v3.6 struct layout), `hid-roccat-konepure.c`, `hid-ids.h` (GPL-2.0).
// - roccat-tools (tux-rampage/roccat-tools mirror): `koneplus.h`,
//   `konepure.h`, `konextd_rmp_conversions.c`, `roccat_control.c`
//   (GPL-2.0+).
//
//    report 04 control (3 B)   SET 04 pp 80   select settings of profile pp
//                              GET 04 -> 04 ss ..  ss: 1 ok, 3 busy, else error
//    report 05 profile (3 B)   GET 05 -> 05 03 pp  active profile 0..4
//    report 06 settings        GET 06 -> block, SET 06 <- block, then GET 04
//    report 09 info    (6 B)   GET 09 -> 09 06 fw  firmware 123 -> "1.23"
//
//    settings block, LL = block size, CC = 16-bit LE sum of bytes 0..LL-2
//    Kone+/XTD/Pure: 06 LL pp .. .. .. mask x0..x4 stage y0..y4 .. rate .. CC
//    Kone EMP:       06 LL pp .. .. .. mask x0..x4 y0..y4 stage rate .. CC
//
// Not supported (other layouts, or not documented well enough): Kone
// (2CED, older protocol), Kone Pure Optical (2DB4), Kone Pure Military,
// Kone AIMO, Kova/Kova+, Kain, Burst, Tyon, Savu, Lua, Pyra.
//
// Fields marked "private in Rust" are public here so roccat.cpp can build
// the constant tables as aggregates; only roccat.cpp touches them.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "drivers/drivers.hpp"
#include "hid_link.hpp"

namespace drivers::roccat {

inline constexpr uint16_t VID = 0x1E7D;

// Private in Rust; here because `control_frame` returns an array of this size.
inline constexpr size_t CONTROL_LEN = 3;

// Control report status (kernel `ROCCAT_COMMON_CONTROL_STATUS_*`).
enum class Status {
    Critical,
    Ok,
    Invalid,
    Busy,
    CriticalNew,
};

// Private enums, defined in roccat.cpp with these underlying types:
// byte order of the stage table, and whether settings may be written back.
enum class Layout : uint8_t;
enum class Access : uint8_t;

// DPI = raw * unit + base, writable in `step`s between `min` and `max`.
// (Private `valid` lives in roccat.cpp as a free function.)
struct Scale {
    // private in Rust
    uint32_t unit = 0;
    uint32_t base = 0;
    uint32_t min_ = 0;
    uint32_t max_ = 0;
    uint32_t step = 0;

    bool operator==(const Scale&) const = default;

    // Raw stage value to DPI, e.g. XTD 16 -> 800.
    uint32_t dpi(uint8_t raw) const;
    // DPI to raw value: clamped, rounded down to the step.
    uint8_t raw(uint32_t dpi) const;
};

struct Model {
    uint16_t pid = 0;
    std::string_view name;
    // private in Rust:
    // Settings block size with id and checksum (also byte 1 of the block).
    size_t len = 0;
    Layout layout;
    Scale scale;
    Access access;
};

// Defined in roccat.cpp (Rust `pub const MODELS: &[Model]`).
extern const std::span<const Model> MODELS;

// The values of a validated settings block.
struct Settings {
    // private in Rust: active DPI stage, 0..4.
    size_t stage = 0;
    uint32_t dpi = 0;
    uint32_t rate_hz = 0;

    bool operator==(const Settings&) const = default;
};

// 16-bit byte sum of everything before the checksum.
uint16_t checksum(std::span<const uint8_t> b);

// True when the trailing little-endian checksum matches.
bool sum_ok(std::span<const uint8_t> b);

// Writes the checksum into the last two bytes.
void seal(std::span<uint8_t> b);

// `04 pp rr`: select what the next settings read returns.
std::array<uint8_t, CONTROL_LEN> control_frame(uint8_t profile, uint8_t request);

// Status of a `GET 04` reply.
std::optional<Status> parse_status(std::span<const uint8_t> r);

// Active profile from `05 03 pp`.
std::optional<uint8_t> parse_profile(std::span<const uint8_t> r);

// Firmware from `09 06 fw ..`, e.g. 123 -> "1.23".
std::optional<std::string> parse_fw(std::span<const uint8_t> r);

class Roccat {
public:
    // Finds a listed PID and the collection that answers the control and
    // profile reports and returns a valid settings block. The only write
    // before that is the settings select (`04 pp 80`).
    static std::optional<std::pair<Roccat, hid_link::DeviceInfo>> open(const Pick& pick);

    Ident ident();
    // Read-only models offer no DPI or rates.
    Ability ability();
    // DPI of the active stage and report rate; `None` when the block
    // cannot be read or does not validate.
    std::optional<Reading> read();
    // DPI of the active stage, read-modify-write.
    bool set_dpi(uint32_t dpi);
    // Report rate (nearest supported), read-modify-write.
    bool set_rate(uint32_t hz);

private:
    Roccat(hid_link::raw::Channel ch, size_t feat_len, const Model& model, std::string fw)
        : ch_(std::move(ch)), feat_len_(feat_len), model_(&model), fw_(std::move(fw)) {}

    // Read-only checks first, then one validated settings read.
    bool probe() const;
    // Feature report `id`, first `len` bytes, id byte checked.
    std::optional<std::vector<uint8_t>> get(uint8_t id, size_t len) const;
    // Sends `frame` zero-padded to the collection's feature length.
    bool set(std::span<const uint8_t> frame) const;
    // Polls the control report until OK; any error status or the time
    // limit fails.
    bool wait_ready() const;
    // Selects and reads the active profile's settings.
    std::optional<std::pair<std::vector<uint8_t>, Settings>> fetch() const;
    // Two equal validated reads, so a glitched block is never written.
    std::optional<std::pair<std::vector<uint8_t>, Settings>> fetch_stable() const;
    // Writes a sealed block, waits for the mouse and reads it back.
    bool store(std::span<const uint8_t> b) const;

    hid_link::raw::Channel ch_;
    // Collection feature length; Windows wants buffers this long.
    size_t feat_len_;
    // Rust `&'static Model`: a row of `MODELS`, never null.
    const Model* model_;
    std::string fw_;
};

} // namespace drivers::roccat
