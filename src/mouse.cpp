// Mouse service: owns the HID link on its own thread. Callers send
// commands and receive status events; they never touch HID directly.
//
//    UI/controller --Command--> [mouse thread] --> Lionel HidLink
//          ^                          |        \-> drivers::{Hidpp, Razer}
//          +-------Event (status)-----+
#include "mouse.hpp"

#include <type_traits>
#include <utility>

#include "drivers/asus.hpp"
#include "drivers/corsair.hpp"
#include "drivers/eternico.hpp"
#include "drivers/hidpp.hpp"
#include "drivers/oemhid.hpp"
#include "drivers/razer.hpp"
#include "drivers/roccat.hpp"
#include "drivers/sinowealth.hpp"
#include "drivers/steelseries.hpp"
#include "platform/platform.hpp"

namespace mouse {

namespace {

using drivers::Ability;
using drivers::Ident;
using drivers::Pick;
using drivers::Reading;
using drivers::asus::Asus;
using drivers::corsair::Corsair;
using drivers::eternico::Eternico;
using drivers::hidpp::Hidpp;
using drivers::oemhid::OemHid;
using drivers::razer::Razer;
using drivers::roccat::Roccat;
using drivers::sinowealth::Sinowealth;
using drivers::steelseries::SteelSeries;
using hid_link::DeviceInfo;
using hid_link::HidLink;
using Rx = util::Channel<Command>;
using OnEvent = std::function<void(Event)>;

// Gap between consecutive writes; vendor app waits 60 ms.
constexpr std::chrono::milliseconds WRITE_GAP{60};
// Firmware may drop a rate change sent too soon after another; resend once.
constexpr std::chrono::milliseconds POLLING_RESEND{500};
constexpr std::chrono::milliseconds POLL_VISIBLE{2000};
constexpr std::chrono::milliseconds POLL_HIDDEN{60000};
// Unanswered polls before a driver's channel is reopened.
constexpr uint8_t MAX_MISSES = 3;

// Opened driver for a non-Lionel mouse.
using Driver = std::variant<Hidpp, Razer, Eternico, Sinowealth, SteelSeries, OemHid, Asus, Corsair, Roccat>;

// `D::open` wrapped into a `Driver`.
template <class D>
std::optional<std::pair<Driver, DeviceInfo>> open_as(const Pick& pick) {
    auto o = D::open(pick);
    if (!o) {
        return std::nullopt;
    }
    return std::pair<Driver, DeviceInfo>{Driver(std::in_place_type<D>, std::move(o->first)), std::move(o->second)};
}

// `Driver::open`: opens the driver of `t` on a device `pick` allows.
std::optional<std::pair<Driver, DeviceInfo>> open_driver(const Target& t, const Pick& pick) {
    return std::visit(util::overloaded{
                          [&](const target::Hidpp&) { return open_as<Hidpp>(pick); },
                          [&](const target::Razer&) { return open_as<Razer>(pick); },
                          [&](const target::Eternico&) { return open_as<Eternico>(pick); },
                          [&](const target::Sinowealth&) { return open_as<Sinowealth>(pick); },
                          [&](const target::SteelSeries&) { return open_as<SteelSeries>(pick); },
                          [&](const target::OemHid&) { return open_as<OemHid>(pick); },
                          [&](const target::Roccat&) { return open_as<Roccat>(pick); },
                          [&](const target::Corsair&) { return open_as<Corsair>(pick); },
                          [&](const target::Asus&) { return open_as<Asus>(pick); },
                          [](const auto&) { return std::optional<std::pair<Driver, DeviceInfo>>{}; },
                      },
                      static_cast<const Target::variant&>(t));
}

std::pair<Ident, Ability> describe(Driver& d) {
    return std::visit(
        [](auto& x) {
            Ident ident = x.ident();
            return std::pair{std::move(ident), x.ability()};
        },
        d);
}

std::optional<Reading> read(Driver& d) {
    return std::visit([](auto& x) { return x.read(); }, d);
}

void set_dpi(Driver& d, uint32_t dpi) {
    std::visit(
        [&](auto& x) {
            // Listen-only.
            if constexpr (!std::is_same_v<std::decay_t<decltype(x)>, Eternico>) {
                x.set_dpi(dpi);
            }
        },
        d);
}

void set_rate(Driver& d, uint32_t hz) {
    std::visit(
        [&](auto& x) {
            if constexpr (!std::is_same_v<std::decay_t<decltype(x)>, Eternico>) {
                x.set_rate(hz);
            }
        },
        d);
}

// Targets served by a `Driver`.
bool has_driver(const Target& t) {
    return !(std::holds_alternative<target::Lionel>(t) || std::holds_alternative<target::Bluetooth>(t) ||
             std::holds_alternative<target::Nothing>(t));
}

struct Worker {
    std::optional<HidLink> link;
    uint8_t seq = 0;
    // A status reply with the Lionel signature was seen on this link.
    // Writes are refused until then, so look-alike devices are never configured.
    bool verified = false;
    // Last identity reported, so `Device` is sent only on change.
    std::optional<DeviceInfo> reported;
    Target target;
    Pick pick;
    std::optional<Driver> driver;
    uint8_t misses = 0;

    uint8_t next_seq() {
        const uint8_t s = seq;
        seq = util::wrapping_add<uint8_t>(seq, 1);
        return s;
    }

    void write(const std::array<uint8_t, protocol::REPORT_LEN>& frame) {
        if (!verified) {
            return;
        }
        if (link) {
            link->send(frame);
        }
        std::this_thread::sleep_for(WRITE_GAP);
    }

    Event poll() {
        const uint8_t s = next_seq();
        if (!link) {
            return event::Absent{};
        }

        if (!link->is_present()) {
            verified = false;
            return event::Absent{};
        }

        const auto reply = link->query(protocol::status_request(s));
        const auto status = reply ? protocol::parse_status(*reply) : std::nullopt;
        if (!status) {
            return event::Offline{};
        }
        verified = true;
        return event::Status{*status};
    }

    // Poll of a driver-based mouse; opens the driver first if needed.
    void poll_driver(const OnEvent& on_event) {
        if (!driver) {
            auto opened = open_driver(target, pick);
            if (!opened) {
                on_event(event::Absent{});
                return;
            }
            auto& [d, info] = *opened;
            on_event(event::Device{info});
            auto [ident, ability] = describe(d);
            on_event(event::Ident{std::move(ident), std::move(ability)});
            driver = std::move(d);
            misses = 0;
        }

        const auto r = read(*driver);
        if (r) {
            misses = 0;
            on_event(event::Basic{*r});
            return;
        }

        // Asleep, or unplugged: reopen after a few misses.
        misses += 1;
        if (misses >= MAX_MISSES) {
            driver.reset();
        }
        on_event(event::Offline{});
    }

    void poll_lionel(const OnEvent& on_event) {
        Event status = poll();
        std::optional<DeviceInfo> info;
        if (link && link->info() != nullptr) {
            info = *link->info();
        }
        if (info && info != reported) {
            reported = info;
            on_event(event::Device{*info});
        }
        on_event(std::move(status));
    }
};

// Lionel family: one status request on the vendor's config collection.
Probed probe_lionel(const Pick& pick) {
    HidLink link = HidLink::new_();
    if (!link.is_present() || link.info() == nullptr) {
        return probed::Refused{};
    }
    const DeviceInfo info = *link.info();
    if (!pick.allows(info.vid, info.pid)) {
        return probed::Refused{};
    }
    const auto reply = link.query(protocol::status_request(0));
    const auto status = reply ? protocol::parse_status(*reply) : std::nullopt;
    return probed::Status{info, status};
}

// Opens the device with each driver on its own channel, reads identity
// and one status, closes it again. Only the drivers' identify and read
// requests are sent, never a setting.
std::vector<Probe> probe(const std::vector<Target>& targets, const Pick& pick) {
    std::vector<Probe> out;
    for (const Target& t : targets) {
        if (std::holds_alternative<target::Lionel>(t)) {
            out.push_back(Probe{t, probe_lionel(pick)});
            continue;
        }

        auto opened = open_driver(t, pick);
        if (!opened) {
            out.push_back(Probe{t, probed::Refused{}});
            continue;
        }
        auto& [d, info] = *opened;
        auto [ident, ability] = describe(d);
        auto reading = read(d);
        out.push_back(Probe{t, probed::Driver{info, std::move(ident), std::move(ability), reading}});
    }
    return out;
}

void run(Target target, Pick pick, const std::shared_ptr<Rx>& rx, const OnEvent& on_event) {
    Worker w{HidLink::new_(), 0, false, std::nullopt, std::move(target), std::move(pick), std::nullopt, 0};
    std::chrono::milliseconds period = POLL_VISIBLE;

    while (true) {
        if (std::holds_alternative<target::Lionel>(w.target)) {
            w.poll_lionel(on_event);
        } else if (has_driver(w.target)) {
            w.poll_driver(on_event);
        } else if (const auto* bt = std::get_if<target::Bluetooth>(&w.target)) {
            const auto pct = platform::bluetooth::battery(bt->_0);
            if (pct) {
                Reading r;
                r.battery = pct;
                on_event(event::Basic{r});
            } else {
                on_event(event::Absent{});
            }
        }

        // Wait for a command or the next poll tick.
        auto got = rx->recv_timeout(period);
        if (!got) {
            if (got.error() == util::RecvError::Timeout) {
                continue;
            }
            return;
        }

        std::visit(util::overloaded{
                       [&](command::SetDpi& c) { w.write(protocol::dpi_frame(c._0, w.next_seq())); },
                       [&](command::SetPolling& c) {
                           w.write(protocol::polling_frame(c._0, w.next_seq()));
                           std::this_thread::sleep_for(POLLING_RESEND);
                           w.write(protocol::polling_frame(c._0, w.next_seq()));
                       },
                       [&](command::SetLighting& c) { w.write(protocol::lighting_frame(c._0, w.next_seq())); },
                       [&](command::SetDpiColors& c) { w.write(protocol::dpi_colors_frame(c._0, w.next_seq())); },
                       [&](command::SetDebounce& c) { w.write(protocol::debounce_frame(c._0, w.next_seq())); },
                       [&](command::SetLod& c) { w.write(protocol::lod_frame(c._0, w.next_seq())); },
                       [&](command::SetPower& c) { w.write(protocol::power_frame(c._0, w.next_seq())); },
                       [&](command::SetButtons& c) {
                           const auto frames = protocol::button_frames(c._0, c._1, [&] { return w.next_seq(); });
                           for (const auto& f : frames) {
                               w.write(f);
                           }
                       },
                       [&](command::Target& c) {
                           w.target = std::move(c._0);
                           w.pick = std::move(c._1);
                           w.driver.reset();
                           w.verified = false;
                           w.reported.reset();
                       },
                       [&](command::SetBasicDpi& c) {
                           if (w.driver) {
                               set_dpi(*w.driver, c._0);
                           }
                       },
                       [&](command::SetBasicRate& c) {
                           if (w.driver) {
                               set_rate(*w.driver, c._0);
                           }
                       },
                       [&](command::Visible& c) { period = c._0 ? POLL_VISIBLE : POLL_HIDDEN; },
                       [](command::RefreshNow&) {},
                       [&](command::Probe& c) {
                           auto found = probe(c._0, c._1);
                           on_event(event::Probe{std::move(c._1), std::move(found)});
                       },
                       [](command::Flush& c) {
                           if (c._0) {
                               c._0->send(std::monostate{});
                           }
                       },
                   },
                   static_cast<Command::variant&>(*got));
    }
}

} // namespace

MouseService MouseService::start(Target target, drivers::Pick pick, std::function<void(Event)> on_event) {
    auto tx = std::make_shared<Rx>();
    std::thread worker([target = std::move(target), pick = std::move(pick), rx = tx, on_event = std::move(on_event)]() mutable {
        run(std::move(target), std::move(pick), rx, on_event);
    });
    return MouseService(std::move(tx), std::move(worker));
}

void MouseService::stop() {
    if (tx_) {
        tx_->close();
    }
    if (!worker_.joinable()) {
        return;
    }
    // Dropped from inside an event callback: the worker ends on its own.
    if (worker_.get_id() == std::this_thread::get_id()) {
        worker_.detach();
        return;
    }
    worker_.join();
}

MouseService& MouseService::operator=(MouseService&& o) noexcept {
    if (this == &o) {
        return *this;
    }
    stop();
    tx_ = std::move(o.tx_);
    worker_ = std::move(o.worker_);
    return *this;
}

MouseService::~MouseService() {
    stop();
}

void MouseService::send(Command cmd) const {
    if (tx_) {
        tx_->send(std::move(cmd));
    }
}

void MouseService::flush(std::chrono::milliseconds limit) const {
    auto done = std::make_shared<util::Channel<std::monostate>>();
    // Rust: a dead worker drops the answer sender at once, nothing to wait for.
    if (!tx_ || !tx_->send(command::Flush{done})) {
        return;
    }
    (void)done->recv_timeout(limit);
}

} // namespace mouse
