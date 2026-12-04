// Eternico AET-MS480B 2.4 GHz receiver (1D57:FA60). Listen-only: the
// receiver reports on its own, nothing is ever sent to it.
//
//   collection usage page 0x0A, input report 03 (5 bytes):
//     03 10 40 01 BB   every ~2 s while the mouse is on; BB = battery / 10
//     03 00 10 0N 00   DPI button pressed, N = stage 1..4
//
// Battery meaning is inferred: 09 matched 90 % read over Bluetooth.
#include "drivers/eternico.hpp"

#include <algorithm>
#include <chrono>

#include "util.hpp"

namespace drivers::eternico {

namespace {

using hid_link::raw::Channel;
using Clock = std::chrono::steady_clock;

constexpr uint8_t REPORT_ID = 0x03;
constexpr size_t REPORT_LEN = 5;
constexpr uint16_t STATUS_PAGE = 0x000A;
constexpr uint8_t KIND_HEARTBEAT = 0x10;
constexpr uint8_t KIND_STAGE = 0x00;
constexpr uint8_t HEARTBEAT_MARK = 0x40;
constexpr uint8_t TENTHS = 10;
// Heartbeats come every 2 s; a little more covers jitter.
constexpr std::chrono::milliseconds LISTEN{2600};
// Time to pick up reports already queued after the heartbeat.
constexpr std::chrono::milliseconds DRAIN{20};

} // namespace

std::optional<Report> parse(std::span<const uint8_t> r) {
    if (r.size() < REPORT_LEN || r[0] != REPORT_ID) {
        return std::nullopt;
    }
    if (r[1] == KIND_HEARTBEAT && r[2] == HEARTBEAT_MARK) {
        return report::Heartbeat{static_cast<uint8_t>(std::min(r[4], TENTHS) * TENTHS)};
    }
    if (r[1] == KIND_STAGE && r[3] >= 1 && r[3] <= STAGES) {
        return report::Stage{r[3]};
    }
    return std::nullopt;
}

std::optional<std::pair<Eternico, hid_link::DeviceInfo>> Eternico::open(const Pick& pick) {
    const auto all = pick.interfaces(VID);
    const auto iface = std::ranges::find_if(all, [](const hid_link::Interface& i) { return i.info.pid == PID && i.usage_page == STATUS_PAGE; });
    if (iface == all.end()) {
        return std::nullopt;
    }
    auto ch = Channel::open(iface->path);
    if (!ch) {
        return std::nullopt;
    }
    return std::pair{Eternico(std::move(*ch), std::nullopt), iface->info};
}

Ident Eternico::ident() {
    Ident id;
    id.protocol = "Eternico 2.4 GHz (listen-only)";
    return id;
}

Ability Eternico::ability() {
    Ability a;
    a.battery = true;
    a.stages = STAGES;
    return a;
}

std::optional<Reading> Eternico::read() {
    std::optional<uint8_t> battery;
    const auto deadline = Clock::now() + LISTEN;
    while (true) {
        // Until a heartbeat: wait up to the deadline; after it: only
        // drain what is already queued.
        std::chrono::milliseconds wait = DRAIN;
        if (!battery) {
            const auto now = Clock::now();
            if (now > deadline) {
                break;
            }
            wait = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
        }
        const auto r = ch_.read(REPORT_LEN, wait);
        if (!r) {
            break;
        }

        const auto rep = parse(*r);
        if (!rep) {
            continue;
        }
        if (const auto* h = std::get_if<report::Heartbeat>(&*rep)) {
            battery = h->_0;
        } else if (const auto* s = std::get_if<report::Stage>(&*rep)) {
            stage_ = s->_0;
        }
    }

    if (!battery) {
        return std::nullopt;
    }
    Reading out;
    out.battery = battery;
    out.stage = stage_;
    return out;
}

} // namespace drivers::eternico

#ifdef WHISKER_TESTS
#include "devices.hpp"
#include "test.hpp"

namespace {

using namespace drivers::eternico;

std::optional<Report> parse_of(std::initializer_list<uint8_t> r) {
    return parse(std::span<const uint8_t>(r.begin(), r.size()));
}

} // namespace

TEST_CASE("captured_reports") {
    CHECK(parse_of({0x03, 0x10, 0x40, 0x01, 0x09}) == std::optional<Report>(report::Heartbeat{90}));
    CHECK(parse_of({0x03, 0x10, 0x40, 0x01, 0x0A}) == std::optional<Report>(report::Heartbeat{100}));
    CHECK(parse_of({0x03, 0x00, 0x10, 0x03, 0x00}) == std::optional<Report>(report::Stage{3}));
    CHECK(parse_of({0x03, 0x10, 0x36, 0xFF, 0x48}) == std::nullopt);
    CHECK(parse_of({0x02, 0xE9, 0x00}) == std::nullopt);
}

TEST_CASE("catalogue_agrees") {
    const devices::Model* c = devices::listed_as(VID, PID, "AET-MS480B");
    CHECK(c != nullptr);
    if (c == nullptr) {
        return; // receiver not listed
    }
    CHECK_EQ(c->family, devices::Family::Eternico);
}
#endif
