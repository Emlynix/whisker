// Mouse service: owns the HID link on its own thread. Callers send
// commands and receive status events; they never touch HID directly.
//
//    UI/controller --Command--> [mouse thread] --> Lionel HidLink
//          ^                          |        \-> drivers::{Hidpp, Razer}
//          +-------Event (status)-----+
//
// Data-carrying enums are `struct E : std::variant<e::A, ..>` with the
// variant structs in namespace `e` (snake case); tuple fields are `_0`, `_1`.
#pragma once

#include <array>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <variant>
#include <vector>

#include "drivers/drivers.hpp"
#include "hid_link.hpp"
#include "protocol.hpp"
#include "util.hpp"

namespace mouse {

namespace target {
struct Lionel {
    bool operator==(const Lionel&) const = default;
};
struct Hidpp {
    bool operator==(const Hidpp&) const = default;
};
struct Razer {
    bool operator==(const Razer&) const = default;
};
// Eternico receiver, listen-only.
struct Eternico {
    bool operator==(const Eternico&) const = default;
};
struct Sinowealth {
    bool operator==(const Sinowealth&) const = default;
};
struct SteelSeries {
    bool operator==(const SteelSeries&) const = default;
};
struct OemHid {
    bool operator==(const OemHid&) const = default;
};
struct Asus {
    bool operator==(const Asus&) const = default;
};
struct Corsair {
    bool operator==(const Corsair&) const = default;
};
struct Roccat {
    bool operator==(const Roccat&) const = default;
};
// Bluetooth LE mouse without a driver: battery from Windows only.
struct Bluetooth {
    std::string _0;
    bool operator==(const Bluetooth&) const = default;
};
// Mouse without a driver: statistics only.
struct Nothing {
    bool operator==(const Nothing&) const = default;
};
} // namespace target

// Which driver talks to the mouse.
struct Target : std::variant<target::Lionel, target::Hidpp, target::Razer, target::Eternico, target::Sinowealth, target::SteelSeries,
                             target::OemHid, target::Asus, target::Corsair, target::Roccat, target::Bluetooth, target::Nothing> {
    using variant::variant;
    bool operator==(const Target&) const = default;
};

namespace command {
struct SetDpi {
    protocol::DpiConfig _0;
};
struct SetPolling {
    protocol::PollingRate _0;
};
struct SetLighting {
    protocol::Lighting _0;
};
struct SetDpiColors {
    std::array<uint32_t, protocol::DPI_COLOR_SLOTS> _0;
};
struct SetDebounce {
    uint8_t _0;
};
struct SetLod {
    protocol::Lod _0;
};
struct SetPower {
    protocol::Power _0;
};
// All button actions plus the macro list they may reference.
struct SetButtons {
    std::array<protocol::Action, protocol::BUTTON_COUNT> _0;
    std::vector<std::vector<protocol::MacroEvent>> _1;
};
// Switch driver (another mouse was chosen) and which devices it may open.
struct Target {
    mouse::Target _0;
    drivers::Pick _1;
};
// DPI / report rate for driver-based mice.
struct SetBasicDpi {
    uint32_t _0;
};
struct SetBasicRate {
    uint32_t _0;
};
// Window visibility drives how often status is polled.
struct Visible {
    bool _0;
};
struct RefreshNow {};
// Read-only probe of one device by each of these drivers (report wizard).
struct Probe {
    std::vector<mouse::Target> _0;
    drivers::Pick _1;
};
// Answers once every earlier command is done (before quitting).
// Rust `Sender<()>`: the channel is shared with the waiting caller.
struct Flush {
    std::shared_ptr<util::Channel<std::monostate>> _0;
};
} // namespace command

struct Command : std::variant<command::SetDpi, command::SetPolling, command::SetLighting, command::SetDpiColors, command::SetDebounce,
                              command::SetLod, command::SetPower, command::SetButtons, command::Target, command::SetBasicDpi,
                              command::SetBasicRate, command::Visible, command::RefreshNow, command::Probe, command::Flush> {
    using variant::variant;
};

namespace probed {
// Opened: identity, abilities and one status reading (if answered).
struct Driver {
    hid_link::DeviceInfo _0;
    drivers::Ident _1;
    drivers::Ability _2;
    std::optional<drivers::Reading> _3;
};
// Lionel family: the status reply, if one came.
struct Status {
    hid_link::DeviceInfo _0;
    std::optional<protocol::Status> _1;
};
// The driver did not accept the device.
struct Refused {};
} // namespace probed

struct Probed : std::variant<probed::Driver, probed::Status, probed::Refused> {
    using variant::variant;
};

// What one driver learned in a read-only probe.
struct Probe {
    Target target;
    Probed got;
    // More the driver read for the bug report, one line each (HID++:
    // feature table, onboard mode).
    std::vector<std::string> notes;
};

namespace event {
// The configuration interface was (re)opened: identity of the device.
struct Device {
    hid_link::DeviceInfo _0;
};
struct Status {
    protocol::Status _0;
};
// Driver-based mouse opened: identity and abilities.
struct Ident {
    drivers::Ident _0;
    drivers::Ability _1;
};
// Status of a driver-based mouse.
struct Basic {
    drivers::Reading _0;
};
// Dongle present but mouse asleep or off.
struct Offline {};
// No receiver or cable found.
struct Absent {};
// Results of `Command::Probe` for that pick, one per driver.
struct Probe {
    drivers::Pick _0;
    std::vector<mouse::Probe> _1;
};
} // namespace event

struct Event : std::variant<event::Device, event::Status, event::Ident, event::Basic, event::Offline, event::Absent, event::Probe> {
    using variant::variant;
};

class MouseService {
public:
    // Spawns the "mouse" thread; `on_event` runs on it
    // (Rust `impl Fn(Event) + Send + 'static`).
    static MouseService start(Target target, drivers::Pick pick, std::function<void(Event)> on_event);

    MouseService(MouseService&&) = default;
    // Stops this service's worker first (as the destructor does).
    MouseService& operator=(MouseService&& o) noexcept;
    // Rust drop of the `Sender`: the worker sees `Disconnected` and ends.
    // Here: closes the channel and joins the worker. Tolerates a
    // moved-from (null) `tx_`.
    ~MouseService();

    void send(Command cmd) const;

    // Waits up to `limit` until the commands sent so far are carried out,
    // e.g. settings put back just before the app quits.
    void flush(std::chrono::milliseconds limit) const;

private:
    MouseService(std::shared_ptr<util::Channel<Command>> tx, std::thread worker) : tx_(std::move(tx)), worker_(std::move(worker)) {}

    // Closes the channel and joins the worker.
    void stop();

    // Rust `Sender<Command>`; the worker thread holds the other end.
    std::shared_ptr<util::Channel<Command>> tx_;
    // Rust detaches it; joined here so no worker outlives the service.
    std::thread worker_;
};

} // namespace mouse
