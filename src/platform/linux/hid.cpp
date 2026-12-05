// Linux HID access over hidraw: enumerate `/sys/class/hidraw` (sysfs
// only, nothing opened or sent), exchange reports through `/dev/hidrawN`
// with `read`/`write` and the `HIDIOC*FEATURE` ioctls. Knows nothing
// about any protocol.
//
// One hidraw node carries all top-level collections of a device; each
// collection becomes its own `Interface`, all with the node's path. Bluetooth devices get their address appended in the shape
// `hid_link` reads from Windows paths:
//
//   /dev/hidraw3                                  USB / receiver
//   /dev/hidraw4#{00001812-linux}_b66b18d71e00    Bluetooth (HID_UNIQ)
//
//   /sys/class/hidraw/hidraw3/device -> …/1-2:1.1/0003:248A:5B2F.0007
//        uevent (HID_ID, HID_NAME, HID_UNIQ), report_descriptor
//     ..  USB interface: bInterfaceNumber
//     ../.. USB device: manufacturer, product, serial, bcdDevice
//
// Report layout follows Windows and hidapi: byte 0 is the report id, 0
// for devices without ids. Opening needs read/write access to the node
// (a udev `uaccess` rule); without it `Channel::open` fails cleanly.
#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>

#include "hid_link.hpp"
#include "platform/linux/internal.hpp"
#include "platform/platform.hpp"

// Other architectures lay out `_IOC` differently.
#if !(defined(__x86_64__) || defined(__i386__) || defined(__aarch64__) || defined(__arm__) || (defined(__riscv) && __riscv_xlen == 64))
#error "hidraw ioctl numbers assume the asm-generic _IOC layout"
#endif

namespace platform::hid {

namespace fs = std::filesystem;
using ::hid_link::DeviceInfo;
using ::hid_link::Interface;
using ::hid_link::ReportLayout;
using ::hid_link::Transport;

namespace {

constexpr std::string_view CLASS_DIR = "/sys/class/hidraw";
constexpr std::string_view DEV_DIR = "/dev";
// Marks a Bluetooth path for `hid_link::bt_address` (HID-over-GATT tag).
constexpr std::string_view BT_TAG = "#{00001812-linux}_";
constexpr uint16_t USAGE_PAGE_DESKTOP = 0x01;
constexpr uint16_t USAGE_MOUSE = 0x02;
// `BUS_*` from `linux/input.h`, the first field of `HID_ID`.
constexpr uint16_t BUS_USB = 0x03;
constexpr uint16_t BUS_BLUETOOTH = 0x05;
constexpr size_t ADDRESS_LEN = 12;
// Largest report hidraw hands out (`HID_MAX_BUFFER_SIZE`).
constexpr size_t MAX_REPORT = 16384;
// `_IOC` fields (asm-generic layout: x86, ARM, RISC-V).
constexpr uint64_t IOC_WRITE = 1;
constexpr uint64_t IOC_READ = 2;
constexpr uint64_t IOC_DIR_SHIFT = 30;
constexpr uint64_t IOC_SIZE_SHIFT = 16;
constexpr uint64_t IOC_TYPE_SHIFT = 8;
constexpr uint64_t HID_IOC_TYPE = 'H';
constexpr uint64_t NR_SET_FEATURE = 0x06;
constexpr uint64_t NR_GET_FEATURE = 0x07;
// udev rule granting the seat user the catalogue vendors' hidraw nodes
// and mouse evdev nodes (`TAG+="uaccess"`).
constexpr unsigned char RULES_BYTES[] = {
#embed "bundle/linux/70-whisker.rules"
};
const std::string_view RULES(reinterpret_cast<const char*>(RULES_BYTES), sizeof RULES_BYTES);
constexpr std::string_view RULES_NAME = "70-whisker.rules";
constexpr std::string_view RULES_DIR = "/etc/udev/rules.d";
// Applies the new rule to devices already connected.
constexpr std::string_view RELOAD = "sudo udevadm control --reload && sudo udevadm trigger --subsystem-match=hidraw --subsystem-match=input";
#ifndef NDEBUG
// Debug builds: act as if the rule were missing (snapshots in WSL).
constexpr const char* DENY_VAR = "WHISKER_DENY_HID";
#endif

using Clock = std::chrono::steady_clock;

// `_IOC(READ | WRITE, 'H', nr, len)`: the feature ioctls carry the length.
constexpr uint64_t feature_ioctl(uint64_t nr, size_t len) {
    return ((IOC_READ | IOC_WRITE) << IOC_DIR_SHIFT) | (static_cast<uint64_t>(len) << IOC_SIZE_SHIFT) | (HID_IOC_TYPE << IOC_TYPE_SHIFT) | nr;
}

// `aa:bb:cc:dd:ee:ff` as `"AABBCCDDEEFF"`.
std::optional<std::string> address_of(std::string_view uniq) {
    std::string hex;
    for (char c : uniq) {
        if (c != '-' && c != ':') {
            hex.push_back(c);
        }
    }
    if (hex.size() != ADDRESS_LEN) {
        return std::nullopt;
    }
    for (char c : hex) {
        const bool digit = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        if (!digit) {
            return std::nullopt;
        }
    }
    for (char& c : hex) {
        if (c >= 'a' && c <= 'f') {
            c = static_cast<char>(c - 'a' + 'A');
        }
    }
    return hex;
}

Transport transport_of(uint16_t bus) {
    switch (bus) {
    case BUS_USB:
        return Transport::Usb;
    case BUS_BLUETOOTH:
        return Transport::Bluetooth;
    default:
        return Transport::Other;
    }
}

std::optional<std::string> read_trimmed(const fs::path& path) {
    const auto s = sys::read_text(path);
    if (!s) {
        return std::nullopt;
    }
    const std::string_view t = sys::trim(*s);
    if (t.empty()) {
        return std::nullopt;
    }
    return std::string(t);
}

// sysfs facts of one hidraw node.
struct Node {
    // `hidraw3`.
    std::string name;
    // The HID device folder (canonical).
    fs::path dir;
    uint16_t bus = 0;
    uint16_t vid = 0;
    uint16_t pid = 0;
    // `HID_NAME`: manufacturer and product as one string.
    std::string hid_name;
    // `HID_UNIQ`: serial, or the Bluetooth address.
    std::string uniq;

    std::string path() const {
        const std::string dev = std::string(DEV_DIR) + "/" + name;
        const auto a = address_of(uniq);
        if (!a || bus != BUS_BLUETOOTH) {
            return dev;
        }
        return dev + std::string(BT_TAG) + util::ascii_lower(*a);
    }

    std::optional<std::vector<uint8_t>> descriptor() const {
        const auto bytes = sys::read_file(dir / "report_descriptor");
        if (!bytes) {
            return std::nullopt;
        }
        return std::vector<uint8_t>(bytes->begin(), bytes->end());
    }

    // USB interface and device folders above the HID device.
    std::optional<std::pair<fs::path, fs::path>> usb_dirs() const {
        if (bus != BUS_USB) {
            return std::nullopt;
        }
        const auto interface = sys::parent(dir);
        if (!interface) {
            return std::nullopt;
        }
        const auto device = sys::parent(*interface);
        if (!device) {
            return std::nullopt;
        }
        return std::pair(*interface, *device);
    }

    DeviceInfo info() const {
        const auto usb = usb_dirs();
        const auto attr = [&](std::string_view k) -> std::optional<std::string> {
            if (!usb) {
                return std::nullopt;
            }
            return read_trimmed(usb->second / k);
        };
        const auto bcd = attr("bcdDevice");
        const uint16_t version = bcd ? sys::parse_uint<uint16_t>(*bcd, 16).value_or(0) : 0;
        return DeviceInfo{
            .vid = vid,
            .pid = pid,
            .version = version,
            .manufacturer = attr("manufacturer").value_or(""),
            .product = attr("product").value_or(hid_name),
            .serial = attr("serial").value_or(uniq),
            .bt_address = std::nullopt,
        };
    }

    // Collections of the node, read from sysfs only.
    std::vector<Interface> describe() const {
        const std::string p = path();
        const DeviceInfo i = info();
        const std::vector<uint8_t> desc = descriptor().value_or(std::vector<uint8_t>{});
        std::vector<Interface> out;
        for (const auto& c : descriptor::collections(desc)) {
            out.push_back(Interface{.path = p, .info = i, .usage_page = c.usage_page, .usage = c.usage, .output_len = c.output_len, .feature_len = c.feature_len});
        }
        return out;
    }
};

// `HID_ID=0003:0000248A:00005B2F` -> (bus, vid, pid).
std::optional<std::tuple<uint16_t, uint16_t, uint16_t>> parse_hid_id(std::string_view v) {
    const auto f = util::split(v, ':');
    std::array<uint16_t, 3> out{};
    for (size_t i = 0; i < out.size(); i++) {
        if (i >= f.size()) {
            return std::nullopt;
        }
        const auto x = sys::parse_uint<uint32_t>(f[i], 16);
        if (!x) {
            return std::nullopt;
        }
        out[i] = static_cast<uint16_t>(*x);
    }
    return std::tuple(out[0], out[1], out[2]);
}

std::optional<std::string_view> uevent_value(std::string_view uevent, std::string_view key) {
    for (std::string_view l : sys::lines(uevent)) {
        const auto rest = util::strip_prefix(l, key);
        if (!rest) {
            continue;
        }
        if (const auto v = util::strip_prefix(*rest, "=")) {
            return v;
        }
    }
    return std::nullopt;
}

std::optional<Node> node(std::string_view name) {
    std::error_code e;
    const fs::path dir = fs::canonical(fs::path(CLASS_DIR) / name / "device", e);
    if (e) {
        return std::nullopt;
    }
    const auto uevent = sys::read_text(dir / "uevent");
    if (!uevent) {
        return std::nullopt;
    }
    const auto hid_id = uevent_value(*uevent, "HID_ID");
    if (!hid_id) {
        return std::nullopt;
    }
    const auto ids = parse_hid_id(*hid_id);
    if (!ids) {
        return std::nullopt;
    }
    const auto [bus, vid, pid] = *ids;
    const auto text = [&](std::string_view k) { return std::string(sys::trim(uevent_value(*uevent, k).value_or(""))); };
    return Node{.name = std::string(name), .dir = dir, .bus = bus, .vid = vid, .pid = pid, .hid_name = text("HID_NAME"), .uniq = text("HID_UNIQ")};
}

// Rust `read_dir` names that are UTF-8 (`into_string().ok()`).
std::vector<std::string> dir_names(std::string_view dir) {
    std::vector<std::string> names;
    DIR* d = ::opendir(std::string(dir).c_str());
    if (d == nullptr) {
        return names;
    }
    while (const dirent* e = ::readdir(d)) {
        const std::string_view n = e->d_name;
        if (n == "." || n == ".." || !sys::valid_utf8(n)) {
            continue;
        }
        names.emplace_back(n);
    }
    ::closedir(d);
    return names;
}

// All hidraw nodes, `hidraw0` first.
std::vector<Node> nodes() {
    std::vector<std::string> names = dir_names(CLASS_DIR);
    std::ranges::sort(names, [](const std::string& a, const std::string& b) { return std::pair(a.size(), a) < std::pair(b.size(), b); });
    std::vector<Node> out;
    for (const std::string& n : names) {
        if (auto x = node(n)) {
            out.push_back(std::move(*x));
        }
    }
    return out;
}

// Read and write permission on `path` for this user (ACLs included).
std::error_code may_open(const fs::path& path) {
    if (path.native().find('\0') != std::string::npos) {
        return std::make_error_code(std::errc::invalid_argument);
    }
    if (::access(path.c_str(), R_OK | W_OK) == 0) {
        return {};
    }
    return {errno, std::generic_category()};
}

// Denied when nodes exist and every one refuses for lack of permission.
platform::Access verdict(const std::vector<std::error_code>& results) {
    // Rust `ErrorKind::PermissionDenied`: EACCES and EPERM.
    const auto refused = [](const std::error_code& r) { return r == std::errc::permission_denied || r == std::errc::operation_not_permitted; };
    if (!results.empty() && std::ranges::all_of(results, refused)) {
        return platform::Access::Denied;
    }
    return platform::Access::Granted;
}

// `it's` -> `'it'\''s'`: one shell word whatever the path holds.
std::string shell_quote(std::string_view s) {
    std::string out = "'";
    for (char c : s) {
        if (c == '\'') {
            out += "'\\''";
            continue;
        }
        out.push_back(c);
    }
    out.push_back('\'');
    return out;
}

// `sudo install` of the rules file at `src`, then reload and trigger.
std::string install_command(const fs::path& src) {
    // Rust `to_string_lossy`.
    const std::string lossy = utf8::encode(utf8::chars(src.native()));
    return "sudo install -m 644 " + shell_quote(lossy) + " " + std::string(RULES_DIR) + "/" + std::string(RULES_NAME) + " && " + std::string(RELOAD);
}

// `hidraw3` from a path made by `Node::path`.
std::optional<std::string_view> node_name(std::string_view path) {
    const std::string_view dev = path.substr(0, path.find('#'));
    const auto rest = util::strip_prefix(dev, DEV_DIR);
    if (!rest) {
        return std::nullopt;
    }
    const auto name = util::strip_prefix(*rest, "/");
    if (!name || !name->starts_with("hidraw") || name->find('/') != std::string_view::npos) {
        return std::nullopt;
    }
    return name;
}

} // namespace

std::vector<Interface> interfaces(uint16_t vid) {
    std::vector<Interface> out;
    for (const Node& n : nodes()) {
        if (n.vid != vid) {
            continue;
        }
        for (Interface& i : n.describe()) {
            out.push_back(std::move(i));
        }
    }
    return out;
}

std::vector<Interface> mice() {
    std::vector<Interface> out;
    for (const Node& n : nodes()) {
        if (transport_of(n.bus) == Transport::Other) {
            continue;
        }
        for (Interface& i : n.describe()) {
            if (i.usage_page == USAGE_PAGE_DESKTOP && i.usage == USAGE_MOUSE) {
                out.push_back(std::move(i));
            }
        }
    }
    return out;
}

platform::Access access(uint16_t vid) {
#ifndef NDEBUG
    if (std::getenv(DENY_VAR) != nullptr) {
        return platform::Access::Denied;
    }
#endif
    std::vector<std::error_code> results;
    for (const Node& n : nodes()) {
        if (n.vid == vid) {
            results.push_back(may_open(fs::path(DEV_DIR) / n.name));
        }
    }
    return verdict(results);
}

std::optional<std::string> grant_command(const fs::path& dir) {
    const fs::path path = dir / RULES_NAME;
    std::error_code e;
    fs::create_directories(dir, e);
    if (e) {
        return std::nullopt;
    }
    if (sys::write_file(path, RULES)) {
        return std::nullopt;
    }
    return install_command(path);
}

std::optional<ReportLayout> layout(std::string_view path) {
    const auto name = node_name(path);
    if (!name) {
        return std::nullopt;
    }
    const auto n = node(*name);
    if (!n) {
        return std::nullopt;
    }
    auto desc = n->descriptor();
    if (!desc) {
        return std::nullopt;
    }
    const auto tops = descriptor::collections(*desc);
    const auto longest = [&](size_t descriptor::Collection::* f) {
        size_t m = 0;
        for (const auto& c : tops) {
            m = std::max(m, c.*f);
        }
        return m;
    };
    std::optional<uint8_t> interface;
    if (const auto usb = n->usb_dirs()) {
        if (const auto v = read_trimmed(usb->first / "bInterfaceNumber")) {
            interface = sys::parse_uint<uint8_t>(*v, 16);
        }
    }

    ReportLayout out{
        .transport = transport_of(n->bus),
        .interface = interface,
        .input_len = longest(&descriptor::Collection::input_len),
        .output_len = longest(&descriptor::Collection::output_len),
        .feature_len = longest(&descriptor::Collection::feature_len),
        .report_ids = ::hid_link::report_ids(*desc),
        .descriptor = std::nullopt,
        .summary = {},
    };
    out.descriptor = std::move(desc);
    return out;
}

// ---- Channel -------------------------------------------------------------------

// Open hidraw node.
struct Channel::Impl {
    int fd = -1;
    // The device uses report ids; otherwise input reports get a 0 prepended.
    bool numbered = false;

    ~Impl() {
        if (fd >= 0) {
            ::close(fd);
        }
    }

    // Waits until the node is ready for `events`, at most `timeout`.
    bool wait(short events, Clock::duration timeout) const {
        const auto start = Clock::now();
        while (true) {
            const auto left = std::max(timeout - (Clock::now() - start), Clock::duration::zero());
            pollfd p{.fd = fd, .events = events, .revents = 0};
            const auto ms = std::min<int64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(left).count(), std::numeric_limits<int>::max());
            const int n = ::poll(&p, 1, static_cast<int>(ms));
            if (n > 0) {
                return (p.revents & events) != 0;
            }
            const bool interrupted = n < 0 && errno == EINTR;
            if (!interrupted || left == Clock::duration::zero()) {
                return false;
            }
        }
    }
};

Channel::Channel(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Channel::Channel(Channel&&) noexcept = default;
Channel& Channel::operator=(Channel&&) noexcept = default;
Channel::~Channel() = default;

std::optional<Channel> Channel::open(std::string_view path) {
    const auto name = node_name(path);
    if (!name) {
        return std::nullopt;
    }
    const auto n = node(*name);
    const auto desc = n ? n->descriptor() : std::nullopt;
    const bool numbered = desc && !::hid_link::report_ids(*desc).empty();
    const fs::path dev = fs::path(DEV_DIR) / *name;
    const int fd = ::open(dev.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        return std::nullopt;
    }
    auto impl = std::make_unique<Impl>();
    impl->fd = fd;
    impl->numbered = numbered;
    return Channel(std::move(impl));
}

bool Channel::write(std::span<const uint8_t> report, std::chrono::milliseconds timeout) const {
    if (report.empty() || !impl_->wait(POLLOUT, timeout)) {
        return false;
    }
    const ssize_t n = ::write(impl_->fd, report.data(), report.size());
    return n >= 0 && static_cast<size_t>(n) == report.size();
}

std::optional<std::vector<uint8_t>> Channel::read(size_t len, std::chrono::milliseconds timeout) const {
    const auto start = Clock::now();
    std::vector<uint8_t> buf(MAX_REPORT, 0);
    while (true) {
        const auto elapsed = Clock::now() - start;
        if (elapsed > timeout) {
            return std::nullopt;
        }
        if (!impl_->wait(POLLIN, timeout - elapsed)) {
            return std::nullopt;
        }
        // Another reader may have taken it: wait again.
        const ssize_t n = ::read(impl_->fd, buf.data(), buf.size());
        if (n < 0) {
            continue;
        }
        std::vector<uint8_t> r;
        r.reserve(static_cast<size_t>(n) + 1);
        // Unnumbered reports: prepend id 0, as Windows does.
        if (!impl_->numbered) {
            r.push_back(0);
        }
        r.insert(r.end(), buf.begin(), buf.begin() + n);
        if (r.size() > len) {
            r.resize(len);
        }
        return r;
    }
}

bool Channel::set_feature(std::span<const uint8_t> report) const {
    if (report.empty() || report.size() >= MAX_REPORT) {
        return false;
    }
    // The kernel reads `report.size()` bytes from the pointer.
    const int n = ::ioctl(impl_->fd, static_cast<unsigned long>(feature_ioctl(NR_SET_FEATURE, report.size())), report.data());
    return n >= 0;
}

bool Channel::get_feature(std::span<uint8_t> buf) const {
    if (buf.empty() || buf.size() >= MAX_REPORT) {
        return false;
    }
    // The kernel writes at most `buf.size()` bytes.
    const int n = ::ioctl(impl_->fd, static_cast<unsigned long>(feature_ioctl(NR_GET_FEATURE, buf.size())), buf.data());
    return n >= 0;
}

} // namespace platform::hid

#ifdef WHISKER_TESTS
#include <sys/socket.h>
#include <unistd.h>

#include <thread>

#include "test.hpp"

using namespace platform::hid;

TEST_CASE("hid_id_fields") {
    CHECK((parse_hid_id("0003:0000248A:00005B2F") == std::tuple<uint16_t, uint16_t, uint16_t>(0x03, 0x248A, 0x5B2F)));
    CHECK(parse_hid_id("0005:xyz") == std::nullopt);
}

TEST_CASE("path_round_trip") {
    CHECK(node_name("/dev/hidraw3") == std::optional<std::string_view>("hidraw3"));
    CHECK(node_name("/dev/hidraw4#{00001812-linux}_b66b18d71e00") == std::optional<std::string_view>("hidraw4"));
    CHECK(node_name("/dev/sda") == std::nullopt);
    CHECK(node_name("/dev/hidraw0/../sda") == std::nullopt);
    CHECK(address_of("b6:6b:18:d7:1e:00") == std::optional<std::string>("B66B18D71E00"));
}

TEST_CASE("bluetooth_path_carries_the_address") {
    Node n{.name = "hidraw4", .dir = {}, .bus = BUS_BLUETOOTH, .vid = 1, .pid = 2, .hid_name = "", .uniq = "b6:6b:18:d7:1e:00"};
    CHECK_EQ(n.path(), "/dev/hidraw4#{00001812-linux}_b66b18d71e00");
    Node usb = n;
    usb.bus = BUS_USB;
    CHECK_EQ(usb.path(), "/dev/hidraw4");
}

TEST_CASE("feature_ioctl_numbers_match_the_kernel") {
    // HIDIOCSFEATURE(33) / HIDIOCGFEATURE(33) on x86-64.
    CHECK_EQ(feature_ioctl(NR_SET_FEATURE, 33), uint64_t{0xC021'4806});
    CHECK_EQ(feature_ioctl(NR_GET_FEATURE, 33), uint64_t{0xC021'4807});
}

TEST_CASE("denied_only_when_no_node_opens") {
    const auto denied = [] { return std::make_error_code(std::errc::permission_denied); };
    CHECK(verdict({}) == platform::Access::Granted);
    CHECK(verdict({denied()}) == platform::Access::Denied);
    CHECK(verdict({denied(), std::error_code{}}) == platform::Access::Granted);
    // Gone in between: not a permission problem.
    CHECK(verdict({std::make_error_code(std::errc::no_such_file_or_directory)}) == platform::Access::Granted);
}

TEST_CASE("command_quotes_the_rules_path") {
    const std::string c = install_command("/home/o'neil/.config/Whisker/70-whisker.rules");
    CHECK(c.starts_with("sudo install -m 644 '/home/o'\\''neil/.config/Whisker/70-whisker.rules' /etc/udev/rules.d/70-whisker.rules && "));
    CHECK(c.ends_with(RELOAD));
}

TEST_CASE("grant_writes_the_rules") {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / util::format("whisker-udev-%d", static_cast<int>(::getpid()));
    const std::string cmd = util::must(grant_command(dir));
    CHECK(platform::sys::read_text(dir / RULES_NAME) == std::optional<std::string>(std::string(RULES)));
    CHECK(cmd.find(RULES_NAME) != std::string::npos);
    std::error_code e;
    std::filesystem::remove_all(dir, e);
}

namespace {

// A channel over `fd` (a pipe or socket standing in for a hidraw node).
Channel fake_channel(int fd) {
    auto impl = std::make_unique<Channel::Impl>();
    impl->fd = fd;
    return Channel(std::move(impl));
}

} // namespace

TEST_CASE("reports_cross_to_the_worker_in_order") {
    // SEQPACKET keeps report boundaries, as hidraw does.
    int fds[2];
    CHECK_EQ(::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, fds), 0);
    constexpr uint8_t REPORTS = 200;
    std::vector<std::vector<uint8_t>> got;
    // The channel moves to the worker, as the mouse service does.
    std::thread worker([ch = fake_channel(fds[0]), &got] {
        while (got.size() < REPORTS) {
            auto r = ch.read(4, std::chrono::seconds(5));
            if (!r) {
                return;
            }
            got.push_back(std::move(*r));
        }
    });
    for (uint8_t i = 0; i < REPORTS; i++) {
        const uint8_t report[3] = {i, 0xAA, 0x55};
        CHECK_EQ(::write(fds[1], report, sizeof report), ssize_t{3});
    }
    worker.join();
    ::close(fds[1]);

    CHECK_EQ(got.size(), size_t{REPORTS});
    bool ordered = true;
    for (size_t i = 0; i < got.size(); i++) {
        // Unnumbered: id 0 prepended, then cut to `len`.
        ordered = ordered && got[i] == std::vector<uint8_t>{0, static_cast<uint8_t>(i), 0xAA, 0x55};
    }
    CHECK(ordered);
}

TEST_CASE("unplug_ends_a_pending_read") {
    int fds[2];
    CHECK_EQ(::pipe2(fds, O_CLOEXEC | O_NONBLOCK), 0);
    const auto start = std::chrono::steady_clock::now();
    std::optional<std::vector<uint8_t>> r = std::vector<uint8_t>{};
    std::thread worker([ch = fake_channel(fds[0]), &r] { r = ch.read(8, std::chrono::seconds(10)); });
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    // The device goes away: the node hangs up.
    ::close(fds[1]);
    worker.join();

    CHECK(r == std::nullopt);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(5));
}

TEST_CASE("no_devices_is_not_an_error") {
    // WSL and containers have no hidraw nodes; this must not panic.
    (void)mice();
    CHECK(!Channel::open("/dev/hidraw999"));
    CHECK(!layout("/dev/hidraw999"));
    CHECK(access(0xFFFF) == platform::Access::Granted);
}

#endif
