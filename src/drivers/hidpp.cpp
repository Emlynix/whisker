// Logitech HID++ 2.0 (Lightspeed, Bolt, Unifying receivers and cable).
// Spec background: Solaar / libratbag docs.
//
//   long report (20 B):  11 | device | feature index | fn<<4 | sw | params[16]
//   error:               11 | device | FF | feature index | fn<<4|sw | code
//
// Feature indexes are per device and looked up through the root feature.
#include "drivers/hidpp.hpp"

#include <algorithm>
#include <chrono>
#include <string>

#include "util.hpp"

namespace drivers::hidpp {

namespace {

using hid_link::raw::Channel;

constexpr uint8_t REPORT_SHORT = 0x10;
constexpr uint8_t REPORT_LONG = 0x11;
constexpr size_t PARAMS = 16;
constexpr uint8_t SW_ID = 0x0A;
constexpr uint8_t DIRECT = 0xFF;
constexpr uint8_t ERROR_IDX = 0xFF;
constexpr uint8_t HIDPP10_ERROR = 0x8F;
constexpr uint16_t VENDOR_PAGE = 0xFF00;
constexpr uint16_t USAGE_LONG = 0x02;
constexpr std::chrono::milliseconds TIMEOUT{300};
constexpr uint8_t PING_DATA = 0x5A;
// DeviceName.getDeviceType kinds that are pointing devices:
// 3 mouse, 4 trackpad, 5 trackball.
constexpr std::array<uint8_t, 3> POINTER_KINDS = {3, 4, 5};
constexpr std::array<uint8_t, 7> DEVICE_SLOTS = {DIRECT, 1, 2, 3, 4, 5, 6};

constexpr uint8_t ROOT = 0x00;
constexpr uint16_t F_FW = 0x0003;
constexpr uint16_t F_NAME = 0x0005;
// x0003 getFwInfo: entity type in the low nibble; 0 = main application.
constexpr uint8_t FW_TYPE_MASK = 0x0F;
constexpr uint8_t FW_MAIN = 0;
// Entities to ask when getDeviceInfo does not answer.
constexpr uint8_t FW_ENTITIES = 1;
// Real devices have 2–4 firmware entities (bootloader, app, radio…).
constexpr uint8_t FW_MAX_ENTITIES = 8;
constexpr uint16_t F_BATTERY_LEVEL = 0x1000;
constexpr uint16_t F_BATTERY_VOLTAGE = 0x1001;
constexpr uint16_t F_BATTERY_UNIFIED = 0x1004;
constexpr uint16_t F_DPI = 0x2201;
constexpr uint16_t F_RATE = 0x8060;

// What a paired device is, by DeviceName.getDeviceType.
enum class Fit {
    Pointer,
    // No device type feature: can't tell, usable only as a fallback.
    Unknown,
    // Keyboard, numpad, remote…: never driven.
    Other,
};

Fit fit(std::optional<uint8_t> kind) {
    if (!kind) {
        return Fit::Unknown;
    }
    if (std::ranges::find(POINTER_KINDS, *kind) != POINTER_KINDS.end()) {
        return Fit::Pointer;
    }
    return Fit::Other;
}

// Rust `String::from_utf8_lossy(b).trim()`.
std::string lossy_trim(std::span<const uint8_t> b) {
    const std::string_view raw(reinterpret_cast<const char*>(b.data()), b.size());
    std::string out;
    for (size_t i = 0; i < raw.size();) {
        utf8::push(out, utf8::next(raw, i));
    }
    return std::string(util::trim(out));
}

// First byte of a reply, if any (Rust `p.first().copied()`).
std::optional<uint8_t> first(const std::optional<std::vector<uint8_t>>& p) {
    if (!p || p->empty()) {
        return std::nullopt;
    }
    return p->front();
}

// "RQM 17.01 build 0019" from a getFwInfo reply of the main
// application; `None` for a bootloader or hardware entity.
std::optional<std::string> main_firmware(std::span<const uint8_t> p) {
    if (p.size() < 8 || (p[0] & FW_TYPE_MASK) != FW_MAIN) {
        return std::nullopt;
    }
    const std::string prefix = lossy_trim(p.subspan(1, 3));
    return util::format("%s %02X.%02X build %02X%02X", prefix.c_str(), p[4], p[5], p[6], p[7]);
}

} // namespace

std::array<uint8_t, LONG_LEN> request(uint8_t device, uint8_t feature, uint8_t func, std::span<const uint8_t> params) {
    std::array<uint8_t, LONG_LEN> f{};
    f[0] = REPORT_LONG;
    f[1] = device;
    f[2] = feature;
    f[3] = static_cast<uint8_t>((func << 4) | SW_ID);
    const size_t n = std::min(params.size(), PARAMS);
    std::copy_n(params.begin(), n, f.begin() + 4);
    return f;
}

std::optional<std::expected<std::vector<uint8_t>, uint8_t>> parse_reply(std::span<const uint8_t> r, uint8_t device, uint8_t feature,
                                                                        uint8_t func) {
    using Reply = std::expected<std::vector<uint8_t>, uint8_t>;
    if (r.size() < 5 || !(r[0] == REPORT_LONG || r[0] == REPORT_SHORT) || r[1] != device) {
        return std::nullopt;
    }
    const auto tag = static_cast<uint8_t>((func << 4) | SW_ID);
    if (r[2] == ERROR_IDX && r[3] == feature && r[4] == tag) {
        return Reply(std::unexpected(r.size() > 5 ? r[5] : uint8_t{0}));
    }
    if (r[2] == HIDPP10_ERROR) {
        return Reply(std::unexpected(r[4]));
    }
    if (r[2] == feature && r[3] == tag) {
        return Reply(std::vector<uint8_t>(r.begin() + 4, r.end()));
    }
    return std::nullopt;
}

std::optional<DpiRange> parse_dpi_list(std::span<const uint8_t> b) {
    constexpr uint16_t STEP_MARK = 0xE000;

    // Big-endian u16s up to the first 0.
    std::vector<uint16_t> vals;
    for (size_t k = 0; k + 1 < b.size(); k += 2) {
        const auto v = static_cast<uint16_t>((b[k] << 8) | b[k + 1]);
        if (v == 0) {
            break;
        }
        vals.push_back(v);
    }

    if (vals.size() >= 3) {
        const uint16_t min = vals[0];
        const uint16_t step = vals[1];
        const uint16_t max = vals[2];
        if ((step & STEP_MARK) == STEP_MARK) {
            return dpi_range::Steps{min, max, static_cast<uint32_t>(step & ~STEP_MARK)};
        }
    }

    std::vector<uint32_t> list;
    for (uint16_t v : vals) {
        if ((v & STEP_MARK) != STEP_MARK) {
            list.push_back(v);
        }
    }
    if (list.empty()) {
        return std::nullopt;
    }
    return dpi_range::List{std::move(list)};
}

std::vector<uint32_t> parse_rates(uint8_t mask) {
    std::vector<uint32_t> hz;
    for (uint32_t n = 0; n < 8; n++) {
        if ((mask & (1u << n)) != 0) {
            hz.push_back(1000 / (n + 1));
        }
    }
    std::ranges::sort(hz);
    const auto dup = std::ranges::unique(hz);
    hz.erase(dup.begin(), dup.end());
    return hz;
}

std::optional<std::pair<Hidpp, hid_link::DeviceInfo>> Hidpp::open(const Pick& pick) {
    std::optional<std::pair<Hidpp, hid_link::DeviceInfo>> fallback;

    for (const hid_link::Interface& iface : pick.interfaces(VID)) {
        if (!(iface.usage_page == VENDOR_PAGE && iface.usage == USAGE_LONG && iface.output_len >= LONG_LEN)) {
            continue;
        }

        for (uint8_t dev : DEVICE_SLOTS) {
            auto ch = Channel::open(iface.path);
            if (!ch) {
                break;
            }
            Hidpp d(std::move(*ch), dev, {});
            if (!d.ping()) {
                continue;
            }
            switch (fit(d.kind())) {
            case Fit::Pointer:
                return std::pair{std::move(d), iface.info};
            case Fit::Unknown:
                if (!fallback) {
                    fallback.emplace(std::move(d), iface.info);
                }
                break;
            case Fit::Other:
                break;
            }
        }
    }
    return fallback;
}

std::optional<uint8_t> Hidpp::kind() {
    const auto f = feature(F_NAME);
    if (!f) {
        return std::nullopt;
    }
    return first(call(*f, 2, {}));
}

std::optional<std::vector<uint8_t>> Hidpp::call(uint8_t feature, uint8_t func, std::span<const uint8_t> params) const {
    const auto req = request(device_, feature, func, params);
    if (!ch_.write(req, TIMEOUT)) {
        return std::nullopt;
    }
    const uint8_t dev = device_;
    auto reply = ch_.read_until(LONG_LEN, TIMEOUT, [&](std::span<const uint8_t> r) { return parse_reply(r, dev, feature, func); });
    if (!reply || !reply->has_value()) {
        return std::nullopt;
    }
    return std::move(**reply);
}

bool Hidpp::ping() const {
    const std::array<uint8_t, 3> params = {0, 0, PING_DATA};
    const auto major = first(call(ROOT, 1, params));
    return major && *major >= 2;
}

std::optional<uint8_t> Hidpp::feature(uint16_t id) {
    if (const auto it = features_.find(id); it != features_.end()) {
        return util::filter(std::optional<uint8_t>(it->second), [](uint8_t i) { return i != 0; });
    }
    const std::array<uint8_t, 2> be = {static_cast<uint8_t>(id >> 8), static_cast<uint8_t>(id)};
    const auto idx = first(call(ROOT, 0, be));
    if (!idx) {
        return std::nullopt;
    }
    features_[id] = *idx;
    return util::filter(idx, [](uint8_t i) { return i != 0; });
}

Ident Hidpp::ident() {
    Ident id;
    id.protocol = "Logitech HID++ 2.0";

    if (const auto f = feature(F_NAME)) {
        const size_t len = first(call(*f, 0, {})).value_or(0);
        std::vector<uint8_t> name;
        while (name.size() < len) {
            const std::array<uint8_t, 1> at = {static_cast<uint8_t>(name.size())};
            const auto chunk = call(*f, 1, at);
            if (!chunk) {
                break;
            }
            // Up to the bytes still missing, stopping at a 0.
            const size_t want = len - name.size();
            for (size_t k = 0; k < chunk->size() && k < want; k++) {
                if ((*chunk)[k] == 0) {
                    break;
                }
                name.push_back((*chunk)[k]);
            }
            if (!chunk->empty() && chunk->front() == 0) {
                break;
            }
            // Not in Rust: an empty chunk would ask the same offset forever.
            if (chunk->empty()) {
                break;
            }
        }
        id.name = lossy_trim(name);
    }

    if (const auto f = feature(F_FW)) {
        // Entity 0 may be the bootloader (M705: "BOT"): find the application.
        // The count comes from the device: cap it, each silent entity costs a timeout.
        const uint8_t count = std::min(first(call(*f, 0, {})).value_or(FW_ENTITIES), FW_MAX_ENTITIES);
        for (uint8_t e = 0; e < count; e++) {
            const std::array<uint8_t, 1> entity = {e};
            const auto p = call(*f, 1, entity);
            if (!p) {
                continue;
            }
            if (auto fw = main_firmware(*p)) {
                id.firmware = std::move(*fw);
                break;
            }
        }
    }
    return id;
}

Ability Hidpp::ability() {
    Ability a;
    if (const auto f = feature(F_DPI)) {
        const std::array<uint8_t, 1> sensor = {0};
        const auto p = call(*f, 1, sensor);
        if (p) {
            a.dpi = parse_dpi_list(p->empty() ? std::span<const uint8_t>{} : std::span<const uint8_t>(*p).subspan(1));
        }
    }
    if (const auto f = feature(F_RATE)) {
        const auto mask = first(call(*f, 0, {}));
        a.rates = mask ? parse_rates(*mask) : std::vector<uint32_t>{};
    }
    a.battery = std::ranges::any_of(std::array{F_BATTERY_UNIFIED, F_BATTERY_LEVEL, F_BATTERY_VOLTAGE},
                                    [&](uint16_t f) { return feature(f).has_value(); });
    return a;
}

std::optional<Reading> Hidpp::read() {
    if (!ping()) {
        return std::nullopt;
    }
    Reading r;

    // Replies shorter than 3 bytes carry no battery data.
    const auto at_least_3 = [](const std::optional<std::vector<uint8_t>>& p) { return p && p->size() >= 3; };
    if (const auto f = feature(F_BATTERY_UNIFIED)) {
        const auto p = call(*f, 1, {});
        if (at_least_3(p)) {
            const auto& v = *p;
            r.battery = std::min<uint8_t>(v[0], 100);
            r.charging = v[2] >= 1 && v[2] <= 3;
        }
    } else if (const auto f2 = feature(F_BATTERY_LEVEL)) {
        const auto p = call(*f2, 0, {});
        if (at_least_3(p)) {
            const auto& v = *p;
            r.battery = std::min<uint8_t>(v[0], 100);
            r.charging = v[2] >= 1 && v[2] <= 4;
            r.battery_approx = true;
        }
    } else if (const auto f3 = feature(F_BATTERY_VOLTAGE)) {
        const auto p = call(*f3, 0, {});
        if (at_least_3(p)) {
            constexpr uint8_t CHARGING_BIT = 0x80;
            const auto& v = *p;
            const auto mv = static_cast<uint16_t>((v[0] << 8) | v[1]);
            r.battery = percent_from_mv(mv);
            r.charging = (v[2] & CHARGING_BIT) != 0;
            r.battery_approx = true;
        }
    }

    if (const auto f = feature(F_DPI)) {
        const std::array<uint8_t, 1> sensor = {0};
        const auto p = call(*f, 2, sensor);
        if (at_least_3(p)) {
            r.dpi = static_cast<uint32_t>(((*p)[1] << 8) | (*p)[2]);
        }
    }
    if (const auto f = feature(F_RATE)) {
        const auto ms = first(call(*f, 1, {}));
        if (ms && *ms > 0) {
            r.rate_hz = 1000 / static_cast<uint32_t>(*ms);
        }
    }
    return r;
}

bool Hidpp::set_dpi(uint32_t dpi) {
    const auto f = feature(F_DPI);
    if (!f) {
        return false;
    }
    const auto v = static_cast<uint16_t>(std::min<uint32_t>(dpi, UINT16_MAX));
    const std::array<uint8_t, 3> params = {0, static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v)};
    return call(*f, 3, params).has_value();
}

bool Hidpp::set_rate(uint32_t hz) {
    const auto f = feature(F_RATE);
    if (!f) {
        return false;
    }
    const auto ms = static_cast<uint8_t>(std::clamp<uint32_t>(1000 / std::max<uint32_t>(hz, 1), 1, 8));
    const std::array<uint8_t, 1> params = {ms};
    return call(*f, 2, params).has_value();
}

} // namespace drivers::hidpp

#ifdef WHISKER_TESTS
#include "test.hpp"

namespace {

using namespace drivers;
using namespace drivers::hidpp;

std::vector<uint8_t> vec(std::span<const uint8_t> s) {
    return {s.begin(), s.end()};
}

} // namespace

TEST(firmware_is_the_main_application) {
    // getFwInfo replies of an M705: bootloader first, then the application.
    const std::array<uint8_t, 8> boot = {1, 'B', 'O', 'T', 0x59, 0x00, 0x00, 0x10};
    const std::array<uint8_t, 8> app = {0, 'R', 'Q', 'M', 0x17, 0x01, 0x00, 0x19};
    CHECK(main_firmware(boot) == std::nullopt);
    CHECK(main_firmware(app) == std::optional<std::string>("RQM 17.01 build 0019"));
    CHECK(main_firmware(std::span(app).first(4)) == std::nullopt);
}

TEST(request_layout) {
    const std::array<uint8_t, 3> params = {0, 0x06, 0x40};
    const auto f = request(1, 0x05, 3, params);
    CHECK((vec(std::span(f).first(7)) == std::vector<uint8_t>{0x11, 0x01, 0x05, 0x3A, 0x00, 0x06, 0x40}));
}

TEST(reply_ok_error_and_noise) {
    std::array<uint8_t, 20> ok{};
    const std::array<uint8_t, 6> head = {0x11, 0x01, 0x05, 0x2A, 0x00, 0x03};
    std::ranges::copy(head, ok.begin());
    const auto got = util::must(parse_reply(ok, 1, 5, 2));
    CHECK(got.has_value());
    CHECK((got.has_value() && vec(std::span(*got).first(2)) == std::vector<uint8_t>{0x00, 0x03}));

    const std::array<uint8_t, 8> err = {0x11, 0x01, 0xFF, 0x05, 0x2A, 0x08, 0, 0};
    const auto e = parse_reply(err, 1, 5, 2);
    CHECK((e.has_value() && !e->has_value() && e->error() == 0x08));

    const std::array<uint8_t, 6> other = {0x11, 0x01, 0x07, 0x00, 0, 0};
    CHECK(parse_reply(other, 1, 5, 2) == std::nullopt);
}

TEST(dpi_list_range_and_discrete) {
    const std::array<uint8_t, 8> range = {0x00, 0xC8, 0xE0, 0x32, 0x3E, 0x80, 0, 0};
    CHECK(parse_dpi_list(range) == std::optional<DpiRange>(dpi_range::Steps{200, 16000, 50}));
    const std::array<uint8_t, 8> list = {0x01, 0x90, 0x03, 0x20, 0x06, 0x40, 0, 0};
    CHECK(parse_dpi_list(list) == std::optional<DpiRange>(dpi_range::List{{400, 800, 1600}}));
}

TEST(keyboards_are_never_opened) {
    constexpr uint8_t KEYBOARD = 0;
    constexpr uint8_t MOUSE = 3;
    CHECK(fit(MOUSE) == Fit::Pointer);
    CHECK(fit(KEYBOARD) == Fit::Other);
    CHECK(fit(std::nullopt) == Fit::Unknown);
}

TEST(rate_mask) {
    // 1, 2, 4, 8 ms.
    CHECK((parse_rates(0b1000'1011) == std::vector<uint32_t>{125, 250, 500, 1000}));
}
#endif
