// Session D-Bus services over GIO: the desktop portal's colour scheme
// and its change signal, desktop notifications and their clicks.
// A missing service (e.g. no portal, no notification daemon) only means
// "no answer"; nothing here fails loudly.
//
//   org.freedesktop.portal.Desktop   Settings.ReadOne / SettingChanged
//   org.freedesktop.Notifications    Notify -> id, ActionInvoked(id, key)
#include <gio/gio.h>

#include <algorithm>
#include <memory>
#include <string>

#include "whisker.hpp"
#include "platform/linux/internal.hpp"

namespace platform::bus {

namespace {

constexpr const char* PORTAL_NAME = "org.freedesktop.portal.Desktop";
constexpr const char* PORTAL_PATH = "/org/freedesktop/portal/desktop";
constexpr const char* PORTAL_SETTINGS = "org.freedesktop.portal.Settings";
constexpr std::string_view APPEARANCE = "org.freedesktop.appearance";
constexpr const char* COLOR_SCHEME = "color-scheme";
// `color-scheme` values: 0 = no preference, 1 = dark, 2 = light.
constexpr uint32_t SCHEME_DARK = 1;
constexpr uint32_t SCHEME_LIGHT = 2;

constexpr const char* NOTIFY_NAME = "org.freedesktop.Notifications";
constexpr const char* NOTIFY_PATH = "/org/freedesktop/Notifications";
// Action invoked by a click on the notification body.
constexpr const char* DEFAULT_ACTION = "default";
// Server picks how long the notification stays.
constexpr int32_t EXPIRE_DEFAULT = -1;
// Ids of our notifications kept for click matching.
constexpr size_t SENT_MAX = 16;
// Calls to the session bus wait at most this long (ms).
constexpr int CALL_TIMEOUT_MS = 500;

// Notification ids we sent, newest last.
thread_local std::vector<uint32_t> SENT;

// Owned GLib reference (Rust's wrapper types drop it).
struct Unref {
    void operator()(GDBusConnection* c) const {
        g_object_unref(c);
    }
    void operator()(GVariant* v) const {
        g_variant_unref(v);
    }
};
using Bus = std::unique_ptr<GDBusConnection, Unref>;
using Var = std::unique_ptr<GVariant, Unref>;

Bus session() {
    return Bus(g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr));
}

// Unwraps nested `v` variants down to the value.
Var unbox(Var v) {
    while (g_variant_is_of_type(v.get(), G_VARIANT_TYPE_VARIANT)) {
        v = Var(g_variant_get_variant(v.get()));
    }
    return v;
}

// Rust `Variant::try_child_value(i)`: `None` past the end or for a non-container.
Var child(GVariant* v, size_t i) {
    if (!g_variant_is_container(v) || i >= g_variant_n_children(v)) {
        return nullptr;
    }
    return Var(g_variant_get_child_value(v, i));
}

// Signal callbacks carry a plain fn as user data.
template <class F>
gpointer as_data(F* f) {
    return reinterpret_cast<gpointer>(f);
}

void on_scheme(GDBusConnection*, const gchar*, const gchar*, const gchar*, const gchar*, GVariant* args, gpointer data) {
    const Var ns = child(args, 0);
    if (ns == nullptr || !g_variant_is_of_type(ns.get(), G_VARIANT_TYPE_STRING)) {
        return;
    }
    if (g_variant_get_string(ns.get(), nullptr) == APPEARANCE) {
        reinterpret_cast<void (*)()>(data)();
    }
}

void on_action(GDBusConnection*, const gchar*, const gchar*, const gchar*, const gchar*, GVariant* args, gpointer data) {
    if (!g_variant_is_of_type(args, G_VARIANT_TYPE("(us)"))) {
        return;
    }
    uint32_t id = 0;
    g_variant_get_child(args, 0, "u", &id);
    if (std::ranges::find(SENT, id) != SENT.end()) {
        reinterpret_cast<void (*)()>(data)();
    }
}

void on_sent(GObject* source, GAsyncResult* res, gpointer) {
    GError* err = nullptr;
    const Var reply(g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), res, &err));
    g_clear_error(&err);
    if (reply == nullptr || !g_variant_is_of_type(reply.get(), G_VARIANT_TYPE("(u)"))) {
        return;
    }
    uint32_t id = 0;
    g_variant_get(reply.get(), "(u)", &id);
    if (SENT.size() >= SENT_MAX) {
        SENT.erase(SENT.begin());
    }
    SENT.push_back(id);
}

} // namespace

std::optional<bool> portal_dark() {
    const Bus bus = session();
    if (bus == nullptr) {
        return std::nullopt;
    }
    const Var args(g_variant_ref_sink(g_variant_new("(ss)", std::string(APPEARANCE).c_str(), COLOR_SCHEME)));
    const auto call = [&](const char* method) {
        GError* err = nullptr;
        Var reply(g_dbus_connection_call_sync(bus.get(), PORTAL_NAME, PORTAL_PATH, PORTAL_SETTINGS, method, args.get(), nullptr,
                                              G_DBUS_CALL_FLAGS_NONE, CALL_TIMEOUT_MS, nullptr, &err));
        g_clear_error(&err);
        return reply;
    };

    // `ReadOne` (portal v2) answers `(v)`; older portals only have `Read`.
    Var reply = call("ReadOne");
    if (reply == nullptr) {
        reply = call("Read");
    }
    if (reply == nullptr) {
        return std::nullopt;
    }
    // Rust `child_value(0)` asserts; a method reply is always a tuple.
    Var first = child(reply.get(), 0);
    if (first == nullptr) {
        return std::nullopt;
    }
    const Var v = unbox(std::move(first));
    if (!g_variant_is_of_type(v.get(), G_VARIANT_TYPE_UINT32)) {
        return std::nullopt;
    }
    switch (g_variant_get_uint32(v.get())) {
    case SCHEME_DARK:
        return true;
    case SCHEME_LIGHT:
        return false;
    default:
        return std::nullopt;
    }
}

void watch_scheme(void (*on_change)()) {
    const Bus bus = session();
    if (bus == nullptr) {
        return;
    }
    // The subscription stays for the whole process.
    g_dbus_connection_signal_subscribe(bus.get(), PORTAL_NAME, PORTAL_SETTINGS, "SettingChanged", PORTAL_PATH, nullptr, G_DBUS_SIGNAL_FLAGS_NONE,
                                       on_scheme, as_data(on_change), nullptr);
}

void watch_clicks(void (*on_open)()) {
    const Bus bus = session();
    if (bus == nullptr) {
        return;
    }
    g_dbus_connection_signal_subscribe(bus.get(), NOTIFY_NAME, NOTIFY_NAME, "ActionInvoked", NOTIFY_PATH, nullptr, G_DBUS_SIGNAL_FLAGS_NONE, on_action,
                                       as_data(on_open), nullptr);
}

void notify(std::string_view title, std::string_view text, std::string_view open) {
    // Rust `&str` is UTF-8 by type; GVariant strings must be too.
    if (!sys::valid_utf8(title) || !sys::valid_utf8(text) || !sys::valid_utf8(open)) {
        return;
    }
    const Bus bus = session();
    if (bus == nullptr) {
        return;
    }

    const std::string open_label(open);
    GVariantBuilder actions;
    g_variant_builder_init(&actions, G_VARIANT_TYPE("as"));
    g_variant_builder_add(&actions, "s", DEFAULT_ACTION);
    g_variant_builder_add(&actions, "s", open_label.c_str());
    GVariantBuilder hints;
    g_variant_builder_init(&hints, G_VARIANT_TYPE("a{sv}"));

    // Servers read the body as markup: "<b>" or "&" must stay plain text.
    gchar* body = g_markup_escape_text(text.data(), static_cast<gssize>(text.size()));
    const std::string app(APP_NAME);
    const std::string summary(title);
    GVariant* args = g_variant_new("(susssasa{sv}i)", app.c_str(), 0u, "", summary.c_str(), body, &actions, &hints, EXPIRE_DEFAULT);
    g_free(body);

    g_dbus_connection_call(bus.get(), NOTIFY_NAME, NOTIFY_PATH, NOTIFY_NAME, "Notify", args, G_VARIANT_TYPE("(u)"), G_DBUS_CALL_FLAGS_NONE,
                           CALL_TIMEOUT_MS, nullptr, on_sent, nullptr);
}

} // namespace platform::bus
