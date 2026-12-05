// Windows HID access: enumerate collections via SetupDi, exchange
// input/output reports (overlapped, with timeouts) or feature reports.
// Knows nothing about any protocol.
// Talks to `hid.dll` / `setupapi.dll` directly (no extra libraries).
// Core headers before <windows.h>: its macros (MB_RIGHT, MOD_SHIFT, ...)
// would rewrite their constants.
#include "hid_link.hpp"
#include "log.hpp"
#include "platform/platform.hpp"

#include "platform/windows/internal.hpp"

#include <hidsdi.h>
#include <setupapi.h>

#include <algorithm>
#include <charconv>
#include <cstddef>

#include "util.hpp"

namespace platform::hid {

namespace {

using ::hid_link::DeviceInfo;
using ::hid_link::Interface;
using ::hid_link::ReportLayout;
using ::hid_link::Transport;
using win::wide;

constexpr size_t DETAIL_BUF = 1024;
// `cbSize` of SP_DEVICE_INTERFACE_DETAIL_DATA_W (packing differs per architecture).
#ifdef _WIN64
constexpr DWORD DETAIL_CB_SIZE = 8;
#else
constexpr DWORD DETAIL_CB_SIZE = 6;
#endif
constexpr size_t STRING_CHARS = 127;
// Reading a device's name strings this long is worth a log line.
constexpr std::chrono::milliseconds SLOW_STRINGS{200};
constexpr uint16_t USAGE_PAGE_DESKTOP = 0x01;
constexpr uint16_t USAGE_MOUSE = 0x02;

using HidString = BOOLEAN(__stdcall*)(HANDLE, PVOID, ULONG);

std::string hid_string(HANDLE h, HidString f) {
    wchar_t buf[STRING_CHARS + 1] = {};
    if (!f(h, buf, static_cast<ULONG>(STRING_CHARS * 2))) {
        return {};
    }
    const size_t len = wcsnlen(buf, STRING_CHARS);
    return std::string(util::trim(win::narrow(std::wstring_view(buf, len))));
}

DeviceInfo read_info(HANDLE h, const HIDD_ATTRIBUTES& attr) {
    DeviceInfo d;
    d.vid = attr.VendorID;
    d.pid = attr.ProductID;
    d.version = attr.VersionNumber;
    d.manufacturer = hid_string(h, HidD_GetManufacturerString);
    d.product = hid_string(h, HidD_GetProductString);
    d.serial = hid_string(h, HidD_GetSerialNumberString);
    d.bt_address = std::nullopt;
    return d;
}

// All present HID interface paths.
std::vector<std::string> interface_paths() {
    std::vector<std::string> out;
    GUID guid = {};
    HidD_GetHidGuid(&guid);
    const HDEVINFO set = SetupDiGetClassDevsW(&guid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) {
        return out;
    }

    std::vector<uint64_t> buf(DETAIL_BUF / 8, 0);
    for (DWORD i = 0;; i++) {
        SP_DEVICE_INTERFACE_DATA did = {};
        did.cbSize = sizeof(SP_DEVICE_INTERFACE_DATA);
        if (SetupDiEnumDeviceInterfaces(set, nullptr, &guid, i, &did) == 0) {
            break;
        }

        auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buf.data());
        detail->cbSize = DETAIL_CB_SIZE;
        const BOOL ok = SetupDiGetDeviceInterfaceDetailW(set, &did, detail, static_cast<DWORD>(DETAIL_BUF), nullptr, nullptr);
        if (ok == 0) {
            continue;
        }

        // The path ends at its NUL, never past the buffer.
        const size_t room = (DETAIL_BUF - offsetof(SP_DEVICE_INTERFACE_DETAIL_DATA_W, DevicePath)) / sizeof(wchar_t);
        const wchar_t* p = detail->DevicePath;
        out.push_back(win::narrow(std::wstring_view(p, wcsnlen(p, room))));
    }
    SetupDiDestroyDeviceInfoList(set);
    return out;
}

// Report types in caps order, with their names for `summary`.
constexpr std::pair<HIDP_REPORT_TYPE, std::string_view> REPORT_KINDS[3] = {
    {HidP_Input, "input"},
    {HidP_Output, "output"},
    {HidP_Feature, "feature"},
};
// Path tags: HID-over-GATT and classic Bluetooth HID service UUIDs.
constexpr std::string_view BT_TAGS[2] = {"{00001812-", "{00001124-"};
constexpr std::string_view USB_TAG = "hid#vid_";
// USB interface number in a composite device path, e.g. `&mi_01`.
constexpr std::string_view INTERFACE_TAG = "&mi_";

// Bluetooth by service UUID, USB by `hid#vid_`; `lower` is lowercase.
Transport transport_of(std::string_view lower) {
    for (std::string_view t : BT_TAGS) {
        if (lower.find(t) != std::string_view::npos) {
            return Transport::Bluetooth;
        }
    }
    if (lower.find(USB_TAG) != std::string_view::npos) {
        return Transport::Usb;
    }
    return Transport::Other;
}

// `&mi_01` → `Some(1)`; `None` for single-interface devices.
std::optional<uint8_t> interface_of(std::string_view lower) {
    const size_t found = lower.find(INTERFACE_TAG);
    if (found == std::string_view::npos) {
        return std::nullopt;
    }
    const size_t at = found + INTERFACE_TAG.size();
    if (at + 2 > lower.size()) {
        return std::nullopt;
    }
    const std::string_view hex = lower.substr(at, 2);
    uint8_t v = 0;
    const auto [end, ec] = std::from_chars(hex.data(), hex.data() + hex.size(), v, 16);
    if (ec != std::errc{} || end != hex.data() + hex.size()) {
        return std::nullopt;
    }
    return v;
}

// Connected over USB or Bluetooth, not built in (I²C, SPI, virtual).
bool external(std::string_view path) {
    return transport_of(util::ascii_lower(path)) != Transport::Other;
}

// Descriptor of one collection, opened for queries only (no reads or writes).
// Collections `keep` rejects by (usage page, usage) are dropped before
// their strings are read: each string is a request to the device and
// can take seconds on a sleeping wireless one.
template <class Keep>
std::optional<Interface> describe(std::string path, Keep keep) {
    const std::wstring name = wide(path);
    const HANDLE raw = CreateFileW(name.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (raw == INVALID_HANDLE_VALUE) {
        return std::nullopt;
    }

    std::optional<Interface> out;
    HIDD_ATTRIBUTES attr = {};
    attr.Size = sizeof(HIDD_ATTRIBUTES);
    PHIDP_PREPARSED_DATA pp = nullptr;
    if (HidD_GetAttributes(raw, &attr) && HidD_GetPreparsedData(raw, &pp)) {
        HIDP_CAPS caps = {};
        HidP_GetCaps(pp, &caps);
        HidD_FreePreparsedData(pp);
        if (!keep(caps.UsagePage, caps.Usage)) {
            CloseHandle(raw);
            return std::nullopt;
        }
        const auto started = std::chrono::steady_clock::now();
        DeviceInfo info = read_info(raw, attr);
        // The usual suspect when the app is slow to find mice.
        const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
        if (took >= SLOW_STRINGS) {
            log_::log("slow device %04X:%04X: names took %lld ms", static_cast<unsigned>(attr.VendorID), static_cast<unsigned>(attr.ProductID),
                      static_cast<long long>(took.count()));
        }
        Interface i;
        i.info = std::move(info);
        i.path = std::move(path);
        i.usage_page = caps.UsagePage;
        i.usage = caps.Usage;
        i.output_len = caps.OutputReportByteLength;
        i.feature_len = caps.FeatureReportByteLength;
        out = std::move(i);
    }
    CloseHandle(raw);
    return out;
}

std::vector<HIDP_BUTTON_CAPS> button_caps(PHIDP_PREPARSED_DATA pp, HIDP_REPORT_TYPE kind) {
    // First call with length 0 reports how many caps there are.
    USHORT n = 0;
    HidP_GetButtonCaps(kind, nullptr, &n, pp);
    std::vector<HIDP_BUTTON_CAPS> out(n, HIDP_BUTTON_CAPS{});
    if (n == 0 || HidP_GetButtonCaps(kind, out.data(), &n, pp) != HIDP_STATUS_SUCCESS) {
        return {};
    }
    out.resize(std::min<size_t>(n, out.size()));
    return out;
}

std::vector<HIDP_VALUE_CAPS> value_caps(PHIDP_PREPARSED_DATA pp, HIDP_REPORT_TYPE kind) {
    USHORT n = 0;
    HidP_GetValueCaps(kind, nullptr, &n, pp);
    std::vector<HIDP_VALUE_CAPS> out(n, HIDP_VALUE_CAPS{});
    if (n == 0 || HidP_GetValueCaps(kind, out.data(), &n, pp) != HIDP_STATUS_SUCCESS) {
        return {};
    }
    out.resize(std::min<size_t>(n, out.size()));
    return out;
}

// Rust `{:#04x}`: `0x` and at least two hex digits.
std::string usages(uint16_t page, uint16_t lo, uint16_t hi) {
    if (lo == hi) {
        return util::format("0x%02x:0x%02x", page, lo);
    }
    return util::format("0x%02x:0x%02x-0x%02x", page, lo, hi);
}

// `0x09:0x01-0x05` for a usage range, `0x09:0x01` for one usage.
std::string button_usages(const HIDP_BUTTON_CAPS& b) {
    // `IsRange` says which union member the OS filled.
    const uint16_t lo = b.IsRange ? b.Range.UsageMin : b.NotRange.Usage;
    const uint16_t hi = b.IsRange ? b.Range.UsageMax : b.NotRange.Usage;
    return usages(b.UsagePage, lo, hi);
}

// `0x01:0x30 16 bit -32767..32767`, with `x2` when the field repeats.
std::string value_line(const HIDP_VALUE_CAPS& v) {
    // `IsRange` says which union member the OS filled.
    const uint16_t lo = v.IsRange ? v.Range.UsageMin : v.NotRange.Usage;
    const uint16_t hi = v.IsRange ? v.Range.UsageMax : v.NotRange.Usage;
    const std::string count = v.ReportCount > 1 ? util::format(" x%u", static_cast<unsigned>(v.ReportCount)) : std::string();
    return util::format("%s %u bit%s %ld..%ld", usages(v.UsagePage, lo, hi).c_str(), static_cast<unsigned>(v.BitSize), count.c_str(),
                        static_cast<long>(v.LogicalMin), static_cast<long>(v.LogicalMax));
}

std::optional<ReportLayout> caps_layout(PHIDP_PREPARSED_DATA pp, std::string_view path) {
    HIDP_CAPS caps = {};
    if (HidP_GetCaps(pp, &caps) != HIDP_STATUS_SUCCESS) {
        return std::nullopt;
    }

    std::vector<uint8_t> ids;
    std::vector<std::string> summary;
    for (const auto& [kind, label] : REPORT_KINDS) {
        const int n = static_cast<int>(label.size());
        for (const HIDP_BUTTON_CAPS& b : button_caps(pp, kind)) {
            ids.push_back(b.ReportID);
            summary.push_back(util::format("%.*s id %u: buttons %s", n, label.data(), static_cast<unsigned>(b.ReportID), button_usages(b).c_str()));
        }
        for (const HIDP_VALUE_CAPS& v : value_caps(pp, kind)) {
            ids.push_back(v.ReportID);
            summary.push_back(util::format("%.*s id %u: value %s", n, label.data(), static_cast<unsigned>(v.ReportID), value_line(v).c_str()));
        }
    }
    // Id 0 means unnumbered reports.
    std::erase(ids, uint8_t{0});
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());

    const std::string lower = util::ascii_lower(path);
    ReportLayout l;
    l.transport = transport_of(lower);
    l.interface = interface_of(lower);
    l.input_len = caps.InputReportByteLength;
    l.output_len = caps.OutputReportByteLength;
    l.feature_len = caps.FeatureReportByteLength;
    l.report_ids = std::move(ids);
    l.descriptor = std::nullopt;
    l.summary = std::move(summary);
    return l;
}

} // namespace

// Report sizes, ids and caps of one collection; opened for queries only
// (no reads or writes). Windows does not expose the raw descriptor.
std::optional<ReportLayout> layout(std::string_view path) {
    const std::wstring name = wide(path);
    // A NUL-terminated path; access 0 only queries the device.
    const HANDLE raw = CreateFileW(name.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (raw == INVALID_HANDLE_VALUE) {
        return std::nullopt;
    }

    PHIDP_PREPARSED_DATA pp = nullptr;
    const bool got = HidD_GetPreparsedData(raw, &pp) != 0;
    // The handle is ours and no longer needed.
    CloseHandle(raw);
    if (!got) {
        return std::nullopt;
    }

    auto out = caps_layout(pp, path);
    // `pp` came from HidD_GetPreparsedData and is freed once.
    HidD_FreePreparsedData(pp);
    return out;
}

// Collections of devices with vendor id `vid` (descriptors only, nothing sent).
std::vector<Interface> interfaces(uint16_t vid) {
    const std::string tag = util::format("vid_%04x", static_cast<unsigned>(vid));
    std::vector<Interface> out;
    for (std::string& p : interface_paths()) {
        if (util::ascii_lower(p).find(tag) == std::string::npos) {
            continue;
        }
        if (auto i = describe(std::move(p), [](uint16_t, uint16_t) { return true; })) {
            out.push_back(std::move(*i));
        }
    }
    return out;
}

// Mouse collections (generic desktop / mouse) of every vendor, USB and
// Bluetooth only: a laptop's I²C touchpad is no mouse to configure.
std::vector<Interface> mice() {
    const auto mouse = [](uint16_t page, uint16_t usage) { return page == USAGE_PAGE_DESKTOP && usage == USAGE_MOUSE; };
    std::vector<Interface> out;
    for (std::string& p : interface_paths()) {
        if (!external(p)) {
            continue;
        }
        if (auto i = describe(std::move(p), mouse)) {
            out.push_back(std::move(*i));
        }
    }
    return out;
}

// Open read/write handle to one collection, with overlapped I/O so reads
// can time out. The handles are only used from the thread that owns the
// channel.
struct Channel::Impl {
    HANDLE handle = INVALID_HANDLE_VALUE;
    HANDLE event = nullptr;

    Impl(HANDLE h, HANDLE e) : handle(h), event(e) {}
    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;
    ~Impl() {
        CancelIoEx(handle, nullptr);
        CloseHandle(handle);
        CloseHandle(event);
    }

    // Waits for an overlapped operation; cancels it after `timeout`.
    std::optional<size_t> finish(OVERLAPPED& ov, bool started, std::chrono::milliseconds timeout) const {
        if (!started && GetLastError() != ERROR_IO_PENDING) {
            return std::nullopt;
        }
        const DWORD ms = static_cast<DWORD>(std::clamp<long long>(timeout.count(), 0, 0xFFFF'FFFFLL));
        // Timeout or a failed wait: cancel, so the blocking result below returns.
        if (WaitForSingleObject(event, ms) != WAIT_OBJECT_0) {
            CancelIoEx(handle, &ov);
        }
        DWORD n = 0;
        const BOOL ok = GetOverlappedResult(handle, &ov, &n, TRUE);
        if (ok == 0) {
            return std::nullopt;
        }
        return static_cast<size_t>(n);
    }

    OVERLAPPED overlapped() const {
        OVERLAPPED ov = {};
        ov.hEvent = event;
        return ov;
    }
};

Channel::Channel(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Channel::Channel(Channel&&) noexcept = default;
Channel& Channel::operator=(Channel&&) noexcept = default;
Channel::~Channel() = default;

namespace {

// Access that only queries a device and passes feature reports.
constexpr DWORD QUERY_ONLY = 0;

HANDLE open_handle(const std::wstring& name, DWORD access) {
    return CreateFileW(name.c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
}

} // namespace

std::optional<Channel> Channel::open(std::string_view path) {
    const std::wstring name = wide(path);
    HANDLE h = open_handle(name, GENERIC_READ | GENERIC_WRITE);
    if (h == INVALID_HANDLE_VALUE) {
        // Windows keeps mouse and keyboard collections for itself and
        // denies reading and writing them. Feature reports still pass
        // on a handle opened for queries: enough for a Razer mouse.
        h = open_handle(name, QUERY_ONLY);
    }
    if (h == INVALID_HANDLE_VALUE) {
        return std::nullopt;
    }
    // Manual-reset event for the overlapped operations.
    const HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (event == nullptr) {
        CloseHandle(h);
        return std::nullopt;
    }
    return Channel(std::make_unique<Impl>(h, event));
}

// Sends an output report (first byte = report id).
bool Channel::write(std::span<const uint8_t> report, std::chrono::milliseconds timeout) const {
    OVERLAPPED ov = impl_->overlapped();
    const bool started = WriteFile(impl_->handle, report.data(), static_cast<DWORD>(report.size()), nullptr, &ov) != 0;
    return impl_->finish(ov, started, timeout) == report.size();
}

// Next input report, or `None` after `timeout`.
std::optional<std::vector<uint8_t>> Channel::read(size_t len, std::chrono::milliseconds timeout) const {
    std::vector<uint8_t> buf(len, 0);
    OVERLAPPED ov = impl_->overlapped();
    const bool started = ReadFile(impl_->handle, buf.data(), static_cast<DWORD>(len), nullptr, &ov) != 0;
    const auto n = impl_->finish(ov, started, timeout);
    if (!n) {
        return std::nullopt;
    }
    buf.resize(std::min(*n, len));
    return buf;
}

bool Channel::set_feature(std::span<const uint8_t> report) const {
    // HidD_SetFeature takes a non-const buffer; it only reads it.
    return HidD_SetFeature(impl_->handle, const_cast<uint8_t*>(report.data()), static_cast<ULONG>(report.size())) != 0;
}

// Feature report into `buf`; `buf[0]` must hold the report id.
bool Channel::get_feature(std::span<uint8_t> buf) const {
    return HidD_GetFeature(impl_->handle, buf.data(), static_cast<ULONG>(buf.size())) != 0;
}

// No per-device permission to grant here.
Access access(uint16_t) {
    return Access::Granted;
}

// Nothing to install: devices open without a rule.
std::optional<std::string> grant_command(const std::filesystem::path&) {
    return std::nullopt;
}

} // namespace platform::hid

#ifdef WHISKER_TESTS
#include <thread>

#include "test.hpp"

namespace platform::hid {
namespace {

using Clock = std::chrono::steady_clock;

constexpr std::chrono::milliseconds QUICK{1};
constexpr std::chrono::milliseconds PATIENT{5000};
constexpr DWORD PIPE_QUOTA = 4096;
constexpr std::array<uint8_t, 8> REPORT = {0x04, 1, 2, 3, 4, 5, 6, 7};

// A duplex named pipe stands in for a HID collection: `Channel::open`
// opens it by path with overlapped I/O, as it opens a device.
struct FakeDevice {
    HANDLE server = INVALID_HANDLE_VALUE;
    std::string path;

    explicit FakeDevice(std::string_view tag) {
        path = util::format("\\\\.\\pipe\\whisker-test-%.*s-%lu", static_cast<int>(tag.size()), tag.data(), GetCurrentProcessId());
        server = CreateNamedPipeW(wide(path).c_str(), PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_WAIT, 1, PIPE_QUOTA, PIPE_QUOTA, 0, nullptr);
    }
    FakeDevice(const FakeDevice&) = delete;
    FakeDevice& operator=(const FakeDevice&) = delete;
    ~FakeDevice() {
        if (server != INVALID_HANDLE_VALUE) {
            CloseHandle(server);
        }
    }

    // The channel to it, connected.
    std::optional<Channel> open() const {
        auto ch = Channel::open(path);
        if (ch) {
            ConnectNamedPipe(server, nullptr);
        }
        return ch;
    }
};

// Each timed-out read is cancelled and over before its buffer dies: a
// read left pending would swallow the next report into freed memory.
TEST_CASE("a_timed_out_read_leaves_no_read_behind") {
    constexpr int ROUNDS = 50;
    const FakeDevice dev("read");
    auto ch = dev.open();
    CHECK(ch.has_value());
    if (!ch) {
        return;
    }

    for (int i = 0; i < ROUNDS; i++) {
        CHECK(!ch->read(REPORT.size(), QUICK).has_value());
    }

    DWORD n = 0;
    CHECK(WriteFile(dev.server, REPORT.data(), static_cast<DWORD>(REPORT.size()), &n, nullptr) != 0);
    const auto got = ch->read(REPORT.size(), PATIENT);
    CHECK(got == std::optional(std::vector<uint8_t>(REPORT.begin(), REPORT.end())));

    // The way back works too.
    CHECK(ch->write(REPORT, PATIENT));
    std::array<uint8_t, REPORT.size()> back = {};
    CHECK(ReadFile(dev.server, back.data(), static_cast<DWORD>(back.size()), &n, nullptr) != 0);
    CHECK(back == REPORT);
}

// A device gone mid-read ends the read at once, not at its timeout.
TEST_CASE("an_unplug_ends_a_pending_read") {
    constexpr std::chrono::milliseconds GAP{50};
    const FakeDevice dev("unplug");
    auto ch = dev.open();
    CHECK(ch.has_value());
    if (!ch) {
        return;
    }

    std::thread unplug([server = dev.server, GAP] {
        std::this_thread::sleep_for(GAP);
        DisconnectNamedPipe(server);
    });
    const auto started = Clock::now();
    CHECK(!ch->read(REPORT.size(), PATIENT).has_value());
    CHECK(Clock::now() - started < PATIENT / 2);
    unplug.join();
}

TEST_CASE("transport_and_interface_from_path") {
    const std::string_view usb = R"(\?\hid#vid_248a&pid_5b2f&mi_01&col02#a&2736500e&0&0001#{4d1e55b2-f16f-11cf-88cb-001111000030})";
    const std::string_view ble =
        R"(\?\hid#{00001812-0000-1000-8000-00805f9b34fb}_dev_vid&02045e_pid&0040_rev&0300_b66b18d71e00&col01#a&1&0000#{4d1e55b2-f16f-11cf-88cb-001111000030})";
    CHECK_EQ(transport_of(usb), Transport::Usb);
    CHECK(interface_of(usb) == std::optional<uint8_t>(uint8_t{1}));
    CHECK_EQ(transport_of(ble), Transport::Bluetooth);
    CHECK(interface_of(ble) == std::nullopt);
    CHECK_EQ(transport_of(R"(\?\hid#converteddevice&col01#1&2d595ca7&0&0000#{x})"), Transport::Other);
}

TEST_CASE("laptop_touchpads_are_not_mice") {
    // I²C HID touchpad ("HIDI2C Device"): an ACPI id, no USB vendor id.
    const std::string_view touchpad = R"(\?\hid#asue1306&col01#5&2501cc81&0&0000#{4d1e55b2-f16f-11cf-88cb-001111000030})";
    const std::string_view receiver = R"(\?\hid#vid_046d&pid_c52b&mi_01&col01#8&2cc9b1de&0&0000#{4d1e55b2-f16f-11cf-88cb-001111000030})";
    CHECK(!external(touchpad));
    CHECK(external(receiver));
}

// Windows keeps a mouse collection for itself: opening one for reading
// and writing is denied. Razer mice take their feature reports there.
TEST_CASE("a_mouse_collection_opens_for_features") {
    constexpr uint16_t DESKTOP = 0x01;
    constexpr uint16_t MOUSE = 0x02;

    // Nothing to check on a machine without a mouse (a build runner).
    for (const Interface& i : mice()) {
        if (i.usage_page != DESKTOP || i.usage != MOUSE) {
            continue;
        }
        CHECK(Channel::open(i.path).has_value());
    }
}

} // namespace
} // namespace platform::hid
#endif
