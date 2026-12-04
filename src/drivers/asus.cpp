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
#include "drivers/asus.hpp"

#include <algorithm>
#include <chrono>
#include <string>
#include <string_view>

#include "util.hpp"

namespace drivers::asus {

// Why a reply was rejected.
enum class Fault : uint8_t {
    // `FF AA`: asleep, absent or unsupported request.
    Device,
    // No matching reply or the I/O failed.
    Link,
};

namespace {

using hid_link::raw::Channel;
using hid_link::raw::Interface;
using std::chrono::milliseconds;
using Cmd = std::array<uint8_t, 2>;

constexpr uint8_t REPORT_ID = 0x00;
constexpr size_t PACKET_LEN = 64;
// Output report with the leading report id.
constexpr size_t REPORT_LEN = PACKET_LEN + 1;
// Large enough for any input report of the collection.
constexpr size_t READ_LEN = 1025;
// G-Helper uses a 300 ms USB timeout.
constexpr milliseconds WRITE_WAIT{300};
constexpr milliseconds REPLY_WAIT{300};
constexpr milliseconds DRAIN_WAIT{5};
constexpr size_t DRAIN_MAX = 8;

constexpr Cmd CMD_PROFILE = {0x12, 0x00};
constexpr Cmd CMD_SETTINGS = {0x12, 0x04};
constexpr Cmd CMD_BATTERY = {0x12, 0x07};
constexpr Cmd CMD_SET = {0x51, 0x31};
constexpr Cmd CMD_SAVE = {0x50, 0x03};
// Reply code of an unknown request or a sleeping / absent mouse.
constexpr Cmd STATUS_ERROR = {0xFF, 0xAA};

// Settings query parameter: combined DPI or separate X/Y values.
constexpr uint8_t SETTINGS_PLAIN = 0x00;
constexpr uint8_t SETTINGS_XY = 0x02;
// Report rate field index = number of DPI presets + this offset.
constexpr uint8_t FIELD_RATE = 0;

// Reply offsets.
constexpr size_t AT_PRESET = 11;
constexpr size_t AT_FW = 13;
constexpr size_t AT_DPI = 4;
constexpr size_t AT_LEVEL = 4;
constexpr size_t AT_CHARGING = 9;
constexpr uint8_t RATE_MASK = 0x07;
constexpr uint8_t FULL = 100;

// Report rate per index.
constexpr std::array<uint32_t, 4> RATES = {125, 250, 500, 1000};
constexpr uint16_t VENDOR_PAGE = 0xFF00;
constexpr uint16_t PREFERRED_PAGE = 0xFF01;
constexpr uint16_t DESKTOP = 0x01;
constexpr uint16_t MOUSE = 0x02;
constexpr std::string_view PROTOCOL = "ASUS (experimental)";

// DPI encoding unit.
enum class Unit : uint32_t {
    Fifty = 50,
    // libratbag `DOUBLE_DPI` quirk: the code counts 100 DPI.
    Hundred = 100,
};

// Where the settings reply keeps the DPI codes.
enum class Layout {
    // `12 04 00`, two bytes per preset.
    Plain,
    // `12 04 02`, X and Y (two bytes each) per preset; X is used.
    Xy,
};

// How the mouse is attached; only wireless models report a battery.
enum class Link {
    Cable,
    Wireless,
};

// Cable and dongle PIDs (at most two per model).
struct Pids {
    std::array<uint16_t, 2> v{};
    size_t n = 0;

    constexpr Pids(uint16_t a) : v{a, 0}, n(1) {}
    constexpr Pids(uint16_t a, uint16_t b) : v{a, b}, n(2) {}

    constexpr std::span<const uint16_t> span() const {
        return std::span<const uint16_t>(v.data(), n);
    }
};

struct Dpi3 {
    uint32_t min_;
    uint32_t max_;
    uint32_t step;
};

} // namespace

struct Model {
    std::string_view name;
    // Cable and dongle PIDs.
    Pids pids;
    uint32_t min_;
    uint32_t max_;
    uint32_t step;
    Unit unit;
    // DPI presets (2 or 4).
    uint8_t presets;
    Layout layout;
    Link link;

    DpiRange range() const;
    // Nearest supported DPI. E.g. step 100: 849 → 800, 850 → 900.
    uint32_t snap(uint32_t dpi) const;
    // Wire code. E.g. 800 → 15 (unit 50) or 7 (unit 100).
    uint16_t encode(uint32_t dpi) const;
    uint32_t decode(uint16_t code) const;
    uint8_t settings_param() const;
    // DPI of preset `i` (0-based) from a settings reply.
    std::optional<uint32_t> parse_dpi(std::span<const uint8_t> p, uint8_t i) const;
    // Report rate from a plain settings reply.
    std::optional<uint32_t> parse_rate(std::span<const uint8_t> p) const;
    // `51 31 preset 00 lo hi`.
    std::array<uint8_t, 4> dpi_params(uint8_t preset, uint32_t dpi) const;
    // `51 31 n 00 index` for the nearest supported rate.
    std::array<uint8_t, 3> rate_params(uint32_t hz) const;
};

namespace {

constexpr Model m(std::string_view name, Pids pids, Dpi3 dpi, Unit unit, uint8_t presets, Layout layout, Link link) {
    return Model{name, pids, dpi.min_, dpi.max_, dpi.step, unit, presets, layout, link};
}

constexpr Layout Plain = Layout::Plain;
constexpr Layout Xy = Layout::Xy;
constexpr Link Cable = Link::Cable;
constexpr Link Wireless = Link::Wireless;
constexpr Unit Fifty = Unit::Fifty;
constexpr Unit Hundred = Unit::Hundred;

// From libratbag device files. Omni receiver mice (0x1ACE, Strix Impact
// III Wireless) are left out: they need report id 3 and a model probe.
constexpr std::array<Model, 21> MODELS = {
    m("ROG GX860 Buzzard", {0x1816}, {100, 8200, 100}, Fifty, 2, Plain, Cable),
    m("ROG Chakram Core", {0x1958}, {100, 16000, 100}, Hundred, 4, Plain, Cable),
    m("ROG Chakram", {0x18E3, 0x18E5}, {100, 16000, 100}, Hundred, 4, Plain, Wireless),
    m("ROG Chakram X", {0x1A18, 0x1A1A}, {100, 36000, 100}, Hundred, 4, Xy, Wireless),
    m("ROG Gladius II", {0x1845}, {100, 12000, 100}, Fifty, 2, Plain, Cable),
    m("ROG Gladius II Origin", {0x1877}, {100, 12000, 100}, Hundred, 2, Plain, Cable),
    m("ROG Gladius II Origin PNK LTD", {0x18CD}, {100, 12000, 100}, Hundred, 2, Plain, Cable),
    m("ROG Harpe Wireless", {0x1A92}, {100, 36000, 50}, Fifty, 4, Plain, Wireless),
    m("ROG Keris", {0x195C}, {100, 16000, 100}, Hundred, 4, Plain, Cable),
    m("ROG Keris Wireless", {0x195E, 0x1960}, {100, 16000, 100}, Hundred, 4, Plain, Wireless),
    m("ROG Keris Wireless AimPoint", {0x1A66, 0x1A68}, {100, 36000, 50}, Fifty, 4, Plain, Wireless),
    m("ROG Pugio", {0x1846}, {100, 7200, 100}, Fifty, 2, Plain, Cable),
    m("ROG Spatha X", {0x1979, 0x1977}, {100, 19000, 50}, Fifty, 4, Xy, Wireless),
    m("ROG Strix Carry", {0x18B4}, {100, 7200, 100}, Fifty, 2, Plain, Wireless),
    m("ROG Strix Impact", {0x1847}, {100, 5000, 100}, Fifty, 2, Plain, Cable),
    m("ROG Strix Impact II", {0x18E1}, {200, 6200, 100}, Fifty, 4, Plain, Cable),
    m("ROG Strix Impact II Wireless", {0x1947, 0x1949}, {100, 16000, 100}, Fifty, 4, Plain, Wireless),
    m("ROG Strix Impact III", {0x1A88}, {100, 12000, 50}, Fifty, 4, Plain, Cable),
    m("TUF Gaming M3 Gen II", {0x1A9B}, {100, 8000, 100}, Fifty, 4, Plain, Cable),
    m("TUF Gaming M4 Air", {0x1A03}, {100, 16000, 100}, Fifty, 4, Plain, Cable),
    m("TUF Gaming Mini WL", {0x1C56, 0x1C57}, {100, 12000, 100}, Fifty, 4, Xy, Wireless),
};

const Model* model(uint16_t pid) {
    for (const Model& x : MODELS) {
        if (std::ranges::find(x.pids.span(), pid) != x.pids.span().end()) {
            return &x;
        }
    }
    return nullptr;
}

// Output report `[00, cmd0, cmd1, params…, 0…]` of 65 bytes; `None` if
// the parameters do not fit.
std::optional<std::array<uint8_t, REPORT_LEN>> frame(Cmd cmd, std::span<const uint8_t> params) {
    const size_t end = 1 + cmd.size() + params.size();
    if (end > REPORT_LEN) {
        return std::nullopt;
    }
    std::array<uint8_t, REPORT_LEN> r{};
    r[0] = REPORT_ID;
    r[1] = cmd[0];
    r[2] = cmd[1];
    std::ranges::copy(params, r.begin() + 3);
    return r;
}

using Reply = std::expected<std::vector<uint8_t>, Fault>;

// Matches an input report against `cmd`: the 64-byte payload when it
// echoes the command, `Some(Err)` for the error code, `None` for an
// unrelated report. Windows puts the report id first.
std::optional<Reply> match_reply(std::span<const uint8_t> r, Cmd cmd) {
    const std::span<const uint8_t> p = !r.empty() && r.front() == REPORT_ID ? r.subspan(1) : r;
    if (p.size() < cmd.size()) {
        return std::nullopt;
    }
    if (p[0] == STATUS_ERROR[0] && p[1] == STATUS_ERROR[1]) {
        return Reply(std::unexpected(Fault::Device));
    }
    if (p[0] != cmd[0] || p[1] != cmd[1]) {
        return std::nullopt;
    }
    const auto body = p.first(std::min(p.size(), PACKET_LEN));
    return Reply(std::vector<uint8_t>(body.begin(), body.end()));
}

// Little endian u16 at `at`, if the reply is long enough.
std::optional<uint16_t> le16(std::span<const uint8_t> p, size_t at) {
    if (at + 1 >= p.size()) {
        return std::nullopt;
    }
    return static_cast<uint16_t>(p[at] | (p[at + 1] << 8));
}

uint32_t abs_diff(uint32_t a, uint32_t b) {
    return a > b ? a - b : b - a;
}

// Active DPI preset (0-based) from a profile reply; `None` when unknown.
std::optional<uint8_t> parse_preset(std::span<const uint8_t> p) {
    if (AT_PRESET >= p.size() || p[AT_PRESET] == 0) {
        return std::nullopt;
    }
    return static_cast<uint8_t>(p[AT_PRESET] - 1);
}

// Firmware `major.minor.build` from a profile reply.
std::optional<std::string> parse_fw(std::span<const uint8_t> p) {
    if (AT_FW + 3 > p.size()) {
        return std::nullopt;
    }
    const auto f = p.subspan(AT_FW, 3);
    return util::format("v%u.%u.%u", static_cast<unsigned>(f[2]), static_cast<unsigned>(f[1]), static_cast<unsigned>(f[0]));
}

struct Charge {
    uint8_t level;
    bool charging;
    bool operator==(const Charge&) const = default;
};

// Battery % and charging; `None` when asleep (0 % and not charging) or
// out of range.
std::optional<Charge> parse_battery(std::span<const uint8_t> p) {
    if (AT_LEVEL >= p.size() || AT_CHARGING >= p.size()) {
        return std::nullopt;
    }
    const uint8_t level = p[AT_LEVEL];
    const bool charging = p[AT_CHARGING] != 0;
    if (level > FULL) {
        return std::nullopt;
    }
    if (level == 0 && !charging) {
        return std::nullopt;
    }
    return Charge{level, charging};
}

} // namespace

DpiRange Model::range() const {
    return dpi_range::Steps{min_, max_, step};
}

uint32_t Model::snap(uint32_t dpi) const {
    const uint32_t off = std::clamp(dpi, min_, max_) - min_;
    const uint32_t s = std::max<uint32_t>(step, 1);
    uint32_t i = off / s;
    if ((off % s) * 2 >= s) {
        i += 1;
    }
    return std::min(min_ + i * s, max_);
}

uint16_t Model::encode(uint32_t dpi) const {
    const uint32_t code = util::saturating_sub(snap(dpi) / static_cast<uint32_t>(unit), 1u);
    return static_cast<uint16_t>(std::min<uint32_t>(code, UINT16_MAX));
}

uint32_t Model::decode(uint16_t code) const {
    return (static_cast<uint32_t>(code) + 1) * static_cast<uint32_t>(unit);
}

uint8_t Model::settings_param() const {
    return layout == Layout::Plain ? SETTINGS_PLAIN : SETTINGS_XY;
}

std::optional<uint32_t> Model::parse_dpi(std::span<const uint8_t> p, uint8_t i) const {
    if (i >= presets) {
        return std::nullopt;
    }
    const size_t width = layout == Layout::Plain ? 2 : 4;
    const auto code = le16(p, AT_DPI + i * width);
    if (!code) {
        return std::nullopt;
    }
    const uint32_t dpi = decode(*code);
    if (dpi < min_ / 2 || dpi > max_ * 2) {
        return std::nullopt;
    }
    return dpi;
}

std::optional<uint32_t> Model::parse_rate(std::span<const uint8_t> p) const {
    const size_t at = AT_DPI + 2 * static_cast<size_t>(presets);
    if (at >= p.size()) {
        return std::nullopt;
    }
    const size_t idx = p[at] & RATE_MASK;
    if (idx >= RATES.size()) {
        return std::nullopt;
    }
    return RATES[idx];
}

std::array<uint8_t, 4> Model::dpi_params(uint8_t preset, uint32_t dpi) const {
    const uint16_t v = encode(dpi);
    return {preset, 0x00, static_cast<uint8_t>(v), static_cast<uint8_t>(v >> 8)};
}

std::array<uint8_t, 3> Model::rate_params(uint32_t hz) const {
    uint8_t idx = 0;
    uint32_t best = UINT32_MAX;
    for (size_t i = 0; i < RATES.size(); i++) {
        if (abs_diff(RATES[i], hz) < best) {
            best = abs_diff(RATES[i], hz);
            idx = static_cast<uint8_t>(i);
        }
    }
    return {static_cast<uint8_t>(presets + FIELD_RATE), 0x00, idx};
}

std::optional<std::pair<Asus, hid_link::DeviceInfo>> Asus::open(const Pick& pick) {
    const std::vector<Interface> all = pick.interfaces(VID);
    const auto is_mouse = [&](uint16_t pid) {
        return std::ranges::any_of(all, [&](const Interface& i) { return i.info.pid == pid && i.usage_page == DESKTOP && i.usage == MOUSE; });
    };
    struct Cand {
        const Interface* iface;
        const Model* model;
    };
    std::vector<Cand> cands;
    for (const Interface& i : all) {
        if (i.usage_page < VENDOR_PAGE || i.output_len != REPORT_LEN || !is_mouse(i.info.pid)) {
            continue;
        }
        if (const Model* x = model(i.info.pid)) {
            cands.push_back({&i, x});
        }
    }
    // Preferred page first (`sort_by_key(usage_page != PREFERRED_PAGE)`, stable).
    std::ranges::stable_sort(cands, [](const Cand& a, const Cand& b) {
        return (a.iface->usage_page != PREFERRED_PAGE) < (b.iface->usage_page != PREFERRED_PAGE);
    });

    for (const Cand& c : cands) {
        auto ch = Channel::open(c.iface->path);
        if (!ch) {
            continue;
        }
        Asus d(std::move(*ch), *c.model);
        // A sleeping wireless mouse answers FF AA: still ours.
        const auto r = d.query(CMD_PROFILE, {});
        if (!r && r.error() == Fault::Link) {
            continue;
        }
        return std::pair{std::move(d), c.iface->info};
    }
    return std::nullopt;
}

void Asus::drain() const {
    for (size_t k = 0; k < DRAIN_MAX; k++) {
        if (!ch_.read(READ_LEN, DRAIN_WAIT)) {
            return;
        }
    }
}

std::expected<std::vector<uint8_t>, Fault> Asus::query(std::array<uint8_t, 2> cmd, std::span<const uint8_t> params) const {
    const auto r = frame(cmd, params);
    if (!r) {
        return std::unexpected(Fault::Link);
    }
    drain();
    if (!ch_.write(*r, WRITE_WAIT)) {
        return std::unexpected(Fault::Link);
    }
    auto reply = ch_.read_until(READ_LEN, REPLY_WAIT, [&](std::span<const uint8_t> b) { return match_reply(b, cmd); });
    if (!reply) {
        return std::unexpected(Fault::Link);
    }
    return std::move(*reply);
}

std::expected<std::vector<uint8_t>, Fault> Asus::settings() const {
    const std::array<uint8_t, 1> param = {model_->settings_param()};
    return query(CMD_SETTINGS, param);
}

bool Asus::save() const {
    return query(CMD_SAVE, {}).has_value();
}

Ident Asus::ident() {
    Ident id;
    id.name = "ASUS " + std::string(model_->name);
    id.protocol = std::string(PROTOCOL);
    if (const auto p = query(CMD_PROFILE, {})) {
        if (auto fw = parse_fw(*p)) {
            id.firmware = std::move(*fw);
        }
    }
    return id;
}

Ability Asus::ability() {
    Ability a;
    a.dpi = model_->range();
    a.rates.assign(RATES.begin(), RATES.end());
    a.battery = model_->link == Link::Wireless;
    a.stages = std::nullopt;
    return a;
}

std::optional<Reading> Asus::read() {
    Reading r;

    if (model_->link == Link::Wireless) {
        const auto p = query(CMD_BATTERY, {});
        if (!p) {
            return std::nullopt;
        }
        const auto c = parse_battery(*p);
        if (!c) {
            return std::nullopt;
        }
        r.battery = c->level;
        r.charging = c->charging;
    }

    const auto preset = query(CMD_PROFILE, {});
    if (!preset) {
        return std::nullopt;
    }
    const uint8_t active = parse_preset(*preset).value_or(0);
    const auto s = settings();
    if (!s) {
        return std::nullopt;
    }
    r.dpi = model_->parse_dpi(*s, active);

    // The X/Y reply has no rate; ask for the plain layout.
    if (model_->layout == Layout::Plain) {
        r.rate_hz = model_->parse_rate(*s);
    } else {
        const std::array<uint8_t, 1> plain = {SETTINGS_PLAIN};
        const auto p = query(CMD_SETTINGS, plain);
        r.rate_hz = p ? model_->parse_rate(*p) : std::nullopt;
    }
    return r;
}

bool Asus::set_dpi(uint32_t dpi) {
    const auto p = query(CMD_PROFILE, {});
    if (!p) {
        return false;
    }
    // Unknown preset: writing and saving preset 0 would change one the
    // user did not pick.
    const auto active = util::filter(parse_preset(*p), [&](uint8_t i) { return i < model_->presets; });
    if (!active) {
        return false;
    }
    return query(CMD_SET, model_->dpi_params(*active, dpi)).has_value() && save();
}

bool Asus::set_rate(uint32_t hz) {
    return query(CMD_SET, model_->rate_params(hz)).has_value() && save();
}

} // namespace drivers::asus

#ifdef WHISKER_TESTS
#include <cstdio>

#include "devices.hpp"
#include "test.hpp"

namespace {

using namespace drivers::asus;
using Vec = std::vector<uint8_t>;

const Model& md(uint16_t pid) {
    return util::must(model(pid));
}

// Settings payload with DPI codes at the layout's offsets.
Vec settings_reply(Layout layout, std::initializer_list<uint16_t> codes, uint8_t rate) {
    Vec p(PACKET_LEN, 0);
    p[0] = CMD_SETTINGS[0];
    p[1] = CMD_SETTINGS[1];
    const size_t width = layout == Plain ? 2 : 4;
    size_t i = 0;
    for (uint16_t c : codes) {
        const size_t at = AT_DPI + i * width;
        p[at] = static_cast<uint8_t>(c);
        p[at + 1] = static_cast<uint8_t>(c >> 8);
        i++;
    }
    // The X/Y reply carries no rate.
    if (layout == Plain) {
        p[AT_DPI + 2 * codes.size()] = rate;
    }
    return p;
}

std::span<const uint8_t> bytes(std::initializer_list<uint8_t> l) {
    return std::span<const uint8_t>(l.begin(), l.size());
}

} // namespace

TEST_CASE("pids_are_unique") {
    std::vector<uint16_t> all;
    for (const Model& x : MODELS) {
        all.insert(all.end(), x.pids.span().begin(), x.pids.span().end());
    }
    const size_t n = all.size();
    std::ranges::sort(all);
    all.erase(std::unique(all.begin(), all.end()), all.end());
    CHECK_EQ(all.size(), n);
    CHECK(std::ranges::all_of(MODELS, [](const Model& x) { return x.presets == 2 || x.presets == 4; }));
    CHECK(std::ranges::all_of(MODELS, [](const Model& x) { return x.step % static_cast<uint32_t>(x.unit) == 0; }));
}

// Every row is in data/mice.toml with the same DPI and rates.
TEST_CASE("catalogue_agrees") {
    for (const Model& x : MODELS) {
        for (uint16_t pid : x.pids.span()) {
            const devices::Model* c = devices::listed_as(VID, pid, x.name);
            CHECK(c != nullptr);
            if (c == nullptr) {
                std::printf("    %.*s %04X not listed\n", static_cast<int>(x.name.size()), x.name.data(), pid);
                continue;
            }
            CHECK_EQ(c->family, devices::Family::Asus);
            CHECK(c->dpi == std::optional<drivers::DpiRange>(x.range()));
            CHECK(std::ranges::equal(c->rates, RATES));
            CHECK((c->buttons.has_value() && *c->buttons > 0));
        }
    }
}

TEST_CASE("omni_receiver_is_not_supported") {
    CHECK(model(0x1ACE) == nullptr);
    CHECK(model(0x1AD7) == nullptr);
}

TEST_CASE("frame_layout") {
    const auto f = util::must(frame(CMD_SET, bytes({0x01, 0x00, 0x0F, 0x00})));
    CHECK_EQ(f.size(), 65u);
    CHECK((Vec(f.begin(), f.begin() + 7) == Vec{0x00, 0x51, 0x31, 0x01, 0x00, 0x0F, 0x00}));
    CHECK(std::all_of(f.begin() + 7, f.end(), [](uint8_t b) { return b == 0; }));
    const auto s = util::must(frame(CMD_SAVE, {}));
    CHECK((Vec(s.begin(), s.begin() + 3) == Vec{0x00, 0x50, 0x03}));
    const std::array<uint8_t, 63> big{};
    const std::array<uint8_t, 62> fits{};
    CHECK(!frame(CMD_SET, big));
    CHECK(frame(CMD_SET, fits).has_value());
}

TEST_CASE("dpi_encoding") {
    // Pugio (unit 50): 800 → 15; Keris (double DPI): 800 → 7.
    CHECK((md(0x1846).dpi_params(0, 800) == std::array<uint8_t, 4>{0, 0, 15, 0}));
    CHECK((md(0x195C).dpi_params(3, 800) == std::array<uint8_t, 4>{3, 0, 7, 0}));
    // Chakram X max 36000 → 359 = 0x0167.
    CHECK((md(0x1A18).dpi_params(1, 99999) == std::array<uint8_t, 4>{1, 0, 0x67, 0x01}));
    // Clamp and snap.
    CHECK_EQ(md(0x1847).encode(10), 1);
    CHECK_EQ(md(0x1846).snap(849), 800u);
    CHECK_EQ(md(0x1846).snap(850), 900u);
    CHECK_EQ(md(0x1A92).snap(825), 850u);
    CHECK_EQ(md(0x18E1).snap(100), 200u);
}

TEST_CASE("rate_encoding") {
    // 2-preset model: field 2; 4-preset model: field 4.
    CHECK((md(0x1846).rate_params(1000) == std::array<uint8_t, 3>{2, 0, 3}));
    CHECK((md(0x195C).rate_params(125) == std::array<uint8_t, 3>{4, 0, 0}));
    CHECK((md(0x195C).rate_params(300) == std::array<uint8_t, 3>{4, 0, 1}));
    CHECK((md(0x195C).rate_params(8000) == std::array<uint8_t, 3>{4, 0, 3}));
}

TEST_CASE("settings_parsing") {
    const Model& keris = md(0x195C);
    Vec p = settings_reply(Plain, {3, 7, 15, 31}, 0x03);
    CHECK(keris.parse_dpi(p, 1) == std::optional<uint32_t>(800));
    CHECK(keris.parse_dpi(p, 3) == std::optional<uint32_t>(3200));
    CHECK(keris.parse_dpi(p, 4) == std::nullopt);
    CHECK(keris.parse_rate(p) == std::optional<uint32_t>(1000));

    const Model& pugio = md(0x1846);
    p = settings_reply(Plain, {15, 31}, 0x02);
    CHECK(pugio.parse_dpi(p, 0) == std::optional<uint32_t>(800));
    CHECK(pugio.parse_rate(p) == std::optional<uint32_t>(500));

    // Rate index outside the table, short reply, absurd DPI.
    p = settings_reply(Plain, {15, 31}, 0x05);
    CHECK(pugio.parse_rate(p) == std::nullopt);
    CHECK(pugio.parse_dpi(std::span(p).first(5), 0) == std::nullopt);
    CHECK(pugio.parse_dpi(settings_reply(Plain, {0xFFFF, 0}, 0), 0) == std::nullopt);
}

TEST_CASE("xy_parsing") {
    const Model& cx = md(0x1A18);
    Vec p = settings_reply(Xy, {7, 15}, 0);
    p[AT_DPI + 2] = 99;
    p[AT_DPI + 3] = 0;
    CHECK(cx.parse_dpi(p, 0) == std::optional<uint32_t>(800));
    CHECK(cx.parse_dpi(p, 1) == std::optional<uint32_t>(1600));
}

TEST_CASE("reply_matching") {
    Vec r(REPORT_LEN, 0);
    r[1] = CMD_BATTERY[0];
    r[2] = CMD_BATTERY[1];
    r[1 + AT_LEVEL] = 80;
    const auto m1 = match_reply(r, CMD_BATTERY);
    CHECK((m1.has_value() && m1->has_value()));
    if (m1 && *m1) {
        const Vec& p = **m1;
        CHECK_EQ(p.size(), PACKET_LEN);
        CHECK(parse_battery(p) == std::optional<Charge>(Charge{80, false}));
    }
    CHECK(match_reply(r, CMD_PROFILE) == std::nullopt);
    CHECK(match_reply(bytes({0x00, 0xFF, 0xAA, 0, 0}), CMD_PROFILE) == std::optional<Reply>(Reply(std::unexpected(Fault::Device))));
    CHECK(match_reply(bytes({0x00, 0x12}), CMD_PROFILE) == std::nullopt);
    CHECK(match_reply(std::span<const uint8_t>(), CMD_PROFILE) == std::nullopt);
}

TEST_CASE("battery_parsing") {
    Vec p(PACKET_LEN, 0);
    p[AT_LEVEL] = 55;
    p[AT_CHARGING] = 1;
    CHECK(parse_battery(p) == std::optional<Charge>(Charge{55, true}));
    p[AT_LEVEL] = 0;
    p[AT_CHARGING] = 0;
    CHECK(parse_battery(p) == std::nullopt);
    p[AT_LEVEL] = 101;
    CHECK(parse_battery(p) == std::nullopt);
    CHECK(parse_battery(std::span(p).first(6)) == std::nullopt);
}

TEST_CASE("profile_parsing") {
    Vec p(PACKET_LEN, 0);
    p[AT_PRESET] = 2;
    p[AT_FW] = 3;
    p[AT_FW + 1] = 2;
    p[AT_FW + 2] = 1;
    CHECK(parse_preset(p) == std::optional<uint8_t>(uint8_t{1}));
    CHECK(parse_fw(p) == std::optional<std::string>("v1.2.3"));
    p[AT_PRESET] = 0;
    CHECK(parse_preset(p) == std::nullopt);
    CHECK(parse_fw(std::span(p).first(14)) == std::nullopt);
}
#endif
