// Battery and name of Bluetooth mice from BlueZ on the system D-Bus.
// BlueZ publishes the level as `org.bluez.Battery1.Percentage` for
// devices with the GATT Battery Service (most BLE mice):
//
//   /org/bluez/hci0/dev_B6_6B_18_D7_1E_00
//     org.bluez.Device1   Address = "B6:6B:18:D7:1E:00", Alias = "…"
//     org.bluez.Battery1  Percentage = 87
//
// Without BlueZ or that interface the answer is `None`.
#include <gio/gio.h>

#include <algorithm>
#include <memory>

#include "platform/linux/internal.hpp"
#include "platform/platform.hpp"

namespace platform::bluetooth {

namespace {

constexpr const char* BLUEZ = "org.bluez";
constexpr const char* OBJECT_MANAGER = "org.freedesktop.DBus.ObjectManager";
constexpr std::string_view DEVICE_IFACE = "org.bluez.Device1";
constexpr std::string_view BATTERY_IFACE = "org.bluez.Battery1";
constexpr int CALL_TIMEOUT_MS = 1000;
constexpr uint8_t MAX_PERCENT = 100;

struct Unref {
    void operator()(GDBusConnection* c) const {
        g_object_unref(c);
    }
    void operator()(GVariant* v) const {
        g_variant_unref(v);
    }
};
using Var = std::unique_ptr<GVariant, Unref>;

// Rust `Variant::try_child_value(i)`: `None` past the end or for a non-container.
Var child(GVariant* v, size_t i) {
    if (v == nullptr || !g_variant_is_container(v) || i >= g_variant_n_children(v)) {
        return nullptr;
    }
    return Var(g_variant_get_child_value(v, i));
}

// Rust `Variant::str()`: string, object path or signature.
std::optional<std::string_view> str(GVariant* v) {
    const bool text = g_variant_is_of_type(v, G_VARIANT_TYPE_STRING) || g_variant_is_of_type(v, G_VARIANT_TYPE_OBJECT_PATH) ||
                      g_variant_is_of_type(v, G_VARIANT_TYPE_SIGNATURE);
    if (!text) {
        return std::nullopt;
    }
    return std::string_view(g_variant_get_string(v, nullptr));
}

// Rust `get::<String>()`.
std::optional<std::string> string_of(GVariant* v) {
    if (v == nullptr || !g_variant_is_of_type(v, G_VARIANT_TYPE_STRING)) {
        return std::nullopt;
    }
    return std::string(g_variant_get_string(v, nullptr));
}

// `"B66B18D71E00"` as BlueZ writes it: `"B6:6B:18:D7:1E:00"`.
std::string colon_address(std::string_view address) {
    const std::string hex(address);
    std::string upper;
    for (char c : hex) {
        upper.push_back(c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c);
    }

    // Byte pairs; a pair that splits a character is dropped (`from_utf8`).
    std::string out;
    for (size_t i = 0; i < upper.size(); i += 2) {
        const std::string_view pair = std::string_view(upper).substr(i, 2);
        if (!sys::valid_utf8(pair)) {
            continue;
        }
        if (!out.empty()) {
            out.push_back(':');
        }
        out.append(pair);
    }
    return out;
}

// Value under `key` in a string-keyed dictionary (`a{s*}`), unboxed
// from its `v` wrapper.
Var lookup(GVariant* dict, std::string_view key) {
    // Rust `iter()` asserts a container.
    if (dict == nullptr || !g_variant_is_container(dict)) {
        return nullptr;
    }
    const size_t n = g_variant_n_children(dict);
    for (size_t i = 0; i < n; i++) {
        const Var entry(g_variant_get_child_value(dict, i));
        const Var k = child(entry.get(), 0);
        if (k == nullptr || str(k.get()) != key) {
            continue;
        }
        Var value = child(entry.get(), 1);
        if (value == nullptr) {
            return nullptr;
        }
        if (g_variant_is_of_type(value.get(), G_VARIANT_TYPE_VARIANT)) {
            return Var(g_variant_get_variant(value.get()));
        }
        return value;
    }
    return nullptr;
}

// Interfaces (`a{sa{sv}}`) of the BlueZ device with this address.
Var device(std::string_view address) {
    const std::string want = colon_address(address);
    const std::unique_ptr<GDBusConnection, Unref> bus(g_bus_get_sync(G_BUS_TYPE_SYSTEM, nullptr, nullptr));
    if (bus == nullptr) {
        return nullptr;
    }
    GError* err = nullptr;
    const Var reply(g_dbus_connection_call_sync(bus.get(), BLUEZ, "/", OBJECT_MANAGER, "GetManagedObjects", nullptr, nullptr, G_DBUS_CALL_FLAGS_NONE,
                                                CALL_TIMEOUT_MS, nullptr, &err));
    g_clear_error(&err);
    if (reply == nullptr) {
        return nullptr;
    }

    // `(a{oa{sa{sv}}})`: object path -> interface -> properties.
    const Var objects = child(reply.get(), 0);
    if (objects == nullptr) {
        return nullptr;
    }
    const size_t n = g_variant_n_children(objects.get());
    for (size_t i = 0; i < n; i++) {
        const Var entry(g_variant_get_child_value(objects.get(), i));
        Var ifaces = child(entry.get(), 1);
        if (ifaces == nullptr) {
            continue;
        }
        const Var dev = lookup(ifaces.get(), DEVICE_IFACE);
        const Var addr = lookup(dev.get(), "Address");
        const auto a = string_of(addr.get());
        const auto same = [&](std::string_view s) { return util::ascii_lower(s) == util::ascii_lower(want); };
        if (a && same(*a)) {
            return ifaces;
        }
    }
    return nullptr;
}

Var property(std::string_view address, std::string_view iface, std::string_view name) {
    const Var dev = device(address);
    const Var props = lookup(dev.get(), iface);
    return lookup(props.get(), name);
}

} // namespace

std::optional<uint8_t> battery(std::string_view address) {
    const Var pct = property(address, BATTERY_IFACE, "Percentage");
    if (pct == nullptr || !g_variant_is_of_type(pct.get(), G_VARIANT_TYPE_BYTE)) {
        return std::nullopt;
    }
    return std::min(g_variant_get_byte(pct.get()), MAX_PERCENT);
}

std::optional<std::string> name(std::string_view address) {
    const Var alias = property(address, DEVICE_IFACE, "Alias");
    return util::filter(string_of(alias.get()), [](const std::string& s) { return !s.empty(); });
}

} // namespace platform::bluetooth

#ifdef WHISKER_TESTS
#include "test.hpp"

using namespace platform::bluetooth;

TEST_CASE("address_gets_colons") {
    CHECK_EQ(colon_address("b66b18d71e00"), "B6:6B:18:D7:1E:00");
}

TEST_CASE("no_bluez_is_none") {
    CHECK(battery("000000000000") == std::nullopt);
}

#endif
