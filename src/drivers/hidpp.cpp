// Logitech HID++ 2.0 (Lightspeed, Bolt, Unifying receivers and cable).
// Spec background: Solaar / libratbag docs.
//
//   long report (20 B):  11 | device | feature index | fn<<4 | sw | params[16]
//   error:               11 | device | FF | feature index | fn<<4|sw | code
//
// Feature indexes are per device and looked up through the root feature.
#include "drivers/hidpp.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <string>

#include "log.hpp"
#include "util.hpp"

namespace drivers::hidpp {

namespace {

using hid_link::raw::Channel;

constexpr uint8_t REPORT_SHORT = 0x10;
constexpr uint8_t REPORT_LONG = 0x11;
constexpr size_t PARAMS = 16;
// Software ids of our requests; 0 marks the device's own notifications.
constexpr uint8_t SW_FIRST = 1;
constexpr uint8_t SW_LAST = 15;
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
// FeatureSet: getCount (fn 0), getFeatureID(index) (fn 1).
constexpr uint16_t F_FEATURE_SET = 0x0001;
// A device has a few dozen features; each silent one costs a timeout.
constexpr uint8_t FEATURES_MAX = 64;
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
// OnboardProfiles: getOnboardMode is fn 2.
constexpr uint16_t F_ONBOARD = 0x8100;
// getOnboardMode: the mouse runs its stored profile.
constexpr uint8_t MODE_ONBOARD = 1;
// getOnboardMode: software on the computer sets DPI and report rate.
constexpr uint8_t MODE_HOST = 2;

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

// A `getProtocolVersion` reply `[major, minor, echo]` of a HID++ 2.0
// device to our own ping: the echo tells it from another program's.
bool ping_ok(std::span<const uint8_t> p) {
    return p.size() >= 3 && p[2] == PING_DATA && p[0] >= 2;
}

// What a device is, from its answer about its type: `None` = no clean
// answer, `Some(None)` = it has no name feature.
// A device that did not answer may be a keyboard: it is no fallback.
std::optional<Fit> fit_of(std::optional<std::optional<uint8_t>> kind) {
    return kind.transform(fit);
}

// The software id the next opened device starts after: ids go on across
// reconnects, so a reply held since the last session matches nothing.
std::atomic<uint8_t> LAST_SW{SW_LAST};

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

// `features (index:id): 00:0000, 01:0001, 02:0003`.
std::string features_text(std::span<const std::pair<uint8_t, uint16_t>> list) {
    std::string items;
    for (const auto& [index, id] : list) {
        if (!items.empty()) {
            items += ", ";
        }
        items += util::format("%02X:%04X", index, id);
    }
    return "features (index:id): " + items;
}

std::string onboard_text(uint8_t mode) {
    switch (mode) {
    case MODE_ONBOARD:
        return "onboard mode: the mouse runs its stored profile; DPI and rate set from the computer may be ignored";
    case MODE_HOST:
        return "host mode: software on the computer sets DPI and rate";
    default:
        return util::format("onboard mode value %u", mode);
    }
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

uint8_t tag(uint8_t func, uint8_t sw) {
    return static_cast<uint8_t>((func << 4) | (sw & 0x0F));
}

std::array<uint8_t, LONG_LEN> request(uint8_t device, uint8_t feature, uint8_t tag, std::span<const uint8_t> params) {
    std::array<uint8_t, LONG_LEN> f{};
    f[0] = REPORT_LONG;
    f[1] = device;
    f[2] = feature;
    f[3] = tag;
    const size_t n = std::min(params.size(), PARAMS);
    std::copy_n(params.begin(), n, f.begin() + 4);
    return f;
}

std::optional<std::expected<std::vector<uint8_t>, uint8_t>> parse_reply(std::span<const uint8_t> r, uint8_t device, uint8_t feature,
                                                                        uint8_t tag) {
    using Reply = std::expected<std::vector<uint8_t>, uint8_t>;
    if (r.size() < 5 || !(r[0] == REPORT_LONG || r[0] == REPORT_SHORT) || r[1] != device) {
        return std::nullopt;
    }
    if (r[2] == ERROR_IDX && r[3] == feature && r[4] == tag) {
        return Reply(std::unexpected(r.size() > 5 ? r[5] : uint8_t{0}));
    }
    // HID++ 1.0 error: `.. | 8F | feature | tag | code`.
    if (r[2] == HIDPP10_ERROR && r[3] == feature && r[4] == tag) {
        return Reply(std::unexpected(r.size() > 5 ? r[5] : uint8_t{0}));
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

template <Wire W>
std::optional<std::pair<Hidpp<W>, hid_link::DeviceInfo>> Hidpp<W>::open(const Pick& pick)
    requires std::same_as<W, hid_link::raw::Channel>
{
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
            Hidpp d = Hidpp::on(std::move(*ch), dev);
            if (!d.ping()) {
                continue;
            }
            const auto f = fit_of(d.kind());
            if (f == Fit::Pointer) {
                return std::pair{std::move(d), iface.info};
            }
            if (f == Fit::Unknown && !fallback) {
                fallback.emplace(std::move(d), iface.info);
            }
        }
    }
    return fallback;
}

template <Wire W>
Hidpp<W> Hidpp<W>::on(W ch, uint8_t device) {
    Hidpp d(std::move(ch), device);
    d.sw_ = LAST_SW.load(std::memory_order_relaxed);
    return d;
}

template <Wire W>
std::optional<std::optional<uint8_t>> Hidpp<W>::kind() {
    const std::array<uint8_t, 2> be = {static_cast<uint8_t>(F_NAME >> 8), static_cast<uint8_t>(F_NAME)};
    const auto index = first(call(ROOT, 0, be));
    if (!index) {
        return std::nullopt;
    }
    if (*index == 0) {
        return std::optional<uint8_t>{};
    }
    features_[F_NAME] = *index;
    const auto k = first(call(*index, 2, {}));
    if (!k) {
        return std::nullopt;
    }
    return std::optional<uint8_t>(*k);
}

template <Wire W>
std::optional<std::vector<uint8_t>> Hidpp<W>::call(uint8_t feature, uint8_t func, std::span<const uint8_t> params) const {
    return exchange(feature, func, params, Nudge::IfSilent);
}

template <Wire W>
std::optional<std::vector<uint8_t>> Hidpp<W>::exchange(uint8_t feature, uint8_t func, std::span<const uint8_t> params, Nudge nudge) const {
    const uint8_t t = next_tag(func);
    if (!ch_.write(request(device_, feature, t, params), TIMEOUT)) {
        return std::nullopt;
    }
    const bool nudged = late_ || nudge == Nudge::Always;
    if (nudged) {
        this->nudge();
    }
    if (auto r = reply(feature, t)) {
        return r->has_value() ? std::optional(std::move(**r)) : std::nullopt;
    }
    if (nudged) {
        return std::nullopt;
    }

    // Silent: the reply may be held back; one more request releases it.
    this->nudge();
    auto r = reply(feature, t);
    if (!r) {
        return std::nullopt;
    }
    late_ = true;
    log_::log("hidpp: replies come one request late");
    return r->has_value() ? std::optional(std::move(**r)) : std::nullopt;
}

template <Wire W>
uint8_t Hidpp<W>::next_tag(uint8_t func) const {
    const uint8_t sw = sw_ >= SW_LAST ? SW_FIRST : static_cast<uint8_t>(sw_ + 1);
    sw_ = sw;
    LAST_SW.store(sw, std::memory_order_relaxed);
    return tag(func, sw);
}

template <Wire W>
void Hidpp<W>::nudge() const {
    const uint8_t t = next_tag(1);
    const std::array<uint8_t, 3> params = {0, 0, PING_DATA};
    ch_.write(request(device_, ROOT, t, params), TIMEOUT);
}

template <Wire W>
std::optional<std::expected<std::vector<uint8_t>, uint8_t>> Hidpp<W>::reply(uint8_t feature, uint8_t tag) const {
    using Clock = std::chrono::steady_clock;
    const auto start = Clock::now();
    while (true) {
        const auto elapsed = Clock::now() - start;
        if (elapsed > TIMEOUT) {
            return std::nullopt;
        }
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(TIMEOUT - elapsed);
        const auto r = ch_.read(LONG_LEN, left);
        if (!r) {
            return std::nullopt;
        }
        if (auto v = parse_reply(*r, device_, feature, tag)) {
            return v;
        }
    }
}

template <Wire W>
bool Hidpp<W>::ping() const {
    const std::array<uint8_t, 3> params = {0, 0, PING_DATA};
    const auto p = exchange(ROOT, 1, params, Nudge::Always);
    return p && ping_ok(*p);
}

template <Wire W>
std::optional<uint8_t> Hidpp<W>::feature(uint16_t id) {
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

template <Wire W>
Ident Hidpp<W>::ident() {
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

template <Wire W>
std::optional<std::string> Hidpp<W>::onboard_note() {
    const auto f = feature(F_ONBOARD);
    if (!f) {
        return std::nullopt;
    }
    const auto mode = first(call(*f, 2, {}));
    if (!mode) {
        return std::nullopt;
    }
    return onboard_text(*mode);
}

template <Wire W>
std::vector<std::string> Hidpp<W>::details() {
    std::vector<std::string> out;
    const auto features = feature_table();
    if (!features.empty()) {
        out.push_back(features_text(features));
    }
    if (auto note = onboard_note()) {
        out.push_back(std::move(*note));
    }
    return out;
}

template <Wire W>
std::vector<std::pair<uint8_t, uint16_t>> Hidpp<W>::feature_table() {
    const auto f = feature(F_FEATURE_SET);
    if (!f) {
        return {};
    }
    const uint8_t count = std::min<uint8_t>(first(call(*f, 0, {})).value_or(0), FEATURES_MAX);

    std::vector<std::pair<uint8_t, uint16_t>> out = {{ROOT, 0}};
    for (uint32_t index = 1; index <= count; index++) {
        // A device that stops answering is not asked for the rest.
        const std::array<uint8_t, 1> at = {static_cast<uint8_t>(index)};
        const auto p = call(*f, 1, at);
        if (!p || p->size() < 2) {
            break;
        }
        out.emplace_back(static_cast<uint8_t>(index), static_cast<uint16_t>(((*p)[0] << 8) | (*p)[1]));
    }
    return out;
}

template <Wire W>
Ability Hidpp<W>::ability() {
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

template <Wire W>
std::optional<Reading> Hidpp<W>::read() {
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

template <Wire W>
bool Hidpp<W>::set_dpi(uint32_t dpi) {
    const auto f = feature(F_DPI);
    if (!f) {
        return false;
    }
    const auto v = static_cast<uint16_t>(std::min<uint32_t>(dpi, UINT16_MAX));
    const std::array<uint8_t, 3> params = {0, static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v)};
    return call(*f, 3, params).has_value();
}

template <Wire W>
bool Hidpp<W>::set_rate(uint32_t hz) {
    const auto f = feature(F_RATE);
    if (!f) {
        return false;
    }
    const auto ms = static_cast<uint8_t>(std::clamp<uint32_t>(1000 / std::max<uint32_t>(hz, 1), 1, 8));
    const std::array<uint8_t, 1> params = {ms};
    return call(*f, 2, params).has_value();
}

// `impl Wire for Channel`: Channel is a Wire as it is.
template class Hidpp<Channel>;
} // namespace drivers::hidpp

#ifdef WHISKER_TESTS
#include <deque>

#include "test.hpp"

namespace drivers::hidpp {

// Opens the private calls of `Hidpp` to the tests (Rust: same module).
struct HidppTest {
    template <Wire W>
    static Hidpp<W> on(W ch, uint8_t device) {
        return Hidpp<W>::on(std::move(ch), device);
    }
    template <Wire W>
    static bool ping(const Hidpp<W>& d) {
        return d.ping();
    }
    template <Wire W>
    static std::optional<uint8_t> feature(Hidpp<W>& d, uint16_t id) {
        return d.feature(id);
    }
    template <Wire W>
    static const W& ch(const Hidpp<W>& d) {
        return d.ch_;
    }
};

} // namespace drivers::hidpp

namespace {

using namespace drivers;
using namespace drivers::hidpp;

std::vector<uint8_t> vec(std::span<const uint8_t> s) {
    return {s.begin(), s.end()};
}

} // namespace

TEST_CASE("firmware_is_the_main_application") {
    // getFwInfo replies of an M705: bootloader first, then the application.
    const std::array<uint8_t, 8> boot = {1, 'B', 'O', 'T', 0x59, 0x00, 0x00, 0x10};
    const std::array<uint8_t, 8> app = {0, 'R', 'Q', 'M', 0x17, 0x01, 0x00, 0x19};
    CHECK(main_firmware(boot) == std::nullopt);
    CHECK(main_firmware(app) == std::optional<std::string>("RQM 17.01 build 0019"));
    CHECK(main_firmware(std::span(app).first(4)) == std::nullopt);
}

TEST_CASE("details_name_features_and_who_is_in_charge") {
    const std::array<std::pair<uint8_t, uint16_t>, 3> list = {{{0, 0x0000}, {1, 0x0001}, {0x0B, 0x8100}}};
    CHECK_EQ(features_text(list), "features (index:id): 00:0000, 01:0001, 0B:8100");
    // Issue #2: a G502 X in onboard mode ignores the rate we set.
    CHECK(onboard_text(MODE_ONBOARD).starts_with("onboard mode"));
    CHECK(onboard_text(MODE_HOST).starts_with("host mode"));
    CHECK_EQ(onboard_text(7), "onboard mode value 7");
}

TEST_CASE("request_layout") {
    const std::array<uint8_t, 3> params = {0, 0x06, 0x40};
    const auto f = request(1, 0x05, tag(3, 0x0A), params);
    CHECK((vec(std::span(f).first(7)) == std::vector<uint8_t>{0x11, 0x01, 0x05, 0x3A, 0x00, 0x06, 0x40}));
}

TEST_CASE("reply_ok_error_and_noise") {
    std::array<uint8_t, 20> ok{};
    const std::array<uint8_t, 6> head = {0x11, 0x01, 0x05, 0x2A, 0x00, 0x03};
    std::ranges::copy(head, ok.begin());
    const auto got = util::must(parse_reply(ok, 1, 5, 0x2A));
    CHECK(got.has_value());
    CHECK((got.has_value() && vec(std::span(*got).first(2)) == std::vector<uint8_t>{0x00, 0x03}));

    const std::array<uint8_t, 8> err = {0x11, 0x01, 0xFF, 0x05, 0x2A, 0x08, 0, 0};
    const auto e = parse_reply(err, 1, 5, 0x2A);
    CHECK((e.has_value() && !e->has_value() && e->error() == 0x08));

    const std::array<uint8_t, 6> other = {0x11, 0x01, 0x07, 0x00, 0, 0};
    CHECK(parse_reply(other, 1, 5, 0x2A) == std::nullopt);
}

TEST_CASE("an_old_style_error_answers_only_its_own_request") {
    // HID++ 1.0 error: 10 | device | 8F | feature | tag | code.
    const std::array<uint8_t, 7> err = {0x10, 0x01, 0x8F, 0x05, 0x2A, 0x02, 0x00};
    const auto e = parse_reply(err, 1, 5, 0x2A);
    CHECK((e.has_value() && !e->has_value() && e->error() == 0x02));
    CHECK(parse_reply(err, 1, 5, 0x2B) == std::nullopt);
    CHECK(parse_reply(err, 1, 6, 0x2A) == std::nullopt);
}

TEST_CASE("a_ping_needs_its_own_echo") {
    CHECK(ping_ok(std::array<uint8_t, 3>{4, 5, PING_DATA}));
    // Another program's ping, or a HID++ 1.0 device.
    CHECK(!ping_ok(std::array<uint8_t, 3>{4, 5, 0x11}));
    CHECK(!ping_ok(std::array<uint8_t, 3>{1, 0, PING_DATA}));
    CHECK(!ping_ok(std::array<uint8_t, 1>{4}));
}

TEST_CASE("a_silent_device_is_no_fallback") {
    constexpr uint8_t MOUSE = 3;
    // The name feature answered: its type decides.
    CHECK(fit_of(std::optional<uint8_t>(MOUSE)) == std::optional(Fit::Pointer));
    // The device says it has no name feature: usable as a fallback.
    CHECK(fit_of(std::optional<uint8_t>{}) == std::optional(Fit::Unknown));
    // No clean answer: it may be a keyboard; never opened.
    CHECK(fit_of(std::nullopt) == std::nullopt);
}

namespace {

// A paired M705 as the receiver relays it. `Late`: each reply leaves
// only when the next request arrives (seen on a Unifying receiver).
struct FakeMouse {
    bool late = false;
    // Rust `RefCell` / `Cell`: changed through `&self`.
    mutable std::optional<std::vector<uint8_t>> held;
    mutable std::deque<std::vector<uint8_t>> ready;
    mutable size_t writes = 0;

    static FakeMouse new_(bool late);
    static std::vector<uint8_t> answer(std::span<const uint8_t> req);
    bool write(std::span<const uint8_t> req, std::chrono::milliseconds) const;
    std::optional<std::vector<uint8_t>> read(size_t, std::chrono::milliseconds) const;
};

constexpr std::array<std::pair<uint16_t, uint8_t>, 3> FAKE_FEATURES = {{{F_FW, 2}, {F_NAME, 3}, {F_BATTERY_LEVEL, 6}}};
constexpr uint8_t FAKE_BATTERY = 70;

FakeMouse FakeMouse::new_(bool late) {
    FakeMouse m;
    m.late = late;
    // A late device still holds the reply to somebody's last request.
    if (late) {
        m.held = std::vector<uint8_t>{REPORT_LONG, 1, ROOT, tag(0, 0x0A), 0};
    }
    return m;
}

std::vector<uint8_t> FakeMouse::answer(std::span<const uint8_t> req) {
    std::vector<uint8_t> r(req.begin(), req.end());
    const uint8_t func = req[3] >> 4;
    if (req[2] == ROOT && func == 0) {
        const auto id = static_cast<uint16_t>((req[4] << 8) | req[5]);
        const auto it = std::ranges::find_if(FAKE_FEATURES, [&](const auto& f) { return f.first == id; });
        r[4] = it == FAKE_FEATURES.end() ? 0 : it->second;
    } else if (req[2] == ROOT) {
        r[4] = 4;
        r[5] = 5;
        r[6] = req[6];
    } else {
        r[4] = FAKE_BATTERY;
        r[5] = 0;
        r[6] = 0;
    }
    return r;
}

bool FakeMouse::write(std::span<const uint8_t> req, std::chrono::milliseconds) const {
    writes += 1;
    if (req[1] != 1) {
        return true;
    }
    auto reply = answer(req);
    if (!late) {
        ready.push_back(std::move(reply));
        return true;
    }
    if (held) {
        ready.push_back(std::move(*held));
    }
    held = std::move(reply);
    return true;
}

std::optional<std::vector<uint8_t>> FakeMouse::read(size_t, std::chrono::milliseconds) const {
    if (ready.empty()) {
        return std::nullopt;
    }
    auto r = std::move(ready.front());
    ready.pop_front();
    return r;
}

static_assert(Wire<FakeMouse>);

} // namespace

TEST_CASE("late_replies_are_not_taken_for_the_next_request") {
    for (bool late : {false, true}) {
        auto d = HidppTest::on(FakeMouse::new_(late), 1);
        CHECK(HidppTest::ping(d));
        CHECK(HidppTest::feature(d, F_NAME) == std::optional<uint8_t>(3));
        CHECK(HidppTest::feature(d, F_FW) == std::optional<uint8_t>(2));
        CHECK(HidppTest::feature(d, F_BATTERY_UNIFIED) == std::nullopt);
        const auto r = d.read();
        CHECK((r && r->battery == std::optional<uint8_t>(FAKE_BATTERY)));
    }
}

TEST_CASE("a_prompt_mouse_gets_one_request_per_call") {
    auto d = HidppTest::on(FakeMouse::new_(false), 1);
    const size_t before = HidppTest::ch(d).writes;
    CHECK(HidppTest::feature(d, F_NAME) == std::optional<uint8_t>(3));
    CHECK_EQ(HidppTest::ch(d).writes, before + 1);
}

TEST_CASE("dpi_list_range_and_discrete") {
    const std::array<uint8_t, 8> range = {0x00, 0xC8, 0xE0, 0x32, 0x3E, 0x80, 0, 0};
    CHECK(parse_dpi_list(range) == std::optional<DpiRange>(dpi_range::Steps{200, 16000, 50}));
    const std::array<uint8_t, 8> list = {0x01, 0x90, 0x03, 0x20, 0x06, 0x40, 0, 0};
    CHECK(parse_dpi_list(list) == std::optional<DpiRange>(dpi_range::List{{400, 800, 1600}}));
}

TEST_CASE("keyboards_are_never_opened") {
    constexpr uint8_t KEYBOARD = 0;
    constexpr uint8_t MOUSE = 3;
    CHECK(fit(MOUSE) == Fit::Pointer);
    CHECK(fit(KEYBOARD) == Fit::Other);
    CHECK(fit(std::nullopt) == Fit::Unknown);
}

TEST_CASE("rate_mask") {
    // 1, 2, 4, 8 ms.
    CHECK((parse_rates(0b1000'1011) == std::vector<uint32_t>{125, 250, 500, 1000}));
}
#endif
