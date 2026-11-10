// Corsair "Bragi" mice (experimental, untested on hardware). Protocol
// facts (constants only, own code) from:
// - ckb-next, src/daemon/bragi_proto.h, bragi_common.c, device_bragi.c,
//   dpi_bragi.c, usb.h (github.com/ckb-next/ckb-next, GPL-2.0)
// - OpenRGB, Controllers/CorsairPeripheralV2Controller
//   (gitlab.com/CalcProgrammer1/OpenRGB, GPL-2.0-or-later)
//
// Output report on the vendor collection (usage page FF42), padded to
// the report size; the reply is the next input report:
//
//   request:  00 | target | cmd | prop | 00 | value lo | value hi | 0…
//             id   08 = device on cable / dongle itself
//                  09 = mouse paired to the dongle
//   reply:    00 | ?      | cmd | status | value (u32 LE) …
//             id            echo  0 = ok, 1 invalid, 3 failed, 5 unsupported
//   e.g. get battery:  00 09 02 0F 00  →  00 09 02 00 52 03  = 850 ‰
//
// Older NXP-protocol mice are not supported: Dark Core RGB / RGB SE
// (non-Pro), M65 Pro / RGB Elite, Sabre, Nightsword, Ironclaw (wired),
// Harpoon (wired), Glaive, Scimitar (non-Bragi), Katar. Katar Elite and
// Sabre RGB Pro are left out: no source lists their PIDs.
//
// The mouse stays in hardware mode (ckb-next switches to software mode,
// which reroutes buttons; we never do). Some firmware may refuse a
// property there; the call then fails cleanly.
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <utility>

#include "drivers/drivers.hpp"
#include "hid_link.hpp"

namespace drivers::corsair {

inline constexpr uint16_t VID = 0x1B1C;

// Private types, defined in corsair.cpp: the model table row and the
// reply failure (a data-carrying enum: `struct Fail : std::variant<..>`).
struct Model;
struct Fail;

class Corsair {
public:
    // Opens the vendor collection of a known PID and confirms the
    // protocol with a read-only PID query before anything else. On a
    // shared receiver the paired device must report a known mouse PID.
    static std::optional<std::pair<Corsair, hid_link::DeviceInfo>> open(const Pick& pick);

    Ident ident();
    Ability ability();
    // `None` when the mouse does not answer (asleep or off).
    std::optional<Reading> read();
    // Same value on both axes, clamped to the model range.
    bool set_dpi(uint32_t dpi);
    bool set_rate(uint32_t hz);

private:
    Corsair(hid_link::raw::Channel ch, const Model& model, uint8_t to, size_t out_len, uint32_t max_rate)
        : ch_(std::move(ch)), model_(&model), to_(to), out_len_(out_len), max_rate_(max_rate) {}

    // PID property, retried while a wireless mouse wakes up.
    std::optional<uint32_t> hello() const;
    // Drops input reports that arrived since the last exchange.
    void drain() const;
    // One request and its reply; gives up after `REPLY_WAIT`.
    std::expected<uint32_t, Fail> call(uint8_t cmd, uint8_t prop, uint16_t value) const;
    std::optional<uint32_t> get(uint8_t prop) const;
    bool set(uint8_t prop, uint16_t value) const;

    hid_link::raw::Channel ch_;
    // Rust `&'static Model`: a row of the static table, never null.
    const Model* model_;
    uint8_t to_;
    size_t out_len_;
    uint32_t max_rate_;
};

} // namespace drivers::corsair
