// ASUS ROG / TUF mice (experimental, untested on hardware).
//
// Sources (facts and constants only, code written from scratch):
// - libratbag `src/asus.c`, `src/asus.h`, `src/driver-asus.c` and
//   `data/devices/asus-*.device` (github.com/libratbag/libratbag, MIT).
// - G-Helper `app/Peripherals/Mouse/AsusMouse.cs`
//   (github.com/seerge/g-helper, GPL-3.0): battery reply offsets only.
//
// One 64-byte output report (report id 0) on the vendor collection; the
// mouse answers each with a 64-byte input report echoing the command.
//
//   request:  00 | cmd0 cmd1 | params… | zero padding to 64 bytes
//   reply:       cmd0 cmd1 | data…              (FF AA = asleep / error)
//
//   12 00            profile:  [11] active DPI preset (1-based),
//                              [13..=15] firmware build, minor, major
//   12 04 00|02      settings: DPI codes LE at [4 + 2i] (or [4 + 4i] for
//                              the X/Y variant), rate index at [4 + 2n]
//   12 07            battery:  [4] percent, [9] charging
//   51 31 ii 00 vv…  set field ii: 0..n-1 = DPI preset, n = report rate
//   50 03            save to flash
//   DPI code = dpi / unit - 1   (unit 50, or 100 on "double DPI" models)
#pragma once

#include <array>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "drivers/drivers.hpp"
#include "hid_link.hpp"

namespace drivers::asus {

inline constexpr uint16_t VID = 0x0B05;

// Private types, defined in asus.cpp: the model table row, and why a
// reply was rejected (redeclare it there as `enum class Fault : uint8_t`).
struct Model;
enum class Fault : uint8_t;

class Asus {
public:
    // Opens the vendor collection (64-byte output report) of a known
    // model that also exposes a mouse collection, then checks that it
    // answers the profile query. Nothing is sent to unknown PIDs.
    static std::optional<std::pair<Asus, hid_link::DeviceInfo>> open(const Pick& pick);

    Ident ident();
    Ability ability();
    // DPI of the active preset, report rate and battery. `None` when the
    // mouse does not answer (asleep or off).
    std::optional<Reading> read();
    // Writes `dpi` (nearest supported) to the active preset and saves.
    bool set_dpi(uint32_t dpi);
    bool set_rate(uint32_t hz);

private:
    Asus(hid_link::raw::Channel ch, const Model& model) : ch_(std::move(ch)), model_(&model) {}

    // Drops input reports that arrived since the last exchange.
    void drain() const;
    // Sends one request and returns the reply payload echoing `cmd`.
    std::expected<std::vector<uint8_t>, Fault> query(std::array<uint8_t, 2> cmd, std::span<const uint8_t> params) const;
    std::expected<std::vector<uint8_t>, Fault> settings() const;
    bool save() const;

    hid_link::raw::Channel ch_;
    // Rust `&'static Model`: a row of the static table, never null.
    const Model* model_;
};

} // namespace drivers::asus
