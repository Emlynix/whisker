// HID driver: finds the mouse configuration interface and moves raw
// 33-byte feature reports. Knows nothing about what the bytes mean.
// OS access goes through `raw` (enumeration and report I/O).
//
// BLE mice carry their Bluetooth address in the Windows HID path:
//
//   \?\hid#{00001812-…}_dev_vid&02045e_pid&0040_rev&0300_b66b18d71e00&col01#…
//                                           address ^^^^^^^^^^^^
#include "hid_link.hpp"

#include <algorithm>
#include <chrono>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>

#include "log.hpp"
#include "util.hpp"

namespace hid_link {

namespace {

using protocol::CONFIG_USAGE_PAGE;
using protocol::PID_WIRED;
using protocol::REPORT_ID;
using protocol::REPORT_LEN;
using protocol::VENDOR_ID;
using raw::Channel;
using raw::interfaces;

// Time the firmware needs before a reply can be read back (vendor app uses 10 ms).
constexpr std::chrono::milliseconds REPLY_DELAY{10};
// HID-over-GATT service UUID as it appears in HID paths.
constexpr std::string_view HOGP_TAG = "{00001812-";
constexpr size_t ADDRESS_LEN = 12;
// Generic desktop / mouse: the collection a `HidDevice` is found by.
constexpr std::pair<uint16_t, uint16_t> MOUSE_USAGE = {uint16_t{0x01}, uint16_t{0x02}};
// Report descriptor items (HID 1.11, 6.2.2): long-item prefix, the
// Report ID tag with its size bits masked off.
constexpr uint8_t LONG_ITEM = 0xFE;
constexpr uint8_t TAG_MASK = 0xFC;
constexpr uint8_t TAG_REPORT_ID = 0x84;

bool is_hex(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

std::string ascii_upper(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
        }
    }
    return out;
}

// Bluetooth address of a BLE HID device from its interface path, e.g.
// `"B66B18D71E00"`; `None` for USB devices.
std::optional<std::string> bt_address(std::string_view path) {
    const std::string lower = util::ascii_lower(path);
    if (lower.find(HOGP_TAG) == std::string::npos) {
        return std::nullopt;
    }

    // The address is the 12 hex digits after the last "_" before "&col" / "#".
    const auto parts = util::split(lower, '#');
    if (parts.size() < 2) {
        return std::nullopt;
    }
    std::string_view head = parts[1];
    head = head.substr(0, head.find("&col"));
    const size_t cut = head.rfind('_');
    const std::string_view addr = cut == std::string_view::npos ? head : head.substr(cut + 1);
    if (addr.size() != ADDRESS_LEN || !std::ranges::all_of(addr, is_hex)) {
        return std::nullopt;
    }
    return ascii_upper(addr);
}

// Identity of a mouse collection, with its Bluetooth address.
DeviceInfo identify(const Interface& i) {
    DeviceInfo info = i.info;
    info.bt_address = bt_address(i.path);

    // BLE mice often have no USB product string; use the Bluetooth name.
    if (info.product.empty() && info.bt_address) {
        if (auto n = platform::bluetooth::name(*info.bt_address)) {
            info.product = std::move(*n);
        }
    }
    return info;
}

// `mouse` and the other collections of its device, each once (Linux
// shares one hidraw node per device, so usage keeps them apart), mouse first.
std::vector<Interface> siblings(Interface mouse, const DeviceInfo& info) {
    const auto same = [&](const Interface& i) {
        return i.info.vid == info.vid && i.info.pid == info.pid && bt_address(i.path) == info.bt_address;
    };
    const auto key = [](const Interface& i) { return std::tie(i.path, i.usage_page, i.usage); };

    std::vector<Interface> out;
    out.push_back(std::move(mouse));
    for (Interface& i : interfaces(info.vid)) {
        if (!same(i) || std::ranges::any_of(out, [&](const Interface& o) { return key(o) == key(i); })) {
            continue;
        }
        out.push_back(std::move(i));
    }

    // Stable sort: the found mouse stays ahead of further mouse collections.
    const auto not_mouse = [](const Interface& i) { return std::pair{i.usage_page, i.usage} != MOUSE_USAGE; };
    std::ranges::stable_sort(out, [&](const Interface& a, const Interface& b) { return not_mouse(a) < not_mouse(b); });
    return out;
}

// Config collections of the vendor, wired first as in the vendor app.
// Any product with the same collection counts: other models of the
// Lionel family. Writes stay locked until the status reply carries the
// protocol signature (see mouse.cpp).
std::vector<Interface> config_interfaces() {
    std::vector<Interface> found;
    for (Interface& i : interfaces(VENDOR_ID)) {
        if (i.info.vid == VENDOR_ID && i.usage_page == CONFIG_USAGE_PAGE && i.feature_len == REPORT_LEN) {
            found.push_back(std::move(i));
        }
    }
    const auto not_wired = [](const Interface& i) { return i.info.pid != PID_WIRED; };
    std::ranges::stable_sort(found, [&](const Interface& a, const Interface& b) { return not_wired(a) < not_wired(b); });
    return found;
}

} // namespace

// Mouse collections; none in demo mode.
static std::vector<Interface> mice() {
    if (platform::demo()) {
        return {};
    }
    return platform::hid::mice();
}

namespace {

// A listing slower than this is logged even when nothing changed.
constexpr std::chrono::milliseconds SLOW_LISTING{500};

// Logs the mice when they changed since the last listing or the listing
// was slow, e.g. `mice in 38 ms: 248A:5B2F "Lionel", 046D:B023 (bluetooth)`.
// The app lists every few seconds; the log must not fill with repeats.
void log_mice(std::span<const DeviceInfo> mice, std::chrono::milliseconds took) {
    static std::mutex mutex;
    static std::string last;

    // A Bluetooth name is the owner's to choose ("Marek's mouse"): left out.
    const auto name = [](const DeviceInfo& d) -> std::string {
        if (d.bt_address) {
            return "(bluetooth)";
        }
        return "\"" + log_::name(d.product) + "\"";
    };
    std::string list;
    for (const DeviceInfo& d : mice) {
        if (!list.empty()) {
            list += ", ";
        }
        list += util::format("%04X:%04X ", d.vid, d.pid) + name(d);
    }
    if (list.empty()) {
        list = "none";
    }
    std::lock_guard lock(mutex);
    if (last == list && took < SLOW_LISTING) {
        return;
    }

    log_::log("mice in %lld ms: %s", static_cast<long long>(took.count()), list.c_str());
    last = std::move(list);
}

} // namespace

std::vector<DeviceInfo> list_mice() {
    const auto started = std::chrono::steady_clock::now();
    std::vector<DeviceInfo> out;
    for (const Interface& i : mice()) {
        if (std::ranges::any_of(out, [&](const DeviceInfo& d) { return d.vid == i.info.vid && d.pid == i.info.pid; })) {
            continue;
        }
        out.push_back(identify(i));
    }
    log_mice(out, std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started));
    return out;
}

std::vector<HidDevice> mouse_devices() {
    std::vector<HidDevice> out;
    for (Interface& m : mice()) {
        if (std::ranges::any_of(out, [&](const HidDevice& d) { return d.info.vid == m.info.vid && d.info.pid == m.info.pid; })) {
            continue;
        }
        DeviceInfo info = identify(m);

        HidDevice dev;
        for (Interface& i : siblings(std::move(m), info)) {
            // A collection that vanished meanwhile keeps an empty layout.
            ReportLayout layout = platform::hid::layout(i.path).value_or(ReportLayout{});
            dev.collections.emplace_back(std::move(i), std::move(layout));
        }
        dev.info = std::move(info);
        out.push_back(std::move(dev));
    }
    return out;
}

std::vector<uint8_t> report_ids(std::span<const uint8_t> desc) {
    std::vector<uint8_t> ids;
    size_t at = 0;
    while (at < desc.size()) {
        const uint8_t prefix = desc[at];

        // Long item: prefix, data size, tag, data.
        if (prefix == LONG_ITEM) {
            if (at + 1 >= desc.size()) {
                break;
            }
            at += 3 + static_cast<size_t>(desc[at + 1]);
            continue;
        }

        // Short item: size code 3 means 4 data bytes.
        const size_t len = (prefix & 0x03) == 3 ? 4 : static_cast<size_t>(prefix & 0x03);
        if (at + 1 + len > desc.size()) {
            break;
        }
        const auto data = desc.subspan(at + 1, len);
        if ((prefix & TAG_MASK) == TAG_REPORT_ID && !data.empty() && data[0] != 0) {
            ids.push_back(data[0]);
        }
        at += 1 + len;
    }
    std::ranges::sort(ids);
    const auto dup = std::ranges::unique(ids);
    ids.erase(dup.begin(), dup.end());
    return ids;
}

HidLink HidLink::new_() {
    return HidLink();
}

const ::platform::hid::Channel* HidLink::ensure_open() {
    if (!dev_) {
        info_.reset();
        for (const Interface& i : config_interfaces()) {
            auto ch = Channel::open(i.path);
            if (!ch) {
                continue;
            }
            info_ = i.info;
            dev_ = std::move(ch);
            break;
        }
    }
    return dev_ ? &*dev_ : nullptr;
}

const DeviceInfo* HidLink::info() const {
    return info_ ? &*info_ : nullptr;
}

bool HidLink::is_present() {
    return ensure_open() != nullptr;
}

bool HidLink::send(const std::array<uint8_t, protocol::REPORT_LEN>& frame) {
    const Channel* ch = ensure_open();
    if (ch == nullptr) {
        return false;
    }
    const bool ok = ch->set_feature(frame);
    if (!ok) {
        dev_.reset();
    }
    return ok;
}

std::optional<std::array<uint8_t, protocol::REPORT_LEN>> HidLink::query(const std::array<uint8_t, protocol::REPORT_LEN>& frame) {
    if (!send(frame)) {
        return std::nullopt;
    }
    std::this_thread::sleep_for(REPLY_DELAY);

    const Channel* ch = ensure_open();
    if (ch == nullptr) {
        return std::nullopt;
    }
    std::array<uint8_t, REPORT_LEN> buf{};
    buf[0] = REPORT_ID;
    if (!ch->get_feature(buf)) {
        dev_.reset();
        return std::nullopt;
    }
    return buf;
}

} // namespace hid_link

#ifdef WHISKER_TESTS
#include <cstdio>

#include "test.hpp"

namespace {

using namespace hid_link;

// Mouse (id 2: 5 buttons, X/Y 16 bit) plus a vendor collection
// (id 5, 32-byte feature) with a long item in between.
constexpr std::array<uint8_t, 76> MOUSE_DESC = {
    0x05, 0x01, 0x09, 0x02, 0xA1, 0x01, 0x85, 0x02, 0x09, 0x01, 0xA1, 0x00, 0x05, 0x09, 0x19, 0x01, 0x29, 0x05, 0x15, 0x00,
    0x25, 0x01, 0x95, 0x05, 0x75, 0x01, 0x81, 0x02, 0x95, 0x01, 0x75, 0x03, 0x81, 0x01, 0x05, 0x01, 0x09, 0x30, 0x09, 0x31,
    0x16, 0x01, 0x80, 0x26, 0xFF, 0x7F, 0x75, 0x10, 0x95, 0x02, 0x81, 0x06, 0xC0, 0xC0, 0x06, 0x00, 0xFF, 0x09, 0x01, 0xA1,
    0x01, 0xFE, 0x01, 0x10, 0x85, 0x85, 0x05, 0x95, 0x20, 0x75, 0x08, 0x09, 0x02, 0xB1, 0x02, 0xC0,
};

std::vector<uint8_t> ids_of(std::initializer_list<uint8_t> d) {
    return report_ids(std::span<const uint8_t>(d.begin(), d.size()));
}

} // namespace

TEST_CASE("address_from_ble_hid_path") {
    const std::string_view p = R"(\\?\hid#{00001812-0000-1000-8000-00805f9b34fb}_dev_vid&02045e_pid&0040_rev&0300_b66b18d71e00&col01#a&1&0000#{4d1e55b2-f16f-11cf-88cb-001111000030})";
    CHECK(bt_address(p) == std::optional<std::string>("B66B18D71E00"));
}

TEST_CASE("usb_path_has_no_address") {
    const std::string_view p = R"(\\?\hid#vid_248a&pid_5b2f&mi_00#a&2736500e&0&0000#{4d1e55b2-f16f-11cf-88cb-001111000030})";
    CHECK(bt_address(p) == std::nullopt);
}

TEST_CASE("ids_from_mouse_descriptor") {
    CHECK((report_ids(MOUSE_DESC) == std::vector<uint8_t>{2, 5}));
    CHECK(ids_of({0x05, 0x01, 0x09, 0x02, 0xA1, 0x01, 0xC0}).empty());
}

TEST_CASE("ids_from_garbage_never_panic") {
    CHECK(ids_of({0x85}).empty());
    CHECK(ids_of({0xFE}).empty());
    CHECK(ids_of({0xFE, 0xFF, 0x00}).empty());
    CHECK(ids_of({0x87, 0x01, 0x00}).empty());
    std::vector<uint8_t> noise;
    for (uint32_t i = 0; i < 4096; i++) {
        noise.push_back(static_cast<uint8_t>(static_cast<uint32_t>(i * 2'654'435'761u) >> 13));
    }
    for (size_t n = 0; n < noise.size(); n++) {
        report_ids(std::span(noise).subspan(n));
    }
}

// Hardware probe: `whisker_tests --no-skip --test-case=print_mouse_devices*`.
TEST_CASE("print_mouse_devices" * doctest::skip()) {
    const auto opt = [](std::optional<uint8_t> v) { return v ? std::to_string(*v) : std::string("None"); };
    for (const HidDevice& d : mouse_devices()) {
        std::printf("%04x:%04x %s\n", d.info.vid, d.info.pid, d.info.product.c_str());
        for (const auto& [i, l] : d.collections) {
            std::printf("  0x%04x:0x%04x %d if %s in %zu out %zu feat %zu ids", i.usage_page, i.usage, static_cast<int>(l.transport),
                        opt(l.interface).c_str(), l.input_len, l.output_len, l.feature_len);
            for (uint8_t id : l.report_ids) {
                std::printf(" %u", id);
            }
            std::printf("\n");
            for (const std::string& s : l.summary) {
                std::printf("    %s\n", s.c_str());
            }
        }
    }
}

// Hardware probe: `whisker_tests --no-skip --test-case=print_mice*`.
TEST_CASE("print_mice" * doctest::skip()) {
    for (const DeviceInfo& m : list_mice()) {
        std::printf("%04x:%04x v%04x %s %s %s\n", m.vid, m.pid, m.version, m.manufacturer.c_str(), m.product.c_str(), m.serial.c_str());
    }
    HidLink l = HidLink::new_();
    const bool present = l.is_present();
    std::printf("config link present: %s %s\n", present ? "true" : "false", l.info() != nullptr ? l.info()->product.c_str() : "None");
}
#endif
