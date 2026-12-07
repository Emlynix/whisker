// Mouse service: owns the HID link on its own thread. Callers send
// commands and receive status events; they never touch HID directly.
//
//    UI/controller --Command--> [mouse thread] --> Lionel HidLink
//          ^                          |        \-> drivers::{Hidpp, Razer}
//          +-------Event (status)-----+
#include "mouse.hpp"

#include <cstdio>
#include <string>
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
#include "log.hpp"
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
using Hidpp = drivers::hidpp::Hidpp<>;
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

// Diagnostic lines for a bug report; read requests only.
std::vector<std::string> details(Driver& d) {
    if (auto* h = std::get_if<Hidpp>(&d)) {
        return h->details();
    }
    return {};
}

// Who sets DPI and rate, where the mouse can tell; for the log.
std::optional<std::string> mode_note(Driver& d) {
    if (auto* h = std::get_if<Hidpp>(&d)) {
        return h->onboard_note();
    }
    return std::nullopt;
}

std::optional<Reading> read(Driver& d) {
    return std::visit([](auto& x) { return x.read(); }, d);
}

bool set_dpi(Driver& d, uint32_t dpi) {
    return std::visit(
        [&](auto& x) {
            // Listen-only.
            if constexpr (std::is_same_v<std::decay_t<decltype(x)>, Eternico>) {
                return false;
            } else {
                return x.set_dpi(dpi);
            }
        },
        d);
}

bool set_rate(Driver& d, uint32_t hz) {
    return std::visit(
        [&](auto& x) {
            if constexpr (std::is_same_v<std::decay_t<decltype(x)>, Eternico>) {
                return false;
            } else {
                return x.set_rate(hz);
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
            if (const auto note = mode_note(d)) {
                log_::log("mouse: %s", note->c_str());
            }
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
            out.push_back(Probe{t, probe_lionel(pick), {}});
            continue;
        }

        auto opened = open_driver(t, pick);
        if (!opened) {
            out.push_back(Probe{t, probed::Refused{}, {}});
            continue;
        }
        auto& [d, info] = *opened;
        auto [ident, ability] = describe(d);
        std::vector<std::string> notes = details(d);
        auto reading = read(d);
        out.push_back(Probe{t, probed::Driver{info, std::move(ident), std::move(ability), reading}, std::move(notes)});
    }
    return out;
}

// Driver name for the log; a Bluetooth address stays out of it.
std::string target_name(const Target& t) {
    return std::visit(util::overloaded{
                          [](const target::Lionel&) { return "Lionel"; },
                          [](const target::Hidpp&) { return "Hidpp"; },
                          [](const target::Razer&) { return "Razer"; },
                          [](const target::Eternico&) { return "Eternico"; },
                          [](const target::Sinowealth&) { return "Sinowealth"; },
                          [](const target::SteelSeries&) { return "SteelSeries"; },
                          [](const target::OemHid&) { return "OemHid"; },
                          [](const target::Asus&) { return "Asus"; },
                          [](const target::Corsair&) { return "Corsair"; },
                          [](const target::Roccat&) { return "Roccat"; },
                          [](const target::Bluetooth&) { return "Bluetooth"; },
                          [](const target::Nothing&) { return "Nothing"; },
                      },
                      static_cast<const Target::variant&>(t));
}

// Where the mouse is, as the log tells it.
const char* link_state(const Event& ev) {
    return std::visit(util::overloaded{
                          [](const event::Status&) -> const char* { return "online"; },
                          [](const event::Basic&) -> const char* { return "online"; },
                          [](const event::Offline&) -> const char* { return "asleep or off"; },
                          [](const event::Absent&) -> const char* { return "not found"; },
                          [](const auto&) -> const char* { return nullptr; },
                      },
                      static_cast<const Event::variant&>(ev));
}

// Rust `{:?}` of the values the log shows: `Some(800)`, `None`, `[125, 1000]`.
template <class N>
std::string debug(const std::optional<N>& v) {
    return v ? "Some(" + std::to_string(*v) + ")" : "None";
}

std::string debug(std::span<const uint32_t> v) {
    std::string out = "[";
    for (size_t i = 0; i < v.size(); i++) {
        out += (i == 0 ? "" : ", ") + std::to_string(v[i]);
    }
    return out + "]";
}

std::string debug(const std::optional<drivers::DpiRange>& r) {
    if (!r) {
        return "None";
    }
    if (const auto* s = std::get_if<drivers::dpi_range::Steps>(&*r)) {
        return util::format("Some(Steps { min: %u, max: %u, step: %u })", s->min_, s->max_, s->step);
    }
    if (const auto* l = std::get_if<drivers::dpi_range::List>(&*r)) {
        return "Some(List(" + debug(l->_0) + "))";
    }
    return "None";
}

// DPI, report rate and DPI stage as last read from the mouse.
using Readback = std::tuple<std::optional<uint32_t>, std::optional<uint32_t>, std::optional<uint8_t>>;

// What the log said last, so only changes are written.
struct LogState {
    std::string_view link;
    std::optional<Readback> reading;
};

// Logs what the driver found: the device, its identity, and the link
// state when it changes (not every poll). Never the serial number, nor
// the OS's product string (over Bluetooth it is a name the owner chose);
// the model name comes from the firmware.
void log_event(const Event& ev, LogState& state) {
    if (const auto* d = std::get_if<event::Device>(&ev)) {
        log_::log("mouse: device %04X:%04X", d->_0.vid, d->_0.pid);
    } else if (const auto* id = std::get_if<event::Ident>(&ev)) {
        const Ident& i = id->_0;
        const Ability& a = id->_1;
        const std::string model = log_::name(i.name);
        const std::string firmware = log_::name(i.firmware);
        log_::log("mouse: \"%s\", firmware \"%s\", %s; dpi %s, rates %s, battery %s", model.c_str(), firmware.c_str(), i.protocol.c_str(),
                  debug(a.dpi).c_str(), debug(a.rates).c_str(), a.battery ? "true" : "false");
    }

    // What the mouse says after a setting was sent: the proof it took it.
    if (const auto* b = std::get_if<event::Basic>(&ev)) {
        const Reading& r = b->_0;
        const std::optional<Readback> now = Readback{r.dpi, r.rate_hz, r.stage};
        if (std::exchange(state.reading, now) != now) {
            log_::log("mouse: reads dpi %s, rate %s Hz, stage %s", debug(r.dpi).c_str(), debug(r.rate_hz).c_str(), debug(r.stage).c_str());
        }
    }
    const char* now = link_state(ev);
    if (now == nullptr) {
        return;
    }
    if (std::exchange(state.link, now) != now) {
        log_::log("mouse: %s", now);
    }
}

void run(Target target, Pick pick, const std::shared_ptr<Rx>& rx, const OnEvent& on_event_) {
    log_::log("mouse: driver %s", target_name(target).c_str());
    LogState state;
    const OnEvent on_event = [&](Event ev) {
        log_event(ev, state);
        on_event_(std::move(ev));
    };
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
                           log_::log("mouse: driver %s", target_name(c._0).c_str());
                           state.link = "";
                           state.reading.reset();
                           w.target = std::move(c._0);
                           w.pick = std::move(c._1);
                           w.driver.reset();
                           w.verified = false;
                           w.reported.reset();
                       },
                       [&](command::SetBasicDpi& c) {
                           if (w.driver) {
                               const bool ok = set_dpi(*w.driver, c._0);
                               log_::log("mouse: set dpi %u: %s", c._0, ok ? "accepted" : "refused");
                           }
                       },
                       [&](command::SetBasicRate& c) {
                           if (w.driver) {
                               const bool ok = set_rate(*w.driver, c._0);
                               log_::log("mouse: set rate %u Hz: %s", c._0, ok ? "accepted" : "refused");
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

#ifdef WHISKER_TESTS
#include <atomic>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>

#include "test.hpp"

// Hardware probe of a connected Logitech mouse (read requests only):
// `whisker_tests --no-skip --test-case=print_hidpp_probe*`.
TEST_CASE("print_hidpp_probe" * doctest::skip()) {
    for (const mouse::Probe& p : mouse::probe({mouse::target::Hidpp{}}, drivers::Pick{})) {
        std::printf("%s\n", std::holds_alternative<mouse::probed::Refused>(p.got) ? "Refused" : "found");
        for (const std::string& n : p.notes) {
            std::printf("  %s\n", n.c_str());
        }
    }
}

// Stress: the UI thread and helper threads send while the worker runs,
// then the service is dropped with commands still queued. Run under
// TSan/ASan (presets asan, tsan); no device is opened (`Nothing`).
TEST_CASE("service_survives_senders_and_a_drop_mid_queue") {
    constexpr int SENDERS = 4;
    constexpr int ROUNDS = 200;
    auto probes = std::make_shared<std::atomic<int>>(0);
    {
        const mouse::MouseService service = mouse::MouseService::start(mouse::target::Nothing{}, drivers::Pick{}, [probes](mouse::Event ev) {
            if (std::holds_alternative<mouse::event::Probe>(ev)) {
                probes->fetch_add(1);
            }
        });
        std::vector<std::thread> senders;
        for (int s = 0; s < SENDERS; s++) {
            senders.emplace_back([&service] {
                for (int i = 0; i < ROUNDS; i++) {
                    service.send(mouse::command::Probe{{}, drivers::Pick{}});
                    service.send(mouse::command::Target{mouse::target::Nothing{}, drivers::Pick{}});
                    service.send(mouse::command::Visible{i % 2 == 0});
                }
            });
        }
        service.flush(std::chrono::milliseconds(1));
        for (std::thread& t : senders) {
            t.join();
        }
        service.flush(std::chrono::seconds(10));
        CHECK_EQ(probes->load(), SENDERS * ROUNDS);
        // Dropped with more queued: the worker drains, then ends.
        service.send(mouse::command::Probe{{}, drivers::Pick{}});
    }
    CHECK_EQ(probes->load(), SENDERS * ROUNDS + 1);
}

// The last owner drops the service from inside its own event callback
// (on the worker thread): the worker must not join itself.
TEST_CASE("service_dropped_from_its_own_callback") {
    struct Shared {
        std::mutex m;
        std::optional<mouse::MouseService> service;
        util::Channel<std::monostate> dropped;
    };
    auto shared = std::make_shared<Shared>();
    // Held until the service is stored, so the callback finds it.
    shared->m.lock();
    shared->service =mouse::MouseService::start(mouse::target::Nothing{}, drivers::Pick{}, [shared](mouse::Event ev) {
        if (!std::holds_alternative<mouse::event::Probe>(ev)) {
            return;
        }
        std::optional<mouse::MouseService> last;
        {
            std::lock_guard lock(shared->m);
            last = std::move(shared->service);
            shared->service.reset();
        }
        last.reset();
        shared->dropped.send(std::monostate{});
    });
    shared->service->send(mouse::command::Probe{{}, drivers::Pick{}});
    shared->m.unlock();
    CHECK(shared->dropped.recv_timeout(std::chrono::seconds(10)).has_value());
}
#endif
