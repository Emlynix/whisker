// Roccat Kone mice (experimental, never run on hardware). Feature-report
// protocol shared by the Kone+ generation, read-modify-write of the
// active profile's settings block.
//
// Sources (facts and constants only, no code copied):
// - libratbag `src/driver-roccat.c`, `driver-roccat-kone-pure.c`,
//   `driver-roccat-kone-emp.c`, `data/devices/roccat-*.device` (MIT).
// - Linux `drivers/hid/hid-roccat-common.c`, `hid-roccat-koneplus.h`
//   (v3.6 struct layout), `hid-roccat-konepure.c`, `hid-ids.h` (GPL-2.0).
// - roccat-tools (tux-rampage/roccat-tools mirror): `koneplus.h`,
//   `konepure.h`, `konextd_rmp_conversions.c`, `roccat_control.c`
//   (GPL-2.0+).
//
//    report 04 control (3 B)   SET 04 pp 80   select settings of profile pp
//                              GET 04 -> 04 ss ..  ss: 1 ok, 3 busy, else error
//    report 05 profile (3 B)   GET 05 -> 05 03 pp  active profile 0..4
//    report 06 settings        GET 06 -> block, SET 06 <- block, then GET 04
//    report 09 info    (6 B)   GET 09 -> 09 06 fw  firmware 123 -> "1.23"
//
//    settings block, LL = block size, CC = 16-bit LE sum of bytes 0..LL-2
//    Kone+/XTD/Pure: 06 LL pp .. .. .. mask x0..x4 stage y0..y4 .. rate .. CC
//    Kone EMP:       06 LL pp .. .. .. mask x0..x4 y0..y4 stage rate .. CC
//
// Not supported (other layouts, or not documented well enough): Kone
// (2CED, older protocol), Kone Pure Optical (2DB4), Kone Pure Military,
// Kone AIMO, Kova/Kova+, Kain, Burst, Tyon, Savu, Lua, Pyra.
#include "drivers/roccat.hpp"

#include <algorithm>
#include <chrono>
#include <thread>

#include "util.hpp"

namespace drivers::roccat {

// Byte order of the stage table.
enum class Layout : uint8_t {
    // Kone+, XTD, Pure: `x0..x4 stage y0..y4 unknown rate`.
    Plus,
    // Kone EMP: `x0..x4 y0..y4 stage rate`.
    Emp,
};

// Whether settings may be written back.
enum class Access : uint8_t {
    ReadWrite,
    // Layout only inferred (libratbag lists the PID, no other source).
    ReadOnly,
};

namespace {

using hid_link::raw::Channel;
using hid_link::raw::Interface;
using std::chrono::milliseconds;

constexpr uint8_t ID_CONTROL = 0x04;
constexpr uint8_t ID_PROFILE = 0x05;
constexpr uint8_t ID_SETTINGS = 0x06;
constexpr uint8_t ID_INFO = 0x09;
constexpr size_t PROFILE_LEN = 3;
constexpr size_t INFO_LEN = 6;
// Control request: the next report 06 read is this profile's settings.
constexpr uint8_t REQ_SETTINGS = 0x80;

constexpr uint8_t PROFILES = 5;
constexpr size_t STAGES = 5;
constexpr uint8_t STAGE_MASK = 0x1F;
constexpr size_t CHECKSUM_LEN = 2;

constexpr size_t AT_SIZE = 1;
constexpr size_t AT_PROFILE = 2;
constexpr size_t AT_MASK = 6;
constexpr size_t AT_X = 7;

// Polling rate code is the index (roccat-tools `RoccatPollingRate`).
constexpr std::array<uint32_t, 4> RATES = {125, 250, 500, 1000};

// roccat-tools `koneplus_check_write`: 110 ms before the first poll,
// then a busy wait growing by 110 ms. Bounded here (kernel loops forever).
constexpr milliseconds FIRST_WAIT{110};
constexpr milliseconds BUSY_WAIT{110};
constexpr uint32_t READY_TRIES = 8;
constexpr milliseconds READY_LIMIT{3000};

constexpr uint16_t DESKTOP = 0x01;
constexpr uint16_t MOUSE = 0x02;
constexpr std::string_view PROTOCOL = "Roccat (experimental)";

std::optional<Status> from_raw(uint8_t raw) {
    switch (raw) {
    case 0:
        return Status::Critical;
    case 1:
        return Status::Ok;
    case 2:
        return Status::Invalid;
    case 3:
        return Status::Busy;
    case 4:
        return Status::CriticalNew;
    default:
        return std::nullopt;
    }
}

size_t y_at(Layout self) {
    return self == Layout::Plus ? 13 : 12;
}

size_t stage_at(Layout self) {
    return self == Layout::Plus ? 12 : 17;
}

size_t rate_at(Layout self) {
    return self == Layout::Plus ? 19 : 18;
}

bool valid(const Scale& self, uint8_t raw) {
    const uint32_t d = self.dpi(raw);
    return d >= self.min_ && d <= self.max_;
}

// Kone+: raw 1..60 = 100..6000 (kernel, roccat-tools).
constexpr Scale SCALE_PLUS = {.unit = 100, .base = 0, .min_ = 100, .max_ = 6000, .step = 100};
// XTD/Pure: raw = rmp << 2, rmp 1..41 = 200..8200 (roccat-tools).
constexpr Scale SCALE_XTD = {.unit = 50, .base = 0, .min_ = 200, .max_ = 8200, .step = 200};
// EMP: raw 0..0x77 = 100..12000 (libratbag).
constexpr Scale SCALE_EMP = {.unit = 100, .base = 100, .min_ = 100, .max_ = 12000, .step = 100};

constexpr std::array<Model, 6> MODEL_TABLE = {{
    {0x2D51, "Kone+", 43, Layout::Plus, SCALE_PLUS, Access::ReadWrite},
    {0x2E22, "Kone XTD", 43, Layout::Plus, SCALE_XTD, Access::ReadWrite},
    {0x2DBE, "Kone Pure", 31, Layout::Plus, SCALE_XTD, Access::ReadWrite},
    {0x2DC2, "Kone Pure (variant)", 31, Layout::Plus, SCALE_XTD, Access::ReadOnly},
    {0x2DCB, "Kone Pure (variant)", 31, Layout::Plus, SCALE_XTD, Access::ReadOnly},
    {0x2E24, "Kone EMP", 41, Layout::Emp, SCALE_EMP, Access::ReadWrite},
}};

// Validates a settings block of `profile`: ids, size, checksum, stage
// mask, active stage and rate code.
//
//   XTD: 06 2B 00 .. .. .. 1F 08 10 20 40 A4 01 08 10 20 40 A4 .. 03 .. CC CC
//                    mask ┘ x0 x1 ...     stage 1 = 0x10 * 50 = 800   1000 Hz
std::optional<Settings> decode(std::span<const uint8_t> b, const Model& m, uint8_t profile) {
    if (b.size() != m.len || b[0] != ID_SETTINGS || b[AT_SIZE] != m.len || b[AT_PROFILE] != profile) {
        return std::nullopt;
    }
    if (!sum_ok(b)) {
        return std::nullopt;
    }
    // Rust indexes the block directly; the model table keeps every field
    // inside `len` (see `models_consistent`), checked again here.
    if (std::max({y_at(m.layout) + STAGES, stage_at(m.layout) + 1, rate_at(m.layout) + 1, AT_X + STAGES}) > b.size()) {
        return std::nullopt;
    }
    const uint8_t mask = b[AT_MASK];
    const size_t stage = b[stage_at(m.layout)];
    if ((mask & ~STAGE_MASK) != 0 || stage >= STAGES || (mask & (1 << stage)) == 0) {
        return std::nullopt;
    }
    const size_t code = b[rate_at(m.layout)];
    if (code >= RATES.size()) {
        return std::nullopt;
    }
    const uint32_t rate_hz = RATES[code];
    const uint8_t x = b[AT_X + stage];
    const uint8_t y = b[y_at(m.layout) + stage];
    if (!valid(m.scale, x) || !valid(m.scale, y)) {
        return std::nullopt;
    }
    return Settings{.stage = stage, .dpi = m.scale.dpi(x), .rate_hz = rate_hz};
}

// Sets X and Y of the active stage and reseals.
void encode_dpi(std::span<uint8_t> b, const Model& m, const Settings& s, uint32_t dpi) {
    const size_t x = AT_X + s.stage;
    const size_t y = y_at(m.layout) + s.stage;
    // Rust panics on an index past the block.
    if (x >= b.size() || y >= b.size()) {
        util::unreachable();
    }
    const uint8_t raw = m.scale.raw(dpi);
    b[x] = raw;
    b[y] = raw;
    seal(b);
}

uint32_t abs_diff(uint32_t a, uint32_t b) {
    return a > b ? a - b : b - a;
}

// Sets the nearest supported rate and reseals.
void encode_rate(std::span<uint8_t> b, const Model& m, uint32_t hz) {
    // `min_by_key`: the first of equal distances wins.
    size_t code = 0;
    for (size_t i = 1; i < RATES.size(); i++) {
        if (abs_diff(RATES[i], hz) < abs_diff(RATES[code], hz)) {
            code = i;
        }
    }
    const size_t at = rate_at(m.layout);
    if (at >= b.size()) {
        util::unreachable();
    }
    b[at] = static_cast<uint8_t>(code);
    seal(b);
}

// USB interface token of a collection path (`..&mi_00&col02..` -> "00").
std::optional<std::string> usb_iface(std::string_view path) {
    constexpr std::string_view TAG = "&mi_";
    const std::string p = util::ascii_lower(path);
    const size_t found = p.find(TAG);
    if (found == std::string::npos) {
        return std::nullopt;
    }
    const size_t at = found + TAG.size();
    if (at + 2 > p.size()) {
        return std::nullopt;
    }
    return p.substr(at, 2);
}

bool is_mouse(const Interface& i) {
    return i.usage_page == DESKTOP && i.usage == MOUSE;
}

// Collections that may carry the settings reports: on the same USB
// interface as a mouse collection, not a desktop collection, large
// enough for the block. Nothing for a PID without a mouse collection.
std::vector<const Interface*> candidates(std::span<const Interface* const> ours, const Model& m) {
    std::vector<std::optional<std::string>> mice;
    for (const Interface* i : ours) {
        if (is_mouse(*i)) {
            mice.push_back(usb_iface(i->path));
        }
    }
    std::vector<const Interface*> out;
    for (const Interface* i : ours) {
        if (i->usage_page == DESKTOP || i->feature_len < m.len) {
            continue;
        }
        if (std::ranges::find(mice, usb_iface(i->path)) == mice.end()) {
            continue;
        }
        out.push_back(i);
    }
    return out;
}

} // namespace

const std::span<const Model> MODELS = MODEL_TABLE;

uint32_t Scale::dpi(uint8_t raw) const {
    return raw * unit + base;
}

uint8_t Scale::raw(uint32_t dpi) const {
    uint32_t d = std::clamp(dpi, min_, max_);
    d = min_ + (d - min_) / step * step;
    return static_cast<uint8_t>((d - base) / unit);
}

uint16_t checksum(std::span<const uint8_t> b) {
    const size_t end = util::saturating_sub(b.size(), CHECKSUM_LEN);
    uint16_t s = 0;
    for (uint8_t x : b.first(end)) {
        s = util::wrapping_add<uint16_t>(s, x);
    }
    return s;
}

bool sum_ok(std::span<const uint8_t> b) {
    const size_t n = b.size();
    if (n <= CHECKSUM_LEN) {
        return false;
    }
    return static_cast<uint16_t>(b[n - 2] | (b[n - 1] << 8)) == checksum(b);
}

void seal(std::span<uint8_t> b) {
    const size_t n = b.size();
    if (n <= CHECKSUM_LEN) {
        return;
    }
    const uint16_t c = checksum(b);
    b[n - 2] = static_cast<uint8_t>(c);
    b[n - 1] = static_cast<uint8_t>(c >> 8);
}

std::array<uint8_t, CONTROL_LEN> control_frame(uint8_t profile, uint8_t request) {
    return {ID_CONTROL, profile, request};
}

std::optional<Status> parse_status(std::span<const uint8_t> r) {
    if (r.size() < CONTROL_LEN || r[0] != ID_CONTROL) {
        return std::nullopt;
    }
    return from_raw(r[1]);
}

std::optional<uint8_t> parse_profile(std::span<const uint8_t> r) {
    if (r.size() < PROFILE_LEN || r[0] != ID_PROFILE || r[1] != PROFILE_LEN || r[2] >= PROFILES) {
        return std::nullopt;
    }
    return r[2];
}

std::optional<std::string> parse_fw(std::span<const uint8_t> r) {
    if (r.size() < INFO_LEN || r[0] != ID_INFO || r[1] != INFO_LEN) {
        return std::nullopt;
    }
    return util::format("%u.%02u", static_cast<unsigned>(r[2] / 100), static_cast<unsigned>(r[2] % 100));
}

std::optional<std::pair<Roccat, hid_link::DeviceInfo>> Roccat::open(const Pick& pick) {
    const std::vector<Interface> all = pick.interfaces(VID);
    for (const Model& model : MODELS) {
        std::vector<const Interface*> ours;
        for (const Interface& i : all) {
            if (i.info.pid == model.pid) {
                ours.push_back(&i);
            }
        }
        for (const Interface* i : candidates(ours, model)) {
            auto ch = Channel::open(i->path);
            if (!ch) {
                continue;
            }
            Roccat d(std::move(*ch), i->feature_len, model, std::string());
            if (!d.probe()) {
                continue;
            }
            const auto r = d.get(ID_INFO, INFO_LEN);
            d.fw_ = (r ? parse_fw(*r) : std::nullopt).value_or(std::string());
            return std::pair{std::move(d), i->info};
        }
    }
    return std::nullopt;
}

bool Roccat::probe() const {
    const auto r = get(ID_CONTROL, CONTROL_LEN);
    if (!r || !parse_status(*r)) {
        return false;
    }
    return fetch().has_value();
}

std::optional<std::vector<uint8_t>> Roccat::get(uint8_t id, size_t len) const {
    std::vector<uint8_t> b(std::max(feat_len_, len), 0);
    // Rust panics on an empty buffer (`b[0]`); never for a report id.
    if (b.empty()) {
        return std::nullopt;
    }
    b[0] = id;
    if (!ch_.get_feature(b) || b[0] != id) {
        return std::nullopt;
    }
    b.resize(len);
    return b;
}

bool Roccat::set(std::span<const uint8_t> frame) const {
    std::vector<uint8_t> b(frame.begin(), frame.end());
    b.resize(std::max(feat_len_, frame.size()), 0);
    return ch_.set_feature(b);
}

bool Roccat::wait_ready() const {
    const auto start = std::chrono::steady_clock::now();
    milliseconds wait = BUSY_WAIT;
    std::this_thread::sleep_for(FIRST_WAIT);

    for (uint32_t k = 0; k < READY_TRIES; k++) {
        const auto r = get(ID_CONTROL, CONTROL_LEN);
        const auto s = r ? parse_status(*r) : std::nullopt;
        if (!s) {
            return false;
        }
        if (*s == Status::Ok) {
            return true;
        }
        if (*s != Status::Busy || std::chrono::steady_clock::now() - start + wait > READY_LIMIT) {
            return false;
        }
        std::this_thread::sleep_for(wait);
        wait += BUSY_WAIT;
    }
    return false;
}

std::optional<std::pair<std::vector<uint8_t>, Settings>> Roccat::fetch() const {
    const auto r = get(ID_PROFILE, PROFILE_LEN);
    const auto profile = r ? parse_profile(*r) : std::nullopt;
    if (!profile) {
        return std::nullopt;
    }
    if (!set(control_frame(*profile, REQ_SETTINGS)) || !wait_ready()) {
        return std::nullopt;
    }
    auto b = get(ID_SETTINGS, model_->len);
    if (!b) {
        return std::nullopt;
    }
    const auto s = decode(*b, *model_, *profile);
    if (!s) {
        return std::nullopt;
    }
    return std::pair{std::move(*b), *s};
}

std::optional<std::pair<std::vector<uint8_t>, Settings>> Roccat::fetch_stable() const {
    if (model_->access != Access::ReadWrite) {
        return std::nullopt;
    }
    auto a = fetch();
    if (!a) {
        return std::nullopt;
    }
    const auto b = fetch();
    if (!b) {
        return std::nullopt;
    }
    if (a->first != b->first) {
        return std::nullopt;
    }
    return a;
}

bool Roccat::store(std::span<const uint8_t> b) const {
    if (!sum_ok(b) || !set(b) || !wait_ready()) {
        return false;
    }
    const auto r = fetch();
    return r && std::ranges::equal(r->first, b);
}

Ident Roccat::ident() {
    Ident id;
    id.name = "Roccat " + std::string(model_->name);
    id.firmware = fw_;
    id.protocol = std::string(PROTOCOL);
    return id;
}

Ability Roccat::ability() {
    if (model_->access != Access::ReadWrite) {
        return Ability{};
    }
    const Scale sc = model_->scale;
    Ability a;
    a.dpi = dpi_range::Steps{sc.min_, sc.max_, sc.step};
    a.rates.assign(RATES.begin(), RATES.end());
    return a;
}

std::optional<Reading> Roccat::read() {
    const auto f = fetch();
    if (!f) {
        return std::nullopt;
    }
    Reading r;
    r.dpi = f->second.dpi;
    r.rate_hz = f->second.rate_hz;
    return r;
}

bool Roccat::set_dpi(uint32_t dpi) {
    auto f = fetch_stable();
    if (!f) {
        return false;
    }
    encode_dpi(f->first, *model_, f->second, dpi);
    return store(f->first);
}

bool Roccat::set_rate(uint32_t hz) {
    auto f = fetch_stable();
    if (!f) {
        return false;
    }
    encode_rate(f->first, *model_, hz);
    return store(f->first);
}

} // namespace drivers::roccat

#ifdef WHISKER_TESTS
#include <cstdio>

#include "devices.hpp"
#include "test.hpp"

namespace {

using namespace drivers::roccat;
using Vec = std::vector<uint8_t>;

const Model& model(uint16_t pid) {
    const auto it = std::ranges::find_if(MODELS, [&](const Model& m) { return m.pid == pid; });
    if (it == MODELS.end()) {
        util::unreachable();
    }
    return *it;
}

std::span<const uint8_t> bytes(std::initializer_list<uint8_t> l) {
    return std::span<const uint8_t>(l.begin(), l.size());
}

// Kone XTD block, profile 2: stages 400/800/1600/3200/8200, stage 1
// active, 1000 Hz.
Vec xtd() {
    const Model& m = model(0x2E22);
    Vec b(m.len, 0);
    b[0] = ID_SETTINGS;
    b[AT_SIZE] = static_cast<uint8_t>(m.len);
    b[AT_PROFILE] = 2;
    b[AT_MASK] = 0x1F;
    const std::array<uint8_t, 5> st = {8, 16, 32, 64, 164};
    std::ranges::copy(st, b.begin() + AT_X);
    b[12] = 1;
    std::ranges::copy(st, b.begin() + 13);
    b[19] = 3;
    b[25] = 0x55;
    seal(b);
    return b;
}

// Kone EMP block, profile 0: stages 100..500, stage 4 active, 500 Hz.
Vec emp() {
    const Model& m = model(0x2E24);
    Vec b(m.len, 0);
    b[0] = ID_SETTINGS;
    b[AT_SIZE] = static_cast<uint8_t>(m.len);
    b[AT_MASK] = 0x1F;
    const std::array<uint8_t, 5> st = {0, 1, 2, 3, 4};
    std::ranges::copy(st, b.begin() + AT_X);
    std::ranges::copy(st, b.begin() + 12);
    b[17] = 4;
    b[18] = 2;
    seal(b);
    return b;
}

} // namespace

TEST_CASE("checksum_sum") {
    CHECK_EQ(checksum(bytes({0x06, 0x03, 0xFF, 0x00, 0x00})), 0x0108);
    const Vec ff(300, 0xFF);
    CHECK_EQ(checksum(ff), static_cast<uint16_t>(0xFF * 298));
    CHECK_EQ(checksum(bytes({1})), 0);
    CHECK(!sum_ok(bytes({0, 0})));
    Vec b = {0x06, 0x05, 0x01, 0, 0};
    seal(b);
    CHECK((Vec(b.begin() + 3, b.end()) == Vec{0x0C, 0x00}));
    CHECK(sum_ok(b));
    b[2] = 2;
    CHECK(!sum_ok(b));
}

TEST_CASE("frames") {
    CHECK((control_frame(3, REQ_SETTINGS) == std::array<uint8_t, 3>{0x04, 0x03, 0x80}));
    CHECK(parse_status(bytes({0x04, 0x01, 0x80})) == std::optional<Status>(Status::Ok));
    CHECK(parse_status(bytes({0x04, 0x03, 0x00})) == std::optional<Status>(Status::Busy));
    CHECK(parse_status(bytes({0x04, 0x09, 0x00})) == std::nullopt);
    CHECK(parse_status(bytes({0x05, 0x01, 0x00})) == std::nullopt);
    CHECK(parse_status(bytes({0x04, 0x01})) == std::nullopt);
    CHECK(parse_profile(bytes({0x05, 0x03, 0x04})) == std::optional<uint8_t>(uint8_t{4}));
    CHECK(parse_profile(bytes({0x05, 0x03, 0x05})) == std::nullopt);
    CHECK(parse_profile(bytes({0x05, 0x04, 0x00})) == std::nullopt);
    CHECK(parse_fw(bytes({0x09, 0x06, 123, 0, 0, 0})) == std::optional<std::string>("1.23"));
    CHECK(parse_fw(bytes({0x09, 0x06, 105})) == std::nullopt);
}

TEST_CASE("decode_xtd") {
    const Settings s = util::must(decode(xtd(), model(0x2E22), 2));
    CHECK_EQ(s.stage, 1u);
    CHECK_EQ(s.dpi, 800u);
    CHECK_EQ(s.rate_hz, 1000u);
}

TEST_CASE("decode_emp") {
    const Settings s = util::must(decode(emp(), model(0x2E24), 0));
    CHECK_EQ(s.stage, 4u);
    CHECK_EQ(s.dpi, 500u);
    CHECK_EQ(s.rate_hz, 500u);
}

TEST_CASE("decode_rejects") {
    const Model& m = model(0x2E22);
    enum class Reseal { No, Yes };
    const auto check = [&](auto f, Reseal reseal) {
        Vec b = xtd();
        f(b);
        if (reseal == Reseal::Yes) {
            seal(b);
        }
        return decode(b, m, 2);
    };
    CHECK(!check([](Vec& b) { b[30] ^= 1; }, Reseal::No));
    CHECK(!check([](Vec& b) { b[0] = 0x07; }, Reseal::Yes));
    CHECK(!check([](Vec& b) { b[AT_SIZE] = 31; }, Reseal::Yes));
    CHECK(!check([](Vec& b) { b[AT_PROFILE] = 1; }, Reseal::Yes));
    CHECK(!check([](Vec& b) { b[AT_MASK] = 0x3F; }, Reseal::Yes));
    CHECK(!check([](Vec& b) { b[AT_MASK] = 0x1D; }, Reseal::Yes));
    CHECK(!check([](Vec& b) { b[12] = 5; }, Reseal::Yes));
    CHECK(!check([](Vec& b) { b[19] = 4; }, Reseal::Yes));
    CHECK(!check([](Vec& b) { b[AT_X + 1] = 3; }, Reseal::Yes));
    CHECK(!check([](Vec& b) { b[14] = 165; }, Reseal::Yes));
    CHECK(!check([](Vec& b) { b.resize(31); }, Reseal::Yes));
    CHECK(!decode(xtd(), model(0x2DBE), 2));
    CHECK(!decode(std::span<const uint8_t>(), m, 2));
}

TEST_CASE("scales") {
    CHECK_EQ(SCALE_XTD.raw(800), 16);
    CHECK_EQ(SCALE_XTD.raw(850), 16);
    CHECK_EQ(SCALE_XTD.raw(50'000), 164);
    CHECK_EQ(SCALE_XTD.raw(0), 4);
    CHECK_EQ(SCALE_PLUS.raw(1650), 16);
    CHECK_EQ(SCALE_EMP.raw(100), 0);
    CHECK_EQ(SCALE_EMP.raw(12'000), 0x77);
    CHECK_EQ(SCALE_EMP.dpi(0x77), 12'000u);
}

TEST_CASE("dpi_changes_active_stage_only") {
    const Model& m = model(0x2E22);
    Vec b = xtd();
    const Settings s = util::must(decode(b, m, 2));
    encode_dpi(b, m, s, 1200);
    Vec want = xtd();
    want[AT_X + 1] = 24;
    want[14] = 24;
    seal(want);
    CHECK(b == want);
    CHECK_EQ(util::must(decode(b, m, 2)).dpi, 1200u);
}

TEST_CASE("emp_dpi_and_rate") {
    const Model& m = model(0x2E24);
    Vec b = emp();
    const Settings s = util::must(decode(b, m, 0));
    encode_dpi(b, m, s, 3200);
    CHECK_EQ(b[AT_X + 4], 31);
    CHECK_EQ(b[16], 31);
    encode_rate(b, m, 1000);
    CHECK_EQ(b[18], 3);
    const Settings s2 = util::must(decode(b, m, 0));
    CHECK_EQ(s2.dpi, 3200u);
    CHECK_EQ(s2.rate_hz, 1000u);
}

TEST_CASE("rate_nearest") {
    const Model& m = model(0x2E22);
    Vec b = xtd();
    encode_rate(b, m, 300);
    CHECK_EQ(b[19], 1);
    CHECK(sum_ok(b));
}

TEST_CASE("iface_token") {
    CHECK(usb_iface(R"(\\?\HID#VID_1E7D&PID_2E22&MI_00&Col02#x)") == std::optional<std::string>("00"));
    CHECK(usb_iface(R"(\\?\hid#vid_1e7d&pid_2e22#x)") == std::nullopt);
    CHECK(usb_iface("&mi_") == std::nullopt);
}

TEST_CASE("models_consistent") {
    for (size_t i = 0; i < MODELS.size(); i++) {
        const Model& m = MODELS[i];
        CHECK(std::ranges::all_of(MODELS.subspan(i + 1), [&](const Model& o) { return o.pid != m.pid; }));
        const size_t last = std::max({y_at(m.layout) + STAGES, stage_at(m.layout) + 1, rate_at(m.layout) + 1});
        CHECK((m.len >= last + CHECKSUM_LEN && m.len <= UINT8_MAX));
        const Scale sc = m.scale;
        CHECK((valid(sc, sc.raw(sc.min_)) && valid(sc, sc.raw(sc.max_))));
    }
}

// Every row is in data/mice.toml with the same DPI and rates.
TEST_CASE("catalogue_agrees") {
    for (const Model& m : MODELS) {
        const devices::Model* c = devices::listed_as(VID, m.pid, m.name);
        CHECK(c != nullptr);
        if (c == nullptr) {
            std::printf("    %.*s %04X not listed\n", static_cast<int>(m.name.size()), m.name.data(), m.pid);
            continue;
        }
        const drivers::DpiRange dpi = drivers::dpi_range::Steps{m.scale.min_, m.scale.max_, m.scale.step};
        CHECK_EQ(c->family, devices::Family::Roccat);
        CHECK(c->dpi == std::optional<drivers::DpiRange>(dpi));
        CHECK(std::ranges::equal(c->rates, RATES));
    }
}
#endif
