// Wire format of the Lionel mouse configuration channel.
//
// Recovered from the vendor app (`LIONEL BLACK.exe`). Every message is a
// 33-byte HID feature report on usage page 0xFF00:
//
//    0     1     2     3     4     5      6     7 ..
//   +-----+-----+-----+-----+-----+------+-----+---------------+
//   | 0C  | 01  | cmd | 00  | seq | 01   | len | data[len]     |
//   +-----+-----+-----+-----+-----+------+-----+---------------+
//
// Status is read by writing `cmd = 0x20` and reading the report back.
// Pure code only: no I/O here.
#include "protocol.hpp"

#include <algorithm>
#include <atomic>
#include <bit>

#include "protocol/internal.hpp"
#include "util.hpp"

namespace protocol {

namespace {

constexpr uint8_t TARGET_DEVICE = 0x01;
constexpr uint8_t CHUNK_SINGLE = 0x01;
constexpr size_t DATA_OFFSET = 7;

constexpr uint8_t CMD_DPI = 0x05;
constexpr uint8_t CMD_POLLING = 0x07;
constexpr uint8_t CMD_STATUS = 0x20;

constexpr uint8_t DPI_PAYLOAD_LEN = 0x12;
constexpr std::array<uint8_t, 4> STATUS_SIGNATURE = {'M', '0', '2', '2'};
constexpr uint32_t DPI_UNIT = 50;
// Sensor assumed until the mouse reports one (White Shark Lionel).
constexpr uint8_t DEFAULT_SENSOR = 0x25;

// Sensor of the connected mouse; picks the DPI table.
std::atomic<uint8_t> CURRENT_SENSOR{DEFAULT_SENSOR};

// Report interval in milliseconds, which is what the firmware expects.
uint8_t interval_ms(PollingRate self) {
    return static_cast<uint8_t>(1000 / polling_rate::hz(self));
}

} // namespace

void set_sensor(uint8_t id) {
    if (std::ranges::any_of(SENSORS, [&](const Sensor& s) { return s.id == id; })) {
        CURRENT_SENSOR.store(id, std::memory_order_relaxed);
    }
}

const Sensor& sensor() {
    const uint8_t id = CURRENT_SENSOR.load(std::memory_order_relaxed);
    const auto it = std::ranges::find_if(SENSORS, [&](const Sensor& s) { return s.id == id; });
    return it != SENSORS.end() ? *it : SENSORS[0];
}

size_t dpi_steps() {
    return sensor().values.size();
}

uint32_t dpi_of(size_t index) {
    const auto v = sensor().values;
    return static_cast<uint32_t>(v[std::min(index, v.size() - 1)]) * DPI_UNIT;
}

uint32_t polling_rate::hz(PollingRate self) {
    switch (self) {
    case PollingRate::Hz125:
        return 125;
    case PollingRate::Hz250:
        return 250;
    case PollingRate::Hz500:
        return 500;
    case PollingRate::Hz1000:
        return 1000;
    }
    util::unreachable();
}

std::array<uint8_t, REPORT_LEN> frame(uint8_t cmd, uint8_t seq, std::span<const uint8_t> data) {
    std::array<uint8_t, REPORT_LEN> f{};
    f[0] = REPORT_ID;
    f[1] = TARGET_DEVICE;
    f[2] = cmd;
    f[4] = seq;

    if (data.empty()) {
        return f;
    }

    // Rust panics on a slice past the frame; never write outside it.
    if (data.size() > REPORT_LEN - DATA_OFFSET) {
        util::unreachable();
    }
    f[5] = CHUNK_SINGLE;
    f[6] = static_cast<uint8_t>(data.size());
    std::ranges::copy(data, f.begin() + DATA_OFFSET);
    return f;
}

std::array<uint8_t, REPORT_LEN> status_request(uint8_t seq) {
    return frame(CMD_STATUS, seq, {});
}

std::array<uint8_t, REPORT_LEN> polling_frame(PollingRate rate, uint8_t seq) {
    const std::array<uint8_t, 1> d = {interval_ms(rate)};
    return frame(CMD_POLLING, seq, d);
}

std::array<uint8_t, REPORT_LEN> dpi_frame(const DpiConfig& cfg, uint8_t seq) {
    std::array<uint8_t, DPI_PAYLOAD_LEN> data{};
    const auto count = static_cast<uint8_t>(std::popcount(cfg.enabled));

    data[0] = static_cast<uint8_t>((static_cast<uint8_t>(static_cast<uint8_t>(cfg.active) + 1) << 4) | (count & 0x0F));
    data[1] = cfg.enabled;

    const Sensor& s = sensor();
    for (size_t i = 0; i < cfg.stages.size(); i++) {
        const auto index = static_cast<uint16_t>(std::min(cfg.stages[i], s.values.size() - 1));
        const auto code = static_cast<uint16_t>(s.first_code + index);
        data[2 + i * 2] = static_cast<uint8_t>(code);
        data[3 + i * 2] = static_cast<uint8_t>(code >> 8);
    }

    return frame(CMD_DPI, seq, data);
}

// ---- lighting and other settings (see docs/protocol.md) ---------------------
// A wireless mouse picks these up when it wakes, i.e. on the next movement.

uint8_t effect::id(Effect self) {
    return static_cast<uint8_t>(self);
}

std::optional<Effect> effect::from_id(uint8_t id) {
    const auto it = std::ranges::find_if(ALL, [&](Effect e) { return effect::id(e) == id; });
    if (it == ALL.end()) {
        return std::nullopt;
    }
    return *it;
}

bool effect::has_speed(Effect self) {
    return !(self == Effect::Off || self == Effect::Steady || self == Effect::ColorfulSteady);
}

namespace {

constexpr uint8_t CMD_DPI_COLORS = 0x06;
constexpr uint8_t CMD_LIGHTING = 0x08;
constexpr uint8_t CMD_LOD = 0x09;
constexpr uint8_t CMD_DEBOUNCE = 0x0A;
constexpr uint8_t CMD_POWER = 0x0B;

void push_rgb(std::vector<uint8_t>& out, uint32_t c) {
    out.insert(out.end(), {static_cast<uint8_t>(c >> 16), static_cast<uint8_t>(c >> 8), static_cast<uint8_t>(c)});
}

} // namespace

std::array<uint8_t, REPORT_LEN> lighting_frame(const Lighting& l, uint8_t seq) {
    const uint8_t b = std::clamp<uint8_t>(l.brightness, 1, BRIGHTNESS_MAX);
    const uint8_t s = std::clamp<uint8_t>(l.speed, 1, SPEED_MAX);
    std::vector<uint8_t> d = {effect::id(l.effect), static_cast<uint8_t>((b << 4) | s)};

    switch (l.effect) {
    case Effect::Streaming:
        d.push_back(static_cast<uint8_t>(l.direction));
        break;
    case Effect::Steady:
        push_rgb(d, l.steady);
        break;
    case Effect::Breathing: {
        // Non-black colors, at most BREATHING_MAX.
        std::vector<uint32_t> colors;
        for (uint32_t c : l.breathing) {
            if (colors.size() == BREATHING_MAX) {
                break;
            }
            if (c != 0) {
                colors.push_back(c);
            }
        }
        d.push_back(static_cast<uint8_t>(colors.size()));
        for (uint32_t c : colors) {
            push_rgb(d, c);
        }
        break;
    }
    case Effect::ColorfulSteady:
        for (uint32_t c : l.colorful) {
            push_rgb(d, c);
        }
        break;
    default:
        break;
    }
    return frame(CMD_LIGHTING, seq, d);
}

std::array<uint8_t, REPORT_LEN> dpi_colors_frame(const std::array<uint32_t, DPI_COLOR_SLOTS>& colors, uint8_t seq) {
    std::vector<uint8_t> d;
    d.reserve(DPI_COLOR_SLOTS * 3);
    for (uint32_t c : colors) {
        push_rgb(d, c);
    }
    return frame(CMD_DPI_COLORS, seq, d);
}

std::array<uint8_t, REPORT_LEN> debounce_frame(uint8_t ms, uint8_t seq) {
    const std::array<uint8_t, 1> d = {ms};
    return frame(CMD_DEBOUNCE, seq, d);
}

std::array<uint8_t, REPORT_LEN> lod_frame(Lod lod, uint8_t seq) {
    const std::array<uint8_t, 2> d = {static_cast<uint8_t>(lod), 0};
    return frame(CMD_LOD, seq, d);
}

std::array<uint8_t, REPORT_LEN> power_frame(const Power& p, uint8_t seq) {
    const std::array<uint8_t, 2> d = {p.sleep_min, static_cast<uint8_t>(p.dark_while_moving)};
    return frame(CMD_POWER, seq, d);
}

std::optional<Status> parse_status(std::span<const uint8_t> r) {
    if (r.size() < 0x16 || r[0] != REPORT_ID || r[2] != CMD_STATUS || r[3] != 0) {
        return std::nullopt;
    }
    if (!std::ranges::equal(r.subspan(8, 4), STATUS_SIGNATURE)) {
        return std::nullopt;
    }

    Charge charge = Charge::Discharging;
    if (r[0x13] == 1) {
        charge = Charge::Charging;
    } else if (r[0x13] == 2) {
        charge = Charge::Full;
    }
    const uint8_t battery = charge == Charge::Full ? 100 : std::min<uint8_t>(r[0x12], 100);
    const size_t active_stage = std::min(util::saturating_sub<size_t>(r[0x10] >> 4, 1), STAGE_COUNT - 1);

    std::array<uint8_t, REPORT_LEN> raw{};
    const size_t n = std::min(r.size(), REPORT_LEN);
    std::copy_n(r.begin(), n, raw.begin());
    return Status{battery, charge, active_stage, r[0x0F], raw};
}

} // namespace protocol

#ifdef WHISKER_TESTS
#include <charconv>
#include <string_view>

#include "test.hpp"

namespace {

using namespace protocol;

// Live reply captured from the user's mouse (60 %, stage 2 of 6, PAW3325).
constexpr std::string_view CAPTURED = "0c 01 20 00 00 01 10 00 4d 30 32 32 25 01 00 25 26 ff 3c 00 ff 00 00 00 37 f8 60 38 ff c7 67 09 6d";

std::vector<uint8_t> hex(std::string_view s) {
    std::vector<uint8_t> out;
    for (std::string_view b : util::split(s, ' ')) {
        uint8_t v = 0;
        if (std::from_chars(b.data(), b.data() + b.size(), v, 16).ec != std::errc{}) {
            util::unreachable();
        }
        out.push_back(v);
    }
    return out;
}

std::vector<uint8_t> vec(std::span<const uint8_t> s) {
    return {s.begin(), s.end()};
}

std::vector<uint8_t> data(const std::array<uint8_t, REPORT_LEN>& f) {
    return vec(std::span(f).subspan(DATA_OFFSET, f[6]));
}

} // namespace

TEST_CASE("parses_captured_status") {
    const Status s = util::must(parse_status(hex(CAPTURED)));
    CHECK_EQ(s.battery, 60);
    CHECK_EQ(s.charge, Charge::Discharging);
    CHECK_EQ(s.active_stage, 1u);
    CHECK_EQ(s.sensor, 0x25);
    CHECK(vec(s.raw) == hex(CAPTURED));
}

TEST_CASE("rejects_missing_signature") {
    auto r = hex(CAPTURED);
    r[8] = 0;
    CHECK(!parse_status(r).has_value());
}

TEST_CASE("full_charge_reads_100") {
    auto r = hex(CAPTURED);
    r[0x13] = 2;
    CHECK_EQ(util::must(parse_status(r)).battery, 100);
}

TEST_CASE("dpi_frame_matches_verified_capture") {
    // Frame sent and accepted by the mouse during protocol verification.
    const DpiConfig cfg{{6, 12, 22, 30, 51, 58}, 0x3F, 1};
    const auto expected = hex("0c 01 05 00 00 01 12 26 3f 07 00 0d 00 17 00 1f 00 34 00 3b 00 00 00 00 00 00 00 00 00 00 00 00 00");
    CHECK(vec(dpi_frame(cfg, 0)) == expected);
}

TEST_CASE("polling_frame_uses_interval") {
    const auto f = polling_frame(PollingRate::Hz1000, 1);
    CHECK((vec(std::span(f).first(8)) == std::vector<uint8_t>{0x0c, 0x01, 0x07, 0x00, 0x01, 0x01, 0x01, 0x01}));
    CHECK_EQ(polling_frame(PollingRate::Hz125, 0)[7], 8);
}

TEST_CASE("steady_matches_live_test") {
    // Sent to the mouse: it turned green after waking up.
    Lighting l;
    l.effect = Effect::Steady;
    l.brightness = 4;
    l.speed = 1;
    l.steady = 0x00FF00;
    const auto f = lighting_frame(l, 0);
    CHECK_EQ(f[2], 0x08);
    CHECK((data(f) == std::vector<uint8_t>{0x03, 0x41, 0x00, 0xFF, 0x00}));
}

TEST_CASE("streaming_carries_direction") {
    Lighting l;
    l.effect = Effect::Streaming;
    l.brightness = 2;
    l.speed = 2;
    l.direction = Direction::Reverse;
    CHECK((data(lighting_frame(l, 0)) == std::vector<uint8_t>{0x01, 0x22, 0x01}));
}

TEST_CASE("breathing_packs_colors") {
    // Spec example: red + blue, brightness 4, speed 2.
    Lighting l;
    l.effect = Effect::Breathing;
    l.brightness = 4;
    l.speed = 2;
    l.breathing = {0xFF0000, 0x0000FF};
    CHECK((data(lighting_frame(l, 0)) == std::vector<uint8_t>{0x02, 0x42, 0x02, 0xFF, 0, 0, 0, 0, 0xFF}));
}

TEST_CASE("breathing_caps_at_seven_colors") {
    Lighting l;
    l.effect = Effect::Breathing;
    l.breathing = std::vector<uint32_t>(9, 0x111111);
    const auto f = lighting_frame(l, 0);
    CHECK_EQ(static_cast<size_t>(f[6]), size_t{3 + 3 * 7});
    CHECK_EQ(f[DATA_OFFSET + 2], 7);
}

TEST_CASE("dpi_colors_frame_layout") {
    std::array<uint32_t, DPI_COLOR_SLOTS> c{};
    c[0] = 0xFF0000;
    c[1] = 0x00FF00;
    const auto f = dpi_colors_frame(c, 0);
    CHECK_EQ(f[2], 0x06);
    CHECK_EQ(f[6], 0x18);
    CHECK((vec(std::span(f).subspan(7, 6)) == std::vector<uint8_t>{0xFF, 0, 0, 0, 0xFF, 0}));
}

TEST_CASE("single_value_frames") {
    CHECK(data(debounce_frame(12, 0)) == std::vector<uint8_t>{12});
    CHECK_EQ(debounce_frame(12, 0)[2], 0x0A);
    CHECK((data(lod_frame(Lod::Mm2, 0)) == std::vector<uint8_t>{2, 0}));
    CHECK_EQ(lod_frame(Lod::Mm1, 0)[7], 1);
    const Power p{6, true};
    CHECK_EQ(power_frame(p, 0)[2], 0x0B);
    CHECK((data(power_frame(p, 0)) == std::vector<uint8_t>{6, 1}));
}

TEST_CASE("sensor_tables_match_vendor_app") {
    // Spot checks against the emulated vendor tables.
    const auto get = [](uint8_t id) -> const Sensor& {
        const auto it = std::ranges::find_if(SENSORS, [&](const Sensor& s) { return s.id == id; });
        if (it == SENSORS.end()) {
            util::unreachable();
        }
        return *it;
    };
    CHECK_EQ(get(0x25).values.size(), size_t{59});
    CHECK_EQ(get(0x25).first_code, 1);
    CHECK_EQ(static_cast<uint32_t>(get(0x95).values.back()) * DPI_UNIT, 26000u);
    CHECK_EQ(get(0x04).first_code, 0);
    CHECK_EQ(get(0x04).values[0], 2);
    CHECK_EQ(get(0x70).values.size(), size_t{290});
}

TEST_CASE("dpi_table_bounds") {
    CHECK_EQ(dpi_of(0), 200u);
    CHECK_EQ(dpi_of(58), 10000u);
}
#endif
