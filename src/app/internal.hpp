// The controller (`impl Controller` spread over app.rs and app/*.rs) and
// the private items more than one of those files uses. Included only by
// app.cpp and app/*.cpp.
#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include "app.hpp"
#include "app/updater.hpp"
#include "app/verify.hpp"
#include "devices.hpp"
#include "drivers/drivers.hpp"
#include "hid_link.hpp"
#include "i18n.hpp"
#include "mouse.hpp"
#include "platform/platform.hpp"
#include "protocol.hpp"
#include "shell.hpp"
#include "stats.hpp"
#include "store.hpp"
#include "tray.hpp"
#include "update.hpp"
#include "view.hpp"

namespace app {

using Instant = std::chrono::steady_clock::time_point;

inline constexpr uint64_t DAY_SECS = 24 * 3600;
inline constexpr std::string_view SITE_URL = "https://whisker.emlynix.com";

// DPI and rate to put back after the checks, re-sent while a reading
// still differs (a command is lost while the driver reopens).
struct Restore {
    std::optional<uint32_t> dpi;
    std::optional<uint32_t> rate;
    // Readings left to wait for the old values.
    uint8_t tries;

    bool operator==(const Restore&) const = default;
};

// State of the report wizard behind `View::report`.
struct Wizard {
    std::vector<::hid_link::HidDevice> devices;
    std::vector<::mouse::Probe> probes;
    // Guided checks while they run.
    std::optional<::app::verify::Verify> verify;
    // Result lines of finished checks.
    std::vector<std::string> checks;
    // The report as copied or sent.
    std::string text;
};

// State before a destructive action, kept while its toast shows.
namespace undo {

struct Buttons {
    std::array<::protocol::Action, ::protocol::BUTTON_COUNT> buttons;
    bool operator==(const Buttons&) const = default;
};

// Rust `Undo::Macro(usize, Vec<MacroEvent>)`.
struct Macro {
    size_t index;
    std::vector<::protocol::MacroEvent> events;
    bool operator==(const Macro&) const = default;
};

} // namespace undo

using Undo = std::variant<undo::Buttons, undo::Macro>;

// Direction of Tab focus.
enum class Step {
    Next,
    Prev,
};

// Inputs of the Mouse tab: catalogue model, USB identity, driver
// identity, Lionel status, shown name and link state.
struct MouseFacts {
    const ::devices::Model* model;
    std::optional<::hid_link::DeviceInfo> info;
    std::optional<::drivers::Ident> ident;
    std::optional<::protocol::Status> status;
    std::string name;
    bool connected;
};

struct Controller {
    ::view::View view;
    ::store::AppConfig cfg;
    ::stats::Stats stats;
    ::mouse::MouseService mouse;
    std::optional<::protocol::Status> status;
    ::i18n::T link;
    ::tray::Level level;
    ::stats::Period period;
    // Uninstalled: never write data again.
    bool removed;
    // Time of the last recorded macro step.
    std::optional<Instant> last_step;
    // Identity of the opened configuration interface.
    std::optional<::hid_link::DeviceInfo> device_info;
    // Mice found by the last detection.
    std::vector<::hid_link::DeviceInfo> mice;
    // Identity reported by a driver-based mouse.
    std::optional<::drivers::Ident> ident;
    // A driver-based mouse answered the last poll.
    bool basic_online;
    // Driver the mouse service was last pointed at.
    ::mouse::Target target;
    // What the toast's Undo (and Ctrl+Z) puts back. Rust `undo`; renamed:
    // the method `undo()` has the same name.
    std::optional<Undo> undo_;
    // When the mouse confirmed the last change ("Saved to mouse" fade).
    std::optional<Instant> saved_at;
    // Clickable acts of the last frame in order, for Tab focus.
    std::vector<::view::Act> acts;
    // Start of the macro recording, for the pulsing dot.
    Instant rec_start;
    // The window is on screen (else new mice are announced by notification).
    bool visible;
    // Keys (`mouse_key`) of the mice connected at the last scan; `None`
    // until the startup list arrived.
    std::optional<std::vector<std::string>> seen;
    // A scan is running on its thread.
    bool scanning;
    // The mouse the new-mouse banner offers.
    std::optional<::hid_link::DeviceInfo> offer;
    // "Help add your mouse" while open.
    std::optional<Wizard> wizard;
    // Values the guided checks must see back on the mouse.
    std::optional<Restore> restore;
    ::app::updater::Updates updates;

    // ---- app.rs -------------------------------------------------------------

    void show();
    void on_hidden();
    void on_focus_lost();
    void on_act(::view::Act a);
    // Which dialogs are open, to notice one opening or closing.
    std::tuple<bool, bool, bool, std::optional<::view::Dialog>, std::optional<::view::ReportStep>> overlay() const;
    void act(::view::Act a);
    void on_mouse(::mouse::Event ev);
    void update_tray() const;
    void apply_status(::protocol::Status s);
    void sync_stages();
    void push_dpi();
    void drag_basic_dpi(size_t index, ::shell::Phase phase);
    void preview_stage(size_t i, size_t index);
    void set_stage(size_t i, size_t index);
    void toggle_stage(size_t i);
    void activate_stage(size_t i);
    std::optional<uint32_t> stage_dpi() const;
    const ::hid_link::DeviceInfo* chosen_detected() const;
    ::platform::Access hid_access() const;
    ::drivers::Pick pick() const;
    void retarget(::mouse::Target t);
    void retarget_bluetooth();
    void on_ident(::drivers::Ident ident, ::drivers::Ability ability);
    void name_from(const ::drivers::Ident& ident);
    void on_mice(std::vector<::hid_link::DeviceInfo> mice);
    void debug_open();
    void scan();
    void on_scan(std::vector<::hid_link::DeviceInfo> mice);
    void offer_mouse(::hid_link::DeviceInfo d);
    void close_offer();
    void switch_to_offer();
    void ignore_offer();
    void open_detect(std::vector<::hid_link::DeviceInfo> mice);
    void detect_pick(::view::Act a);
    void choose_device();
    void cancel_detect();
    void apply_device(std::string choice, std::optional<std::pair<uint16_t, uint16_t>> usb);
    void refresh_device();
    MouseFacts facts() const;
    ::view::DeviceView device_view() const;
    void open_report();
    void on_report_mice(std::vector<::hid_link::HidDevice> devices);
    void read_report();
    void on_probe(const ::drivers::Pick& pick, std::vector<::mouse::Probe> probes);
    void render_report();
    bool can_check(const ::hid_link::DeviceInfo& d) const;
    ::app::verify::Start check_start() const;
    void copy_report();
    void open_issue();
    void report_note(std::string_view note);
    void start_checks();
    void answer_check(::view::Answer a);
    void cancel_checks();
    void finish_checks();
    void check_restore(std::optional<uint32_t> dpi, std::optional<uint32_t> rate);
    void close_report();
    void sync_check();
    void set_buttons(std::array<::protocol::Action, ::protocol::BUTTON_COUNT> buttons);
    void assign(::protocol::Action action);
    void reset_buttons();
    void clear_selected_macro();
    void assign_macro(size_t b);
    bool undo();
    void drop_undo();
    void show_toast(std::string text, std::optional<Undo> undo);
    void hide_toast();
    void copy_command();
    void copy_diagnostics();
    void send_setting(::mouse::Command cmd);
    void mark_saved();
    void pulse();
    void fade_sync();
    void edit_picker(::view::Act a);
    bool on_key(::shell::KeyEvent k);
    bool on_key_down(uint16_t vk, ::shell::Mods m);
    bool modal() const;
    bool close_top();
    bool press_default();
    bool nudge(Step step);
    void record_key(::shell::KeyEvent k);
    void stop_recording();
    void macros_changed();
    void edit_lighting(::view::Act a);
    void push_power();
    void cycle_dpi_color(size_t i);
    void set_polling(size_t i);
    void set_autostart(bool on);
    // Rust `answer_setup(install_now, auto)`.
    void answer_setup(bool install_now, bool auto_);
    void set_theme(size_t pick);
    void set_lang(size_t pick);
    void uninstall();
    void set_period(size_t i);
    void refresh_stats();

    // ---- app/updater.rs -----------------------------------------------------

    // Timer and start: checks once a day while switched on.
    void auto_check();
    void start_check(::app::updater::Trigger t);
    void on_checked(::app::updater::Trigger t, std::expected<::update::Check, ::update::Fail> r);
    void offer_update(::update::Release rel, ::app::updater::Trigger t);
    void show_update();
    void install_update();
    void on_installed(std::expected<void, ::update::Fail> r);
    void skip_update();
    void toggle_update_auto();
};

// Runs `f` on the UI thread from any thread (skipped if the controller is
// busy there). Rust `post(impl FnOnce(&mut Controller) + Send)`.
void post(std::function<void(Controller&)> f);

// "Bluetooth LE · B6:6B:18:D7:1E:00" -> "Bluetooth LE · XX:XX:XX:XX:1E:00";
// other values unchanged.
std::string mask_address(std::string_view value);

} // namespace app
