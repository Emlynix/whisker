// Razer mice (protocol as documented by OpenRazer). 90-byte feature
// report, report id 0:
//
//    0       1    2..3       4      5     6      7    8..87   88   89
//   status | tid | remaining | proto | size | class | id | args | crc | 0
//   crc = xor of bytes 2..=87; reply status 02 = ok, 01 = busy
#include "drivers/razer.hpp"

#include <algorithm>
#include <chrono>
#include <string>
#include <thread>

#include "util.hpp"

namespace drivers::razer {

namespace {

using hid_link::raw::Channel;

constexpr uint8_t STATUS_OK = 0x02;
constexpr uint8_t STATUS_BUSY = 0x01;
constexpr uint8_t VARSTORE = 0x01;
constexpr std::chrono::milliseconds REPLY_WAIT{30};
constexpr size_t BUSY_RETRIES = 5;
// Transaction ids used by different generations, newest first.
constexpr std::array<uint8_t, 3> TRANSACTION_IDS = {0x1F, 0xFF, 0x3F};
// Bytes 2..=87 of the report carry the checksum; byte 88 holds it.
constexpr size_t CRC_FROM = 2;
constexpr size_t CRC_AT = 88;
constexpr size_t ARGS_AT = 8;

// Report rate codes (= interval in ms).
struct Rate {
    uint32_t hz;
    uint8_t code;
};
constexpr std::array<Rate, 3> RATES = {{{125, 0x08}, {500, 0x02}, {1000, 0x01}}};
const DpiRange DEFAULT_DPI = dpi_range::Steps{100, 16000, 50};

// Rust `String::from_utf8_lossy(b).trim_end_matches('\0').trim()`.
std::string serial_text(std::span<const uint8_t> b) {
    const std::string_view raw(reinterpret_cast<const char*>(b.data()), b.size());
    std::string out;
    for (size_t i = 0; i < raw.size();) {
        utf8::push(out, utf8::next(raw, i));
    }
    while (!out.empty() && out.back() == '\0') {
        out.pop_back();
    }
    return std::string(util::trim(out));
}

} // namespace

std::array<uint8_t, BUF_LEN> request(uint8_t tid, uint8_t class_, uint8_t id, uint8_t size, std::span<const uint8_t> args) {
    std::array<uint8_t, BUF_LEN> b{};
    const std::span<uint8_t> r = std::span(b).subspan(1);
    r[1] = tid;
    r[5] = size;
    r[6] = class_;
    r[7] = id;
    const size_t n = std::min(args.size(), ARGS);
    std::copy_n(args.begin(), n, r.begin() + ARGS_AT);
    r[CRC_AT] = crc(r);
    return b;
}

uint8_t crc(std::span<const uint8_t> r) {
    // Rust panics on a short slice; never read past it.
    if (r.size() < CRC_AT) {
        util::unreachable();
    }
    uint8_t a = 0;
    for (uint8_t v : r.subspan(CRC_FROM, CRC_AT - CRC_FROM)) {
        a ^= v;
    }
    return a;
}

std::expected<std::array<uint8_t, ARGS>, uint8_t> parse_reply(const std::array<uint8_t, BUF_LEN>& b, uint8_t class_, uint8_t id) {
    const std::span<const uint8_t> r = std::span(b).subspan(1);
    if (r[0] != STATUS_OK) {
        return std::unexpected(r[0]);
    }
    if (r[6] != class_ || r[7] != id) {
        return std::unexpected(uint8_t{0});
    }
    std::array<uint8_t, ARGS> a{};
    std::copy_n(r.begin() + ARGS_AT, ARGS, a.begin());
    return a;
}

std::optional<std::pair<Razer, hid_link::DeviceInfo>> Razer::open(const Pick& pick) {
    constexpr uint16_t DESKTOP = 0x01;
    constexpr uint16_t MOUSE = 0x02;
    const std::vector<hid_link::Interface> all = pick.interfaces(VID);

    // Keyboards share the protocol: prefer a product that is also a mouse.
    const auto is_mouse = [&](uint16_t pid) {
        return std::ranges::any_of(all, [&](const hid_link::Interface& i) { return i.info.pid == pid && i.usage_page == DESKTOP && i.usage == MOUSE; });
    };
    std::vector<const hid_link::Interface*> control;
    for (const hid_link::Interface& i : all) {
        if (i.feature_len == BUF_LEN) {
            control.push_back(&i);
        }
    }
    std::ranges::stable_sort(control, [&](const hid_link::Interface* a, const hid_link::Interface* b) { return !is_mouse(a->info.pid) < !is_mouse(b->info.pid); });
    if (control.empty()) {
        return std::nullopt;
    }
    const hid_link::Interface iface = *control.front();

    auto ch = Channel::open(iface.path);
    if (!ch) {
        return std::nullopt;
    }
    Razer d(std::move(*ch), TRANSACTION_IDS[0]);
    const auto tid = std::ranges::find_if(TRANSACTION_IDS, [&](uint8_t t) {
        d.tid_ = t;
        return d.call(0x00, 0x81, 2, {}).has_value();
    });
    if (tid == TRANSACTION_IDS.end()) {
        return std::nullopt;
    }
    d.tid_ = *tid;
    return std::pair{std::move(d), iface.info};
}

std::expected<std::array<uint8_t, ARGS>, uint8_t> Razer::call(uint8_t class_, uint8_t id, uint8_t size, std::span<const uint8_t> args) const {
    const auto req = request(tid_, class_, id, size, args);
    if (!ch_.set_feature(req)) {
        return std::unexpected(uint8_t{0});
    }
    for (size_t k = 0; k < BUSY_RETRIES; k++) {
        std::this_thread::sleep_for(REPLY_WAIT);
        std::array<uint8_t, BUF_LEN> buf{};
        if (!ch_.get_feature(buf)) {
            return std::unexpected(uint8_t{0});
        }
        auto reply = parse_reply(buf, class_, id);
        if (!reply && reply.error() == STATUS_BUSY) {
            continue;
        }
        return reply;
    }
    return std::unexpected(STATUS_BUSY);
}

Ident Razer::ident() {
    Ident id;
    id.protocol = "Razer";
    if (const auto a = call(0x00, 0x81, 2, {})) {
        id.firmware = util::format("v%u.%02u", static_cast<unsigned>((*a)[0]), static_cast<unsigned>((*a)[1]));
    }
    if (const auto a = call(0x00, 0x82, 0x16, {})) {
        id.serial = serial_text(std::span(*a).first(0x16));
    }
    return id;
}

Ability Razer::ability() {
    Ability a;
    a.dpi = DEFAULT_DPI;
    for (const Rate& r : RATES) {
        a.rates.push_back(r.hz);
    }
    a.battery = call(0x07, 0x80, 2, {}).has_value();
    a.stages = std::nullopt;
    return a;
}

std::optional<Reading> Razer::read() {
    const std::array<uint8_t, 1> store = {VARSTORE};
    const auto dpi = call(0x04, 0x85, 7, store);
    if (!dpi) {
        return std::nullopt;
    }
    Reading r;
    r.dpi = static_cast<uint32_t>(((*dpi)[1] << 8) | (*dpi)[2]);

    if (const auto a = call(0x00, 0x85, 1, {})) {
        const auto it = std::ranges::find_if(RATES, [&](const auto& rate) { return rate.code == (*a)[0]; });
        r.rate_hz = it != RATES.end() ? std::optional<uint32_t>(it->hz) : std::nullopt;
    }
    if (const auto a = call(0x07, 0x80, 2, {})) {
        r.battery = static_cast<uint8_t>((static_cast<uint32_t>((*a)[1]) * 100 + 127) / 255);
        const auto c = call(0x07, 0x84, 2, {});
        r.charging = c.has_value() && (*c)[1] != 0;
    }
    return r;
}

bool Razer::set_dpi(uint32_t dpi) {
    const auto v = static_cast<uint16_t>(std::min<uint32_t>(dpi, UINT16_MAX));
    const auto hi = static_cast<uint8_t>(v >> 8);
    const auto lo = static_cast<uint8_t>(v);
    const std::array<uint8_t, 7> args = {VARSTORE, hi, lo, hi, lo, 0, 0};
    return call(0x04, 0x05, 7, args).has_value();
}

bool Razer::set_rate(uint32_t hz) {
    // Nearest supported rate; the first wins a tie.
    const auto dist = [&](const Rate& r) { return r.hz > hz ? r.hz - hz : hz - r.hz; };
    const auto best = std::ranges::min_element(RATES, [&](const auto& a, const auto& b) { return dist(a) < dist(b); });
    if (best == RATES.end()) {
        return false;
    }
    const std::array<uint8_t, 1> args = {best->code};
    return call(0x00, 0x05, 1, args).has_value();
}

} // namespace drivers::razer

#ifdef WHISKER_TESTS
#include "test.hpp"

namespace {

using namespace drivers::razer;

std::vector<uint8_t> vec(std::span<const uint8_t> s) {
    return {s.begin(), s.end()};
}

} // namespace

TEST_CASE("request_crc_and_layout") {
    // Set DPI 800 with transaction id 0x1F.
    const std::array<uint8_t, 7> args = {0x01, 0x03, 0x20, 0x03, 0x20, 0, 0};
    const auto b = request(0x1F, 0x04, 0x05, 7, args);
    CHECK((vec(std::span(b).first(11)) == std::vector<uint8_t>{0x00, 0x00, 0x1F, 0, 0, 0, 7, 0x04, 0x05, 0x01, 0x03}));
    const int expect = 7 ^ 0x04 ^ 0x05 ^ 0x01 ^ 0x03 ^ 0x20 ^ 0x03 ^ 0x20;
    CHECK_EQ(b[89], expect);
}

TEST_CASE("reply_status_and_match") {
    const std::array<uint8_t, 2> args = {1, 2};
    auto b = request(0x1F, 0x00, 0x81, 2, args);
    b[1] = STATUS_OK;
    const auto ok = parse_reply(b, 0x00, 0x81);
    CHECK((ok.has_value() && vec(std::span(*ok).first(2)) == std::vector<uint8_t>{1, 2}));
    CHECK(parse_reply(b, 0x07, 0x80) == std::unexpected(uint8_t{0}));
    b[1] = STATUS_BUSY;
    CHECK(parse_reply(b, 0x00, 0x81) == std::unexpected(STATUS_BUSY));
}
#endif
