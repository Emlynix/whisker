// HID driver: finds the mouse configuration interface and moves raw
// 33-byte feature reports. Knows nothing about what the bytes mean.
// OS access goes through `raw` (enumeration and report I/O).
//
// BLE mice carry their Bluetooth address in the Windows HID path:
//
//   \?\hid#{00001812-…}_dev_vid&02045e_pid&0040_rev&0300_b66b18d71e00&col01#…
//                                           address ^^^^^^^^^^^^
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "platform/platform.hpp"
#include "protocol.hpp"

namespace hid_link {

// Identity of a USB HID device, as reported by the OS.
struct DeviceInfo {
    uint16_t vid = 0;
    uint16_t pid = 0;
    // `bcdDevice`: firmware release of the receiver or cable device.
    uint16_t version = 0;
    std::string manufacturer;
    std::string product;
    std::string serial;
    // Bluetooth LE address for mice connected over Bluetooth.
    std::optional<std::string> bt_address;

    bool operator==(const DeviceInfo&) const = default;
};

// One HID top-level collection of a device.
struct Interface {
    std::string path;
    DeviceInfo info;
    uint16_t usage_page = 0;
    uint16_t usage = 0;
    size_t output_len = 0;
    size_t feature_len = 0;
};

// How a device is connected.
enum class Transport {
    Usb,
    Bluetooth,
    Other,
};

// Report sizes, ids and caps of one collection, for bug reports.
// Read from descriptors only.
struct ReportLayout {
    Transport transport = Transport::Other;
    // USB interface number (`bInterfaceNumber`), where known.
    std::optional<uint8_t> interface;
    size_t input_len = 0;
    size_t output_len = 0;
    size_t feature_len = 0;
    // Report ids of input, output and feature reports, sorted, distinct;
    // empty for unnumbered reports.
    std::vector<uint8_t> report_ids;
    // Raw report descriptor where the OS exposes it (Linux; not Windows).
    std::optional<std::vector<uint8_t>> descriptor;
    // Short caps lines, e.g. `"input id 2: buttons 0x09:0x01-0x05"`.
    // Never holds paths or serials.
    std::vector<std::string> summary;

    bool operator==(const ReportLayout&) const = default;
};

// One physical mouse: its mouse collection(s) plus the sibling
// collections (vendor pages etc.) of the same device, mouse first.
struct HidDevice {
    DeviceInfo info;
    std::vector<std::pair<Interface, ReportLayout>> collections;
};

// Generic HID access for mouse drivers: find interfaces by vendor and
// usage, then exchange input/output or feature reports with timeouts.
namespace raw {
using ::hid_link::Interface;
using ::platform::hid::Channel;

// Collections of a vendor; none in demo mode.
inline std::vector<Interface> interfaces(uint16_t vid) {
    if (::platform::demo()) {
        return {};
    }
    return ::platform::hid::interfaces(vid);
}
} // namespace raw

class HidLink {
public:
    static HidLink new_();

    // Identity of the opened device, if any.
    const DeviceInfo* info() const;

    bool is_present();

    bool send(const std::array<uint8_t, protocol::REPORT_LEN>& frame);

    // Sends a request and reads the reply report.
    std::optional<std::array<uint8_t, protocol::REPORT_LEN>> query(const std::array<uint8_t, protocol::REPORT_LEN>& frame);

private:
    HidLink() = default;

    // Opens the config interface if needed.
    const ::platform::hid::Channel* ensure_open();

    std::optional<::platform::hid::Channel> dev_;
    std::optional<DeviceInfo> info_;
};

// Connected mice (HID mouse collections), one entry per VID:PID.
// Only descriptors are read; nothing is sent to these devices.
std::vector<DeviceInfo> list_mice();

// Connected mice as in `list_mice`, each with every collection of the
// same VID:PID (and Bluetooth address) and its report layout.
// Descriptors only; nothing is opened for I/O or sent.
std::vector<HidDevice> mouse_devices();

// Report ids declared in a raw report descriptor, sorted, distinct.
// Walks short items for Report ID (`0x85 id`); skips long items; stops
// at a truncated item, so garbage never panics.
std::vector<uint8_t> report_ids(std::span<const uint8_t> desc);

} // namespace hid_link
