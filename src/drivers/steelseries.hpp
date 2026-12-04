// SteelSeries mice (experimental, untested on hardware). Protocol from
// rivalcfg (github.com/flozz/rivalcfg, WTFPL): plain output reports,
// report id 0, on one USB interface per model.
//
//   output report:  00 | command… | args… | zero padding to the report size
//   e.g. Rival 3 DPI 200 as the only preset:  00 | 0B 00 | 01 01 04
//                                                  cmd    count preset code
//   Aerox-style 2.4 GHz dongles: command[0] |= 0x40, each write is answered
//   by a 64-byte reply that is read and dropped.
//
// The mice are write-only: nothing reads DPI or report rate back, only
// battery (some models) and firmware (some models). Settings are saved to
// flash after each change, as `rivalcfg` does.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "drivers/drivers.hpp"
#include "hid_link.hpp"

namespace drivers::steelseries {

inline constexpr uint16_t VID = 0x1038;

// Private model table row; defined in steelseries.cpp.
struct Model;

class SteelSeries {
public:
    // Picks the first known model by PID and opens the collection on its
    // interface that takes output reports (vendor page first). Sends
    // nothing.
    static std::optional<std::pair<SteelSeries, hid_link::DeviceInfo>> open(const Pick& pick);

    Ident ident();
    Ability ability();
    // Battery only (DPI and rate cannot be read back). `None` when a
    // wireless mouse does not answer (asleep or off).
    std::optional<Reading> read();
    // Makes `dpi` (nearest supported) the only preset and saves it.
    bool set_dpi(uint32_t dpi);
    bool set_rate(uint32_t hz);

private:
    SteelSeries(hid_link::raw::Channel ch, const Model& model, size_t out_len) : ch_(std::move(ch)), model_(&model), out_len_(out_len) {}

    // Drops input reports that arrived since the last exchange.
    void drain() const;
    // Writes one command; dongles answer each with a reply we drop.
    bool send(std::vector<uint8_t> data) const;
    // Writes a query and returns the reply payload (at least `len` bytes).
    std::optional<std::vector<uint8_t>> query(std::span<const uint8_t> cmd, size_t len) const;
    // Persists the current settings.
    bool save() const;

    hid_link::raw::Channel ch_;
    // Rust `&'static Model`: a row of the static table, never null.
    const Model* model_;
    size_t out_len_;
};

} // namespace drivers::steelseries
