// CompX "report 8" mice configured by WebHID web apps: ATK, VXE, VGN and
// Lamzu Atlantis share one OEM protocol (as documented by OpenMouse).
// Output report 8 out, input report 8 back, on collection FF02:0002:
//
//    0    1     2       3..4       5     6..15   16
//    08 | cmd | status | addr (BE) | len | data | sum
//    sum = 0x55 - (bytes 0..=15), so the whole report sums to 0x55
//    cmd 08 read EEPROM, 07 write EEPROM, 04 battery, 10 CID/MID, 12 firmware
//
// EEPROM fields are `value, 0x55 - value` pairs: 0x00 report rate,
// 0x02 stage count, 0x04 active stage, 0x0C + 4n DPI stage n as
// `x, y, mode nibbles (y << 4 | x), check`. ATK receivers are shared
// between models, so the model (and with it the DPI encoding) comes from
// CID/MID. Writes happen only on model + transport pairs that OpenMouse
// verified on hardware; everything else is read-only.
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "drivers/drivers.hpp"
#include "hid_link.hpp"

namespace drivers::oemhid {

// ATK's own vendor id and CompX's shared ODM id (VXE, VGN, Lamzu).
// Defined in oemhid.cpp from the private `VID_ATK`, `VID_COMPX`.
extern const std::array<uint16_t, 2> VIDS;

// Private table rows, defined in oemhid.cpp: one mouse model, one USB
// transport (cable or receiver).
struct Spec;
struct Port;

class OemHid {
public:
    // Opens the FF02:0002 collection carrying report 8. Sends nothing.
    static std::optional<std::pair<OemHid, hid_link::DeviceInfo>> open(const Pick& pick);

    Ident ident();
    Ability ability();
    // `None` when the mouse does not answer (asleep or off).
    std::optional<Reading> read();
    // Rewrites the active stage; confirmed by reading it back.
    bool set_dpi(uint32_t dpi);
    // Nearest supported rate; confirmed by reading it back.
    bool set_rate(uint32_t hz);

private:
    OemHid(hid_link::raw::Channel ch, const Port& port, const Spec* spec, uint8_t tries)
        : ch_(std::move(ch)), port_(&port), spec_(spec), tries_(tries) {}

    // Sends a request; data of the first matching reply.
    std::optional<std::vector<uint8_t>> call(uint8_t cmd, uint16_t addr, uint8_t len, std::span<const uint8_t> data,
                                             std::span<const uint8_t> accept) const;
    std::optional<std::vector<uint8_t>> query(uint8_t cmd) const;
    // Some firmware answers a read with the write command id.
    std::optional<std::vector<uint8_t>> peek(uint16_t addr, uint8_t len) const;
    // Writes a field, then waits for the echo (or the settle time).
    bool poke(uint16_t addr, std::span<const uint8_t> data) const;
    // Model, from the port or (shared receivers) from CID/MID.
    const Spec* spec();
    // Model if writes to it over this transport were verified.
    const Spec* writable();
    uint32_t ceiling();
    std::vector<uint32_t> rates();
    // `[rate, stage count, active stage]` from the system row.
    std::optional<std::array<uint8_t, 3>> system() const;
    static uint16_t stage_addr(std::array<uint8_t, 3> sys);

    hid_link::raw::Channel ch_;
    // Rust `&'static Port`: a row of the static table, never null.
    const Port* port_;
    // Rust `Option<&'static Spec>`.
    const Spec* spec_;
    uint8_t tries_;
};

} // namespace drivers::oemhid
