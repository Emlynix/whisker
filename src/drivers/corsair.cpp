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
#include "drivers/corsair.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <variant>
#include <vector>

#include "util.hpp"

namespace drivers::corsair {

// Why a reply was not accepted.
namespace fail {
// Not an answer to this command (stale or notification).
struct Other {
    bool operator==(const Other&) const = default;
};
// Answer, but too short to hold the value.
struct Short {
    bool operator==(const Short&) const = default;
};
// Answer with an error status.
struct Status {
    uint8_t _0 = 0;
    bool operator==(const Status&) const = default;
};
} // namespace fail

struct Fail : std::variant<fail::Other, fail::Short, fail::Status> {
    using variant::variant;
    bool operator==(const Fail&) const = default;
};

namespace {

using hid_link::raw::Channel;
using hid_link::raw::Interface;
using std::chrono::milliseconds;
using Clock = std::chrono::steady_clock;

constexpr uint8_t REPORT_ID = 0x00;
constexpr uint16_t VENDOR_PAGE = 0xFF42;
// Report id, target, cmd, prop, pad, value lo, value hi.
constexpr size_t MIN_OUT_LEN = 7;
// Reply bytes before the value (after the report id).
constexpr size_t VALUE_AT = 3;
constexpr size_t VALUE_LEN = 4;
// Large enough for any input report (OpenRGB reads 1025).
constexpr size_t READ_LEN = 1025;
// OpenRGB waits 50 ms; the radio hop gets more.
constexpr milliseconds REPLY_WAIT{100};
constexpr milliseconds WRITE_WAIT{100};
constexpr milliseconds DRAIN_WAIT{3};
constexpr size_t DRAIN_MAX = 8;
// A sleeping mouse wakes up after a few tries (OpenRGB uses 8 × 120 ms).
constexpr size_t HELLO_TRIES = 3;
constexpr milliseconds HELLO_PAUSE{120};
constexpr std::string_view PROTOCOL = "Corsair Bragi (experimental)";

// Packet targets.
constexpr uint8_t TO_DEVICE = 0x08;
constexpr uint8_t TO_PAIRED = 0x09;

// Commands.
constexpr uint8_t CMD_SET = 0x01;
constexpr uint8_t CMD_GET = 0x02;

// Properties.
constexpr uint8_t PROP_RATE = 0x01;
constexpr uint8_t PROP_BATTERY = 0x0F;
constexpr uint8_t PROP_BATT_STATE = 0x10;
constexpr uint8_t PROP_PID = 0x12;
constexpr uint8_t PROP_APP_VER = 0x13;
constexpr uint8_t PROP_DPI_X = 0x21;
constexpr uint8_t PROP_DPI_Y = 0x22;
// Untested in ckb-next (seen in iCUE logs only).
constexpr uint8_t PROP_MAX_RATE = 0x96;

constexpr uint8_t STATUS_OK = 0x00;
// Battery level is in per mille.
constexpr uint32_t BATTERY_FULL = 1000;
constexpr uint32_t PER_MILLE_PER_PCT = 10;
constexpr uint32_t BATT_CHARGING = 1;

// Report rate codes (Hz, code).
struct Rate {
    uint32_t hz;
    uint8_t code;
};
constexpr std::array<Rate, 7> RATES = {{{125, 1}, {250, 2}, {500, 3}, {1000, 4}, {2000, 5}, {4000, 6}, {8000, 7}}};
// Used when the mouse does not report its maximum.
constexpr uint32_t DEFAULT_MAX_RATE = 1000;
constexpr uint32_t DPI_MIN = 100;
constexpr uint32_t DPI_STEP = 50;

// How the HID device reaches the mouse.
enum class Link {
    // The mouse itself (cable or wired-only model).
    Cable,
    // A receiver sold with one mouse model.
    Dongle,
    // A receiver that can pair with other devices: the paired PID must
    // be a known mouse.
    Shared,
};

} // namespace

struct Model {
    std::string_view name;
    uint16_t pid;
    Link link;
    uint32_t dpi_max;
};

namespace {

constexpr Model m(std::string_view name, uint16_t pid, Link link, uint32_t dpi_max) {
    return Model{name, pid, link, dpi_max};
}

// PIDs from ckb-next `USES_BRAGI` and OpenRGB CorsairPeripheralV2.
// 0x1B4B is left out: OpenRGB lists it, ckb-next calls it NXP.
constexpr std::array<Model, 21> MODELS = {
    m("Dark Core RGB Pro", 0x1B80, Link::Cable, 18000),
    m("Dark Core RGB Pro", 0x1B81, Link::Dongle, 18000),
    m("Dark Core RGB Pro SE", 0x1B7E, Link::Cable, 18000),
    m("Dark Core RGB Pro SE", 0x1B7F, Link::Dongle, 18000),
    m("Harpoon RGB Wireless", 0x1B5E, Link::Cable, 10000),
    m("Ironclaw RGB Wireless", 0x1B4C, Link::Cable, 18000),
    m("Ironclaw RGB Wireless SE", 0x2B32, Link::Cable, 18000),
    m("Ironclaw RGB Wireless SE", 0x2B00, Link::Dongle, 18000),
    m("Katar Pro", 0x1B93, Link::Cable, 12400),
    m("Katar Pro V2", 0x1BBA, Link::Cable, 12400),
    m("Katar Pro XT", 0x1BAC, Link::Cable, 18000),
    m("M55 RGB Pro", 0x1B70, Link::Cable, 12400),
    m("M65 RGB Ultra", 0x1B9E, Link::Cable, 26000),
    m("M65 RGB Ultra Wireless", 0x1BB5, Link::Cable, 26000),
    m("M75", 0x1BF0, Link::Cable, 26000),
    m("M75 Wireless", 0x1BF1, Link::Cable, 26000),
    m("M75 Wireless", 0x1BDC, Link::Dongle, 26000),
    m("Scimitar Elite RGB", 0x1BE3, Link::Cable, 26000),
    // Slipstream receivers (ckb-next: Harpoon / Ironclaw dongles).
    m("Slipstream receiver", 0x1B65, Link::Shared, 0),
    m("Slipstream receiver", 0x1B66, Link::Shared, 0),
    m("Slipstream receiver", 0x1BA6, Link::Shared, 0),
};

const Model* model(uint16_t pid) {
    const auto it = std::ranges::find_if(MODELS, [&](const Model& x) { return x.pid == pid; });
    return it == MODELS.end() ? nullptr : &*it;
}

// Mouse model a shared receiver reports; receivers do not count.
const Model* paired_model(uint32_t pid) {
    if (pid > UINT16_MAX) {
        return nullptr;
    }
    const Model* x = model(static_cast<uint16_t>(pid));
    return x != nullptr && x->link != Link::Shared ? x : nullptr;
}

uint8_t target(Link link) {
    return link == Link::Cable ? TO_DEVICE : TO_PAIRED;
}

// Output report of exactly `len` bytes. E.g. set DPI X 800 to the
// paired mouse: `[00 09 01 21 00 20 03 0…]`. `None` if it does not fit.
std::optional<std::vector<uint8_t>> frame(uint8_t to, uint8_t cmd, uint8_t prop, uint16_t value, size_t len) {
    if (len < MIN_OUT_LEN) {
        return std::nullopt;
    }
    std::vector<uint8_t> r(len, 0);
    const std::array<uint8_t, MIN_OUT_LEN> head = {REPORT_ID, to, cmd, prop, 0x00, static_cast<uint8_t>(value), static_cast<uint8_t>(value >> 8)};
    std::ranges::copy(head, r.begin());
    return r;
}

// Value of an input report answering `cmd` (report id included, as
// ReadFile returns it). E.g. `[00 08 02 00 E8 03 00 00]` → 1000.
std::expected<uint32_t, Fail> parse_reply(std::span<const uint8_t> r, uint8_t cmd) {
    if (r.empty()) {
        return std::unexpected(Fail(fail::Other{}));
    }
    const std::span<const uint8_t> p = r.subspan(1);
    if (p.size() < 2 || p[1] != cmd) {
        return std::unexpected(Fail(fail::Other{}));
    }
    if (p.size() < 3) {
        return std::unexpected(Fail(fail::Short{}));
    }
    const uint8_t status = p[2];
    if (status != STATUS_OK) {
        return std::unexpected(Fail(fail::Status{status}));
    }
    if (cmd == CMD_SET) {
        return 0u;
    }
    if (p.size() < VALUE_AT + VALUE_LEN) {
        return std::unexpected(Fail(fail::Short{}));
    }
    const auto v = p.subspan(VALUE_AT, VALUE_LEN);
    return static_cast<uint32_t>(v[0]) | (static_cast<uint32_t>(v[1]) << 8) | (static_cast<uint32_t>(v[2]) << 16) |
           (static_cast<uint32_t>(v[3]) << 24);
}

// Battery % from per mille; `None` when out of range.
std::optional<uint8_t> battery_pct(uint32_t per_mille) {
    if (per_mille > BATTERY_FULL) {
        return std::nullopt;
    }
    return static_cast<uint8_t>((per_mille + PER_MILLE_PER_PCT / 2) / PER_MILLE_PER_PCT);
}

std::optional<uint32_t> rate_hz(uint32_t code) {
    const auto it = std::ranges::find_if(RATES, [&](const Rate& r) { return r.code == code; });
    return it == RATES.end() ? std::nullopt : std::optional<uint32_t>(it->hz);
}

uint32_t abs_diff(uint32_t a, uint32_t b) {
    return a > b ? a - b : b - a;
}

// Code of the nearest supported rate not above `max`.
std::optional<uint8_t> rate_code(uint32_t hz, uint32_t max) {
    // `min_by_key`: the first of equal distances wins.
    const Rate* best = nullptr;
    for (const Rate& r : RATES) {
        if (r.hz > max) {
            continue;
        }
        if (best == nullptr || abs_diff(r.hz, hz) < abs_diff(best->hz, hz)) {
            best = &r;
        }
    }
    if (best == nullptr) {
        return std::nullopt;
    }
    return best->code;
}

// Version from the app-version property: bytes `major minor patch`
// (ckb-next byte-swaps the 24-bit value). E.g. 0x0A0305 → "v5.3.10".
std::string version(uint32_t v) {
    return util::format("v%u.%u.%u", static_cast<unsigned>(v & 0xFF), static_cast<unsigned>((v >> 8) & 0xFF), static_cast<unsigned>((v >> 16) & 0xFF));
}

// Model to drive when `dev` answers the PID query with `pid`, so writes
// never reach a keyboard or headset: a cable device must report itself,
// a dongle its own mouse, a shared receiver any known mouse.
const Model* accept(const Model& dev, uint32_t pid) {
    switch (dev.link) {
    case Link::Cable:
        return pid == dev.pid ? &dev : nullptr;
    case Link::Dongle: {
        const Model* x = paired_model(pid);
        return x != nullptr && x->name == dev.name ? &dev : nullptr;
    }
    case Link::Shared:
        return paired_model(pid);
    }
    return nullptr;
}

} // namespace

std::optional<std::pair<Corsair, hid_link::DeviceInfo>> Corsair::open(const Pick& pick) {
    struct Cand {
        Interface iface;
        const Model* dev;
    };
    std::vector<Cand> cands;
    for (Interface& i : pick.interfaces(VID)) {
        if (i.usage_page != VENDOR_PAGE || i.output_len < MIN_OUT_LEN) {
            continue;
        }
        if (const Model* x = model(i.info.pid)) {
            cands.push_back({std::move(i), x});
        }
    }

    for (Cand& c : cands) {
        auto ch = Channel::open(c.iface.path);
        if (!ch) {
            continue;
        }
        Corsair d(std::move(*ch), *c.dev, target(c.dev->link), c.iface.output_len, DEFAULT_MAX_RATE);
        const auto pid = d.hello();
        if (!pid) {
            continue;
        }
        const Model* mouse = accept(*c.dev, *pid);
        if (mouse == nullptr) {
            continue;
        }
        d.model_ = mouse;
        return std::pair{std::move(d), std::move(c.iface.info)};
    }
    return std::nullopt;
}

std::optional<uint32_t> Corsair::hello() const {
    for (size_t k = 0; k < HELLO_TRIES; k++) {
        if (const auto pid = call(CMD_GET, PROP_PID, 0)) {
            return *pid != 0 ? std::optional<uint32_t>(*pid) : std::nullopt;
        }
        std::this_thread::sleep_for(HELLO_PAUSE);
    }
    return std::nullopt;
}

void Corsair::drain() const {
    for (size_t k = 0; k < DRAIN_MAX; k++) {
        if (!ch_.read(READ_LEN, DRAIN_WAIT)) {
            return;
        }
    }
}

std::expected<uint32_t, Fail> Corsair::call(uint8_t cmd, uint8_t prop, uint16_t value) const {
    const auto req = frame(to_, cmd, prop, value, out_len_);
    if (!req) {
        return std::unexpected(Fail(fail::Short{}));
    }
    drain();
    if (!ch_.write(*req, WRITE_WAIT)) {
        return std::unexpected(Fail(fail::Other{}));
    }

    // Unrelated reports are skipped until the time runs out.
    const auto start = Clock::now();
    while (true) {
        const auto elapsed = Clock::now() - start;
        if (elapsed > REPLY_WAIT) {
            break;
        }
        const auto left = std::chrono::duration_cast<milliseconds>(REPLY_WAIT - elapsed);
        const auto r = ch_.read(READ_LEN, left);
        if (!r) {
            break;
        }
        auto done = parse_reply(*r, cmd);
        if (!done && std::holds_alternative<fail::Other>(done.error())) {
            continue;
        }
        return done;
    }
    return std::unexpected(Fail(fail::Other{}));
}

std::optional<uint32_t> Corsair::get(uint8_t prop) const {
    const auto v = call(CMD_GET, prop, 0);
    return v ? std::optional<uint32_t>(*v) : std::nullopt;
}

bool Corsair::set(uint8_t prop, uint16_t value) const {
    return call(CMD_SET, prop, value).has_value();
}

Ident Corsair::ident() {
    Ident id;
    id.name = "Corsair " + std::string(model_->name);
    id.protocol = std::string(PROTOCOL);
    if (const auto v = get(PROP_APP_VER)) {
        id.firmware = version(*v);
    }
    return id;
}

Ability Corsair::ability() {
    if (const auto hz = get(PROP_MAX_RATE).and_then(rate_hz)) {
        max_rate_ = *hz;
    }
    Ability a;
    a.dpi = dpi_range::Steps{DPI_MIN, model_->dpi_max, DPI_STEP};
    for (const Rate& r : RATES) {
        if (r.hz <= max_rate_) {
            a.rates.push_back(r.hz);
        }
    }
    a.battery = get(PROP_BATTERY).has_value();
    a.stages = std::nullopt;
    return a;
}

std::optional<Reading> Corsair::read() {
    // Out-of-range DPI would skew the distance statistics.
    const auto dpi = get(PROP_DPI_X);
    if (!dpi) {
        return std::nullopt;
    }
    Reading r;
    r.dpi = *dpi >= DPI_MIN && *dpi <= model_->dpi_max ? dpi : std::nullopt;
    r.rate_hz = get(PROP_RATE).and_then(rate_hz);

    const auto level = get(PROP_BATTERY).and_then(battery_pct);
    if (!level) {
        return r;
    }
    r.battery = level;
    r.charging = get(PROP_BATT_STATE) == std::optional<uint32_t>(BATT_CHARGING);
    return r;
}

bool Corsair::set_dpi(uint32_t dpi) {
    const auto v = static_cast<uint16_t>(std::clamp(dpi, DPI_MIN, std::max(model_->dpi_max, DPI_MIN)));
    return set(PROP_DPI_X, v) && set(PROP_DPI_Y, v);
}

bool Corsair::set_rate(uint32_t hz) {
    const auto code = rate_code(hz, max_rate_);
    if (!code) {
        return false;
    }
    return set(PROP_RATE, *code);
}

} // namespace drivers::corsair

#ifdef WHISKER_TESTS
#include <cstdio>

#include "devices.hpp"
#include "test.hpp"

namespace {

using namespace drivers::corsair;
using Vec = std::vector<uint8_t>;

std::span<const uint8_t> bytes(std::initializer_list<uint8_t> l) {
    return std::span<const uint8_t>(l.begin(), l.size());
}

using Parsed = std::expected<uint32_t, Fail>;

Parsed err(Fail f) {
    return std::unexpected(f);
}

} // namespace

TEST_CASE("hello_must_match_link") {
    const Model& cable = util::must(model(0x1B80));
    const Model& dongle = util::must(model(0x1B81));
    const Model& shared = util::must(model(0x1B65));
    CHECK(accept(cable, 0x1B80) != nullptr);
    CHECK(accept(cable, 0x1B9E) == nullptr);
    // Dongle: the paired device must be the receiver's own mouse.
    CHECK(accept(dongle, 0x1B80) != nullptr);
    CHECK(accept(dongle, 0x1BF0) == nullptr);
    CHECK(accept(dongle, 0x1B3D) == nullptr);
    const Model* s = accept(shared, 0x1BF0);
    CHECK((s != nullptr && s->pid == 0x1BF0));
    CHECK(accept(shared, 0x1B3D) == nullptr);
}

TEST_CASE("pids_are_unique") {
    std::vector<uint16_t> all;
    for (const Model& x : MODELS) {
        all.push_back(x.pid);
    }
    const size_t n = all.size();
    std::ranges::sort(all);
    all.erase(std::unique(all.begin(), all.end()), all.end());
    CHECK_EQ(all.size(), n);
}

// Every row is in data/mice.toml with the same DPI range.
TEST_CASE("catalogue_agrees") {
    for (const Model& x : MODELS) {
        const devices::Model* c = devices::listed_as(VID, x.pid, x.name);
        CHECK(c != nullptr);
        if (c == nullptr) {
            std::printf("    %.*s %04X not listed\n", static_cast<int>(x.name.size()), x.name.data(), x.pid);
            continue;
        }
        const auto dpi = x.link != Link::Shared ? std::optional<drivers::DpiRange>(drivers::dpi_range::Steps{DPI_MIN, x.dpi_max, DPI_STEP})
                                                : std::nullopt;
        CHECK_EQ(c->family, devices::Family::Corsair);
        CHECK(c->dpi == dpi);
    }
}

TEST_CASE("frame_layout") {
    const Vec f = util::must(frame(TO_PAIRED, CMD_SET, PROP_DPI_X, 800, 65));
    CHECK_EQ(f.size(), 65u);
    CHECK((Vec(f.begin(), f.begin() + 8) == Vec{0x00, 0x09, 0x01, 0x21, 0x00, 0x20, 0x03, 0x00}));
    CHECK(std::all_of(f.begin() + 7, f.end(), [](uint8_t b) { return b == 0; }));
    const Vec g = util::must(frame(TO_DEVICE, CMD_GET, PROP_PID, 0, 65));
    CHECK((Vec(g.begin(), g.begin() + 5) == Vec{0x00, 0x08, 0x02, 0x12, 0x00}));
    CHECK(frame(TO_DEVICE, CMD_GET, PROP_PID, 0, 6) == std::nullopt);
}

TEST_CASE("reply_parsing") {
    CHECK(parse_reply(bytes({0x00, 0x08, 0x02, 0x00, 0xE8, 0x03, 0x00, 0x00}), CMD_GET) == Parsed(1000));
    CHECK(parse_reply(bytes({0x00, 0x09, 0x02, 0x00, 0x7E, 0x1B, 0x00, 0x00, 0xFF}), CMD_GET) == Parsed(0x1B7E));
    CHECK(parse_reply(bytes({0x00, 0x08, 0x01, 0x00}), CMD_SET) == Parsed(0));
    CHECK(parse_reply(bytes({0x00, 0x08, 0x02, 0x05, 0, 0, 0, 0}), CMD_GET) == err(fail::Status{5}));
    CHECK(parse_reply(bytes({0x00, 0x08, 0x02, 0x00, 0xE8}), CMD_GET) == err(fail::Short{}));
    CHECK(parse_reply(bytes({0x00, 0x08, 0x02}), CMD_GET) == err(fail::Short{}));
    CHECK(parse_reply(bytes({0x00, 0x08, 0x01, 0x00}), CMD_GET) == err(fail::Other{}));
    CHECK(parse_reply(bytes({0x00}), CMD_GET) == err(fail::Other{}));
    CHECK(parse_reply(std::span<const uint8_t>(), CMD_GET) == err(fail::Other{}));
}

TEST_CASE("battery_and_rates") {
    CHECK(battery_pct(850) == std::optional<uint8_t>(uint8_t{85}));
    CHECK(battery_pct(1000) == std::optional<uint8_t>(uint8_t{100}));
    CHECK(battery_pct(4) == std::optional<uint8_t>(uint8_t{0}));
    CHECK(battery_pct(1001) == std::nullopt);
    CHECK(rate_hz(4) == std::optional<uint32_t>(1000));
    CHECK(rate_hz(0) == std::nullopt);
    CHECK(rate_code(1000, 1000) == std::optional<uint8_t>(uint8_t{4}));
    CHECK(rate_code(8000, 1000) == std::optional<uint8_t>(uint8_t{4}));
    CHECK(rate_code(300, 8000) == std::optional<uint8_t>(uint8_t{2}));
    CHECK(rate_code(100, 8000) == std::optional<uint8_t>(uint8_t{1}));
}

TEST_CASE("shared_receiver_needs_mouse") {
    const Model* p = paired_model(0x1B7E);
    CHECK((p != nullptr && p->name == "Dark Core RGB Pro SE"));
    CHECK(paired_model(0x1BA6) == nullptr);
    CHECK(paired_model(0x1B62) == nullptr);
    CHECK(paired_model(0x1'1B7E) == nullptr);
    CHECK_EQ(target(Link::Cable), TO_DEVICE);
    CHECK_EQ(target(Link::Shared), TO_PAIRED);
}

TEST_CASE("firmware_version") {
    CHECK_EQ(version(0x0A0305), "v5.3.10");
}
#endif
