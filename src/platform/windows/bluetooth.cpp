// Battery of Bluetooth LE mice as Windows caches it from the standard
// GATT Battery Service. Works for any BLE mouse, no driver needed.
// The address comes from the HID path (see `hid_link`):
//
//   devnode   BTHLE\DEV_B66B18D71E00\…  property {104EA319-…} 2 = battery %
//
// Windows refreshes the value from time to time, so it can lag a little.
#include "platform/platform.hpp"

#include "platform/windows/internal.hpp"

#include <devpropdef.h>
#include <setupapi.h>

#include <algorithm>

#include "util.hpp"

namespace platform::bluetooth {

namespace {

using win::wide;

constexpr std::string_view ENUMERATOR = "BTHLE";
constexpr std::string_view DEVICE_TAG = "BTHLE\\DEV_";
constexpr size_t ID_CHARS = 512;

// Bluetooth device property set with the battery level (pid 2).
constexpr DEVPROPKEY BATTERY_KEY = {{0x104ea319, 0x6ee2, 0x4701, {0xbd, 0x47, 0x8d, 0xdb, 0xf4, 0x25, 0xbb, 0xe5}}, 2};

// DEVPKEY_Device_FriendlyName: the name shown in Bluetooth settings.
constexpr DEVPROPKEY NAME_KEY = {{0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};
constexpr size_t NAME_BYTES = 256;

// Rust `s.to_uppercase()` (device ids and addresses are ASCII).
std::string ascii_upper(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
        }
    }
    return out;
}

// Reads one property of the BTHLE devnode with this address into `out`;
// returns the number of bytes written.
std::optional<size_t> read_property(std::string_view address, const DEVPROPKEY& key, std::span<uint8_t> out) {
    const std::wstring enumerator = wide(ENUMERATOR);
    const std::string want = std::string(DEVICE_TAG) + ascii_upper(address);

    const HDEVINFO set = SetupDiGetClassDevsW(nullptr, enumerator.c_str(), nullptr, DIGCF_PRESENT | DIGCF_ALLCLASSES);
    if (set == INVALID_HANDLE_VALUE) {
        return std::nullopt;
    }

    std::optional<size_t> found;
    for (DWORD i = 0;; i++) {
        SP_DEVINFO_DATA dev = {};
        dev.cbSize = sizeof(SP_DEVINFO_DATA);
        if (SetupDiEnumDeviceInfo(set, i, &dev) == 0) {
            break;
        }

        wchar_t id[ID_CHARS] = {};
        if (SetupDiGetDeviceInstanceIdW(set, &dev, id, static_cast<DWORD>(ID_CHARS), nullptr) == 0) {
            continue;
        }
        const size_t len = wcsnlen(id, ID_CHARS);
        if (!ascii_upper(win::narrow(std::wstring_view(id, len))).starts_with(want)) {
            continue;
        }

        DEVPROPTYPE kind = 0;
        DWORD size = 0;
        const BOOL ok = SetupDiGetDevicePropertyW(set, &dev, &key, &kind, out.data(), static_cast<DWORD>(out.size()), &size, 0);
        if (ok != 0) {
            found = static_cast<size_t>(size);
            break;
        }
    }
    SetupDiDestroyDeviceInfoList(set);
    return found;
}

} // namespace

// Battery % Windows last read from the device with this address.
std::optional<uint8_t> battery(std::string_view address) {
    std::array<uint8_t, 1> value = {0};
    if (!read_property(address, BATTERY_KEY, value)) {
        return std::nullopt;
    }
    return std::min<uint8_t>(value[0], 100);
}

// Name of the device in Bluetooth settings, e.g. "AET-MS480BBT2".
std::optional<std::string> name(std::string_view address) {
    std::array<uint8_t, NAME_BYTES> buf = {};
    const auto n = read_property(address, NAME_KEY, buf);
    if (!n) {
        return std::nullopt;
    }
    // Rust slices `buf[..n]`; the OS never reports more than it was given.
    const size_t bytes = std::min(*n, NAME_BYTES);
    std::wstring units;
    for (size_t i = 0; i + 1 < bytes; i += 2) {
        const wchar_t u = static_cast<wchar_t>(buf[i] | (buf[i + 1] << 8));
        if (u == 0) {
            break;
        }
        units.push_back(u);
    }
    std::string s = win::narrow(units);
    if (s.empty()) {
        return std::nullopt;
    }
    return s;
}

} // namespace platform::bluetooth

#ifdef WHISKER_TESTS
#include <cstdio>

#include "test.hpp"

// Hardware probe: `whisker_tests --no-skip --test-case=bt_battery*`.
TEST_CASE("bt_battery" * doctest::skip()) {
    const auto b = platform::bluetooth::battery("B66B18D71E00");
    const auto n = platform::bluetooth::name("B66B18D71E00");
    // Rust `{:?}` of the two options.
    const std::string bs = b ? "Some(" + std::to_string(*b) + ")" : "None";
    const std::string ns = n ? "Some(\"" + *n + "\")" : "None";
    std::printf("battery = %s name = %s\n", bs.c_str(), ns.c_str());
}
#endif
