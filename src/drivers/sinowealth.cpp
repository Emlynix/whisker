// Sinowealth-based OEM mice (Glorious, Genesis, Marvo, Mad Dog, ...).
// Protocol as documented by libratbag `driver-sinowealth.c` (MIT),
// collection split on Windows as used by OpenRGB. Experimental: never
// run on hardware.
//
//    command collection (feature 05, 6 B)   config collection (feature 04|06, 520 B)
//
//    firmware: SET 05 01 ..  GET 05 -> 05 01 'V' '1' '0' '3'
//    read:     SET 05 11 ..  ─────────> GET 04 -> config block
//    write:                             SET 04 11 00 LL <rest as read>
//                                       LL = config size - 8
//
//    block: 0 id | 1 cmd | 3 LL (0 on read) | 9 sensor
//           10 flags:4 rate:4 | 11 active:4 count:4 | 12 disabled slots
//           13..29 eight DPI slots (one byte, or X,Y pairs when flag XY)
//
// Vendor and product ids are reused by unrelated devices (OpenRGB
// bricked keyboards that way), so a mouse is only driven when its
// firmware version is in `MODELS`.
#include "drivers/sinowealth.hpp"

#include <algorithm>
#include <thread>

#include "util.hpp"

namespace drivers::sinowealth {

namespace {

using hid_link::raw::Channel;
using hid_link::raw::Interface;
using Clock = std::chrono::steady_clock;

constexpr uint8_t CMD_ID = 0x05;
constexpr size_t CMD_LEN = 6;
// Short and long config report ids (libratbag `is_long`).
constexpr std::array<uint8_t, 2> CONFIG_IDS = {0x04, 0x06};
// Bytes before the payload; `config_write` counts what follows.
constexpr size_t HEADER_LEN = 8;

constexpr uint8_t CMD_FIRMWARE = 0x01;
constexpr uint8_t CMD_PROFILE = 0x02;
// Config command of profile 1, 2, 3.
constexpr std::array<uint8_t, 3> CMD_CONFIG = {0x11, 0x21, 0x31};

constexpr size_t FW_AT = 2;
constexpr size_t FW_LEN = 4;

constexpr size_t AT_WRITE = 3;
constexpr size_t AT_SENSOR = 9;
constexpr size_t AT_RATE = 10;
constexpr size_t AT_STAGE = 11;
constexpr size_t AT_DISABLED = 12;
constexpr size_t AT_DPI = 13;
constexpr size_t SLOTS = 8;
constexpr uint8_t LOW = 0x0F;
constexpr uint8_t FLAG_XY = 0x80;

// Raw rate code (low nibble of byte 10) to Hz.
struct Rate {
    uint32_t hz;
    uint8_t code;
};
constexpr std::array<Rate, 4> RATES = {{{125, 0x1}, {250, 0x2}, {500, 0x3}, {1000, 0x4}}};
constexpr uint32_t DPI_MIN = 100;
constexpr uint32_t DPI_STEP = 100;

constexpr uint16_t VENDOR_PAGE = 0xFF00;
constexpr uint16_t DESKTOP = 0x01;
constexpr uint16_t MOUSE = 0x02;
// OpenRGB: a read right after a write returns zeros from 0x2C on.
constexpr std::chrono::milliseconds SETTLE{100};
constexpr size_t TAIL_AT = 0x2C;

std::optional<Sensor> from_raw(uint8_t raw) {
    switch (raw) {
    case 0x06:
        return Sensor::Pmw3360;
    case 0x08:
        return Sensor::Pmw3212;
    case 0x0E:
        return Sensor::Pmw3327;
    case 0x0F:
        return Sensor::Pmw3389;
    default:
        return std::nullopt;
    }
}

// PMW3360/3327 store `dpi / 100 - 1`, the others `dpi / 100`.
uint32_t bias(Sensor self) {
    switch (self) {
    case Sensor::Pmw3360:
    case Sensor::Pmw3327:
        return 1;
    case Sensor::Pmw3212:
    case Sensor::Pmw3389:
        return 0;
    }
    return 0;
}

constexpr std::optional<size_t> SHORT = 123;
constexpr std::optional<size_t> NORMAL = 131;

constexpr std::array<Model, 11> MODEL_TABLE = {{
    {0x258A, 0x0036, "V103", "Glorious Model O/O-", NORMAL, 1},
    {0x258A, 0x0033, "V102", "Glorious Model D/D-", NORMAL, 1},
    {0x258A, 0x0027, "V102", "Glorious Model O (old firmware)", NORMAL, 1},
    {0x258A, 0x0027, "3106", "Dream Machines DM5 Blink", NORMAL, 1},
    {0x258A, 0x0027, "3110", "Genesis Xenon 770", std::nullopt, 1},
    {0x258A, 0x0027, "V161", "G-Wolves Hati HT-M Wired", std::nullopt, 1},
    {0x258A, 0x0029, "V127", "Machenike M620", NORMAL, 1},
    {0x258A, 0x0029, "V287", "Mad Dog GM905", NORMAL, 1},
    {0x258A, 0x0051, "2642", "T-Dagger Imperial T-TGM310", SHORT, 2},
    {0x258A, 0x1007, "9677", "Marvo Scorpion G961", SHORT, 1},
    {0x3794, 0xA000, "1009", "Glorious Model O Eternal", std::nullopt, 1},
}};

// Slot of the `active`-th (1-based) enabled slot; checks `count`.
std::optional<size_t> active_slot(std::span<const uint8_t> b) {
    // Rust indexes the block; `decode` checked its length first.
    if (b.size() <= AT_DISABLED) {
        return std::nullopt;
    }
    const size_t count = b[AT_STAGE] & LOW;
    const size_t active = b[AT_STAGE] >> 4;
    std::vector<size_t> enabled;
    for (size_t i = 0; i < SLOTS; i++) {
        if ((b[AT_DISABLED] & (1 << i)) == 0) {
            enabled.push_back(i);
        }
    }
    if (count == 0 || enabled.size() != count || active == 0 || active > count) {
        return std::nullopt;
    }
    return enabled[active - 1];
}

struct SlotAt {
    size_t x;
    size_t y;
};

// Byte offsets of the X and Y value of `slot`.
SlotAt slot_at(size_t slot, bool xy) {
    if (xy) {
        return {AT_DPI + 2 * slot, AT_DPI + 2 * slot + 1};
    }
    return {AT_DPI + slot, AT_DPI + slot};
}

uint32_t abs_diff(uint32_t a, uint32_t b) {
    return a > b ? a - b : b - a;
}

bool is_mouse(const Interface& i) {
    return i.usage_page == DESKTOP && i.usage == MOUSE;
}

// Sends `05 cmd` padded to the collection's feature length.
bool command(const Channel& ch, size_t len, uint8_t cmd) {
    // Rust panics on a buffer shorter than two bytes.
    if (len < 2) {
        return false;
    }
    std::vector<uint8_t> b(len, 0);
    b[0] = CMD_ID;
    b[1] = cmd;
    return ch.set_feature(b);
}

// Command followed by its `05` reply (libratbag `query_read`).
std::optional<std::vector<uint8_t>> query(const Channel& ch, size_t len, uint8_t cmd) {
    if (!command(ch, len, cmd)) {
        return std::nullopt;
    }
    std::vector<uint8_t> r(len, 0);
    r[0] = CMD_ID;
    if (!ch.get_feature(r) || r[1] != cmd) {
        return std::nullopt;
    }
    return r;
}

} // namespace

const std::span<const Model> MODELS = MODEL_TABLE;

namespace sensor {

uint32_t max_dpi(Sensor self) {
    switch (self) {
    case Sensor::Pmw3360:
        return 12000;
    case Sensor::Pmw3212:
        return 7200;
    case Sensor::Pmw3327:
        return 10200;
    case Sensor::Pmw3389:
        return 16000;
    }
    return 0;
}

uint32_t dpi(Sensor self, uint8_t raw) {
    return (raw + bias(self)) * DPI_STEP;
}

uint8_t raw(Sensor self, uint32_t dpi) {
    const uint32_t d = std::clamp(dpi, DPI_MIN, max_dpi(self));
    return static_cast<uint8_t>(d / DPI_STEP - bias(self));
}

} // namespace sensor

std::optional<std::string> parse_fw(std::span<const uint8_t> r) {
    if (r.size() < FW_AT + FW_LEN) {
        return std::nullopt;
    }
    const auto v = r.subspan(FW_AT, FW_LEN);
    const auto alnum = [](uint8_t c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); };
    if (r[0] != CMD_ID || r[1] != CMD_FIRMWARE || !std::ranges::all_of(v, alnum)) {
        return std::nullopt;
    }
    // ASCII alphanumerics only: `from_utf8_lossy` keeps them as they are.
    return std::string(v.begin(), v.end());
}

std::optional<Config> decode(std::span<const uint8_t> b, uint8_t id, uint8_t cmd) {
    if (b.size() != BLOCK_LEN || b[0] != id || b[1] != cmd || b[AT_WRITE] != 0) {
        return std::nullopt;
    }
    const auto sensor = from_raw(b[AT_SENSOR]);
    if (!sensor) {
        return std::nullopt;
    }
    const uint8_t code = b[AT_RATE] & LOW;
    const auto rate = std::ranges::find_if(RATES, [&](const Rate& r) { return r.code == code; });
    if (rate == RATES.end()) {
        return std::nullopt;
    }
    const bool xy = (b[AT_RATE] & FLAG_XY) != 0;
    const auto slot = active_slot(b);
    if (!slot) {
        return std::nullopt;
    }

    const size_t x = slot_at(*slot, xy).x;
    const uint32_t dpi = sensor::dpi(*sensor, b[x]);
    if (dpi < DPI_MIN || dpi > sensor::max_dpi(*sensor)) {
        return std::nullopt;
    }
    return Config{.sensor = *sensor, .rate_hz = rate->hz, .dpi = dpi, .slot = *slot, .xy = xy};
}

void encode_dpi(std::span<uint8_t> b, const Config& c, uint32_t dpi) {
    const SlotAt at = slot_at(c.slot, c.xy);
    // Rust panics on an index past the block.
    if (at.x >= b.size() || at.y >= b.size()) {
        util::unreachable();
    }
    const uint8_t raw = sensor::raw(c.sensor, dpi);
    b[at.x] = raw;
    b[at.y] = raw;
}

void encode_rate(std::span<uint8_t> b, uint32_t hz) {
    // `min_by_key`: the first of equal distances wins.
    const auto best = std::ranges::min_element(RATES, [&](const Rate& a, const Rate& r) { return abs_diff(a.hz, hz) < abs_diff(r.hz, hz); });
    if (best == RATES.end()) {
        return;
    }
    if (AT_RATE >= b.size()) {
        util::unreachable();
    }
    b[AT_RATE] = static_cast<uint8_t>((b[AT_RATE] & ~LOW) | best->code);
}

bool tail_intact(std::span<const uint8_t> b, size_t config_len) {
    if (TAIL_AT > config_len || config_len > b.size()) {
        return false;
    }
    const auto t = b.subspan(TAIL_AT, config_len - TAIL_AT);
    return std::ranges::any_of(t, [](uint8_t x) { return x != 0; });
}

void seal(std::span<uint8_t> b, uint8_t id, uint8_t cmd, size_t config_len) {
    // Rust panics on a short block or a size below the header.
    if (b.size() <= AT_WRITE || config_len < HEADER_LEN) {
        util::unreachable();
    }
    b[0] = id;
    b[1] = cmd;
    b[AT_WRITE] = static_cast<uint8_t>(config_len - HEADER_LEN);
}

std::optional<std::pair<Sinowealth, hid_link::DeviceInfo>> Sinowealth::open(const Pick& pick) {
    for (uint16_t vid : VIDS) {
        const std::vector<Interface> all = pick.interfaces(vid);
        std::vector<uint16_t> pids;
        for (const Model& m : MODELS) {
            if (m.vid == vid) {
                pids.push_back(m.pid);
            }
        }
        std::ranges::sort(pids);
        pids.erase(std::unique(pids.begin(), pids.end()), pids.end());
        for (uint16_t pid : pids) {
            if (auto d = probe(all, vid, pid)) {
                return d;
            }
        }
    }
    return std::nullopt;
}

std::optional<std::pair<Sinowealth, hid_link::DeviceInfo>> Sinowealth::probe(std::span<const hid_link::Interface> all, uint16_t vid, uint16_t pid) {
    std::vector<const Interface*> ours;
    for (const Interface& i : all) {
        if (i.info.pid == pid) {
            ours.push_back(&i);
        }
    }
    // Keyboards reuse the ids: only a product that is also a mouse.
    if (!std::ranges::any_of(ours, [](const Interface* i) { return is_mouse(*i); })) {
        return std::nullopt;
    }
    std::vector<const Interface*> vendor;
    for (const Interface* i : ours) {
        if (i->usage_page >= VENDOR_PAGE) {
            vendor.push_back(i);
        }
    }
    const auto data_it = std::ranges::find_if(vendor, [](const Interface* i) { return i->feature_len == BLOCK_LEN; });
    if (data_it == vendor.end()) {
        return std::nullopt;
    }
    const Interface& data_if = **data_it;

    // Command collection: the 6-byte report that answers 05 01. Never
    // probe other collections of a device not yet identified.
    std::optional<Channel> cmd;
    size_t cmd_len = 0;
    std::string fw;
    for (const Interface* i : vendor) {
        if (i->feature_len != CMD_LEN) {
            continue;
        }
        auto ch = Channel::open(i->path);
        if (!ch) {
            continue;
        }
        const auto r = query(*ch, i->feature_len, CMD_FIRMWARE);
        auto v = r ? parse_fw(*r) : std::nullopt;
        if (!v) {
            continue;
        }
        cmd = std::move(ch);
        cmd_len = i->feature_len;
        fw = std::move(*v);
        break;
    }
    if (!cmd) {
        return std::nullopt;
    }
    const auto model = std::ranges::find_if(MODELS, [&](const Model& m) { return m.vid == vid && m.pid == pid && m.fw == fw; });
    if (model == MODELS.end()) {
        return std::nullopt;
    }

    auto data = Channel::open(data_if.path);
    if (!data) {
        return std::nullopt;
    }
    Sinowealth d(std::move(*cmd), cmd_len, std::move(*data), CONFIG_IDS[0], *model, std::move(fw), Sensor::Pmw3360, std::nullopt);
    std::optional<Config> c;
    for (uint8_t id : CONFIG_IDS) {
        d.id_ = id;
        if (const auto f = d.fetch()) {
            c = std::get<1>(*f);
            break;
        }
    }
    if (!c) {
        return std::nullopt;
    }
    d.sensor_ = c->sensor;
    return std::pair{std::move(d), data_if.info};
}

std::optional<uint8_t> Sinowealth::config_cmd() const {
    if (model_->profiles <= 1) {
        return CMD_CONFIG[0];
    }
    const auto r = query(cmd_, cmd_len_, CMD_PROFILE);
    // Rust indexes `r[2]`; the command collection is 6 bytes long.
    if (!r || r->size() <= 2 || (*r)[2] == 0) {
        return std::nullopt;
    }
    const size_t index = (*r)[2] - 1;
    if (index >= model_->profiles || index >= CMD_CONFIG.size()) {
        return std::nullopt;
    }
    return CMD_CONFIG[index];
}

std::optional<std::tuple<std::vector<uint8_t>, Config, uint8_t>> Sinowealth::fetch() {
    if (wrote_) {
        const auto elapsed = Clock::now() - *wrote_;
        if (elapsed < SETTLE) {
            std::this_thread::sleep_for(SETTLE - elapsed);
        }
    }
    const auto cmd = config_cmd();
    if (!cmd) {
        return std::nullopt;
    }
    if (!command(cmd_, cmd_len_, *cmd)) {
        return std::nullopt;
    }
    std::vector<uint8_t> b(BLOCK_LEN, 0);
    b[0] = id_;
    if (!data_.get_feature(b)) {
        return std::nullopt;
    }
    const auto c = decode(b, id_, *cmd);
    if (!c) {
        return std::nullopt;
    }
    return std::tuple{std::move(b), *c, *cmd};
}

std::optional<std::tuple<std::vector<uint8_t>, Config, uint8_t>> Sinowealth::fetch_stable() {
    if (!model_->write_len) {
        return std::nullopt;
    }
    const size_t len = *model_->write_len;
    auto a = fetch();
    if (!a) {
        return std::nullopt;
    }
    const auto b = fetch();
    if (!b) {
        return std::nullopt;
    }
    if (std::get<0>(*a) != std::get<0>(*b) || !tail_intact(std::get<0>(*a), len)) {
        return std::nullopt;
    }
    return a;
}

bool Sinowealth::store(std::vector<uint8_t> b, uint8_t cmd) {
    if (!model_->write_len) {
        return false;
    }
    seal(b, id_, cmd, *model_->write_len);
    const bool ok = data_.set_feature(b);
    wrote_ = Clock::now();
    return ok;
}

Ident Sinowealth::ident() {
    Ident id;
    id.name = std::string(model_->name);
    id.firmware = fw_;
    id.protocol = "Sinowealth (experimental)";
    return id;
}

Ability Sinowealth::ability() {
    if (!model_->write_len) {
        return Ability{};
    }
    Ability a;
    a.dpi = dpi_range::Steps{DPI_MIN, sensor::max_dpi(sensor_), DPI_STEP};
    for (const Rate& r : RATES) {
        a.rates.push_back(r.hz);
    }
    return a;
}

std::optional<Reading> Sinowealth::read() {
    const auto f = fetch();
    if (!f) {
        return std::nullopt;
    }
    Reading r;
    r.dpi = std::get<1>(*f).dpi;
    r.rate_hz = std::get<1>(*f).rate_hz;
    return r;
}

bool Sinowealth::set_dpi(uint32_t dpi) {
    if (!model_->write_len) {
        return false;
    }
    auto f = fetch_stable();
    if (!f) {
        return false;
    }
    auto& [b, c, cmd] = *f;
    encode_dpi(b, c, dpi);
    return store(std::move(b), cmd);
}

bool Sinowealth::set_rate(uint32_t hz) {
    if (!model_->write_len) {
        return false;
    }
    auto f = fetch_stable();
    if (!f) {
        return false;
    }
    auto& [b, c, cmd] = *f;
    (void)c;
    encode_rate(b, hz);
    return store(std::move(b), cmd);
}

} // namespace drivers::sinowealth

#ifdef WHISKER_TESTS
#include <cstdio>

#include "devices.hpp"
#include "test.hpp"

namespace {

using namespace drivers::sinowealth;
using Vec = std::vector<uint8_t>;

std::span<const uint8_t> bytes(std::initializer_list<uint8_t> l) {
    return std::span<const uint8_t>(l.begin(), l.size());
}

// Glorious Model O style block: PMW3360, 1000 Hz, stage 2 of 6,
// slots 400/800/1600/3200/6400/12000.
Vec block() {
    Vec b(BLOCK_LEN, 0);
    b[0] = 0x04;
    b[1] = 0x11;
    b[AT_SENSOR] = 0x06;
    b[AT_RATE] = 0x04;
    b[AT_STAGE] = 0x26;
    b[AT_DISABLED] = 0xC0;
    const std::array<uint8_t, 6> st = {3, 7, 15, 31, 63, 119};
    std::ranges::copy(st, b.begin() + AT_DPI);
    b[0x35] = 0x02;
    return b;
}

} // namespace

TEST_CASE("decode_layout") {
    const Config c = util::must(decode(block(), 0x04, 0x11));
    CHECK(c.sensor == Sensor::Pmw3360);
    CHECK_EQ(c.rate_hz, 1000u);
    CHECK_EQ(c.dpi, 800u);
    CHECK_EQ(c.slot, 1u);
    CHECK_EQ(c.xy, false);
}

TEST_CASE("decode_skips_disabled_slots") {
    // Slot 0 off, stage 1 = slot 1.
    Vec b = block();
    b[AT_DISABLED] = 0xC1;
    b[AT_STAGE] = 0x15;
    CHECK_EQ(util::must(decode(b, 0x04, 0x11)).slot, 1u);
}

TEST_CASE("decode_rejects") {
    const auto check = [](auto f) {
        Vec b = block();
        f(b);
        return decode(b, 0x04, 0x11);
    };
    CHECK(!check([](Vec& b) { b[1] = 0x21; }));
    CHECK(!check([](Vec& b) { b[AT_WRITE] = 123; }));
    CHECK(!check([](Vec& b) { b[AT_SENSOR] = 0x02; }));
    CHECK(!check([](Vec& b) { b[AT_RATE] = 0x00; }));
    CHECK(!check([](Vec& b) { b[AT_STAGE] = 0x27; }));
    CHECK(!check([](Vec& b) { b[AT_STAGE] = 0x76; }));
    CHECK(!check([](Vec& b) { b[AT_DPI + 1] = 200; }));
    CHECK(!check([](Vec& b) { b.resize(131); }));
    CHECK(!decode(block(), 0x06, 0x11));
}

TEST_CASE("sensor_encoding") {
    CHECK_EQ(sensor::dpi(Sensor::Pmw3360, 7), 800u);
    CHECK_EQ(sensor::dpi(Sensor::Pmw3389, 8), 800u);
    CHECK_EQ(sensor::raw(Sensor::Pmw3327, 1600), 15);
    CHECK_EQ(sensor::raw(Sensor::Pmw3212, 1600), 16);
    CHECK_EQ(sensor::raw(Sensor::Pmw3212, 50'000), 72);
    CHECK_EQ(sensor::raw(Sensor::Pmw3389, 0), 1);
    CHECK_EQ(sensor::raw(Sensor::Pmw3360, 1650), 15);
}

TEST_CASE("dpi_changes_active_slot_only") {
    Vec b = block();
    const Config c = util::must(decode(b, 0x04, 0x11));
    encode_dpi(b, c, 1200);
    Vec want = block();
    want[AT_DPI + 1] = 11;
    CHECK(b == want);
}

TEST_CASE("dpi_xy_sets_both") {
    Vec b = block();
    b[AT_RATE] |= FLAG_XY;
    const std::array<uint8_t, 4> st = {3, 3, 7, 9};
    std::ranges::copy(st, b.begin() + AT_DPI);
    const Config c = util::must(decode(b, 0x04, 0x11));
    CHECK_EQ(c.dpi, 800u);
    encode_dpi(b, c, 2000);
    CHECK((Vec(b.begin() + AT_DPI, b.begin() + AT_DPI + 4) == Vec{3, 3, 19, 19}));
}

TEST_CASE("rate_keeps_flags") {
    Vec b = block();
    b[AT_RATE] = FLAG_XY | 0x4;
    encode_rate(b, 500);
    CHECK_EQ(b[AT_RATE], 0x83);
    encode_rate(b, 300);
    CHECK_EQ(b[AT_RATE], 0x82);
}

TEST_CASE("zeroed_tail_is_not_written") {
    Vec b = block();
    CHECK(tail_intact(b, 131));
    std::fill(b.begin() + TAIL_AT, b.end(), uint8_t{0});
    CHECK(!tail_intact(b, 131));
    CHECK(!tail_intact(std::span(b).first(10), 131));
}

TEST_CASE("seal_header_only") {
    Vec b = block();
    seal(b, 0x04, 0x11, 131);
    Vec want = block();
    want[AT_WRITE] = 0x7B;
    CHECK(b == want);
    seal(b, 0x04, 0x21, 123);
    CHECK((Vec(b.begin(), b.begin() + 4) == Vec{0x04, 0x21, 0x00, 115}));
}

TEST_CASE("firmware_reply") {
    CHECK(parse_fw(bytes({0x05, 0x01, 'V', '1', '0', '3'})) == std::optional<std::string>("V103"));
    CHECK(parse_fw(bytes({0x05, 0x01, '3', '1', '1', '0'})) == std::optional<std::string>("3110"));
    CHECK(parse_fw(bytes({0x05, 0x01, 0, 0, 0, 0})) == std::nullopt);
    CHECK(parse_fw(bytes({0x05, 0x11, 'V', '1', '0', '3'})) == std::nullopt);
    CHECK(parse_fw(bytes({0x05, 0x01})) == std::nullopt);
}

TEST_CASE("models_unique") {
    for (size_t i = 0; i < MODELS.size(); i++) {
        const Model& a = MODELS[i];
        CHECK(std::ranges::all_of(MODELS.subspan(i + 1), [&](const Model& b) { return !(a.vid == b.vid && a.pid == b.pid && a.fw == b.fw); }));
        CHECK((!a.write_len || *a.write_len > HEADER_LEN));
    }
}

// Every row is in data/mice.toml under this family.
TEST_CASE("catalogue_agrees") {
    for (const Model& m : MODELS) {
        const devices::Model* c = devices::listed_as(m.vid, m.pid, m.name);
        CHECK(c != nullptr);
        if (c == nullptr) {
            std::printf("    %.*s not listed\n", static_cast<int>(m.name.size()), m.name.data());
            continue;
        }
        CHECK_EQ(c->family, devices::Family::Sinowealth);
    }
}
#endif
