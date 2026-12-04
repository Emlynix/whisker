// App settings on disk (`%APPDATA%\Whisker\config.txt`) and import of the
// current profile from the vendor app.
//
// The mouse cannot report its settings back, so the app keeps the last
// applied values here. Values from the vendor app form the base; our file
// overrides them key by key. Format is plain `key=value`:
//
//   stages=6,12,22,30,51,58
//   enabled=63
//   polling=1000
//   lighting=1,2,2,1          effect id, brightness, speed, direction
//   breathing=FF0000,0000FF
//   debounce=12
//   buttons=100100,…          the active profile's layout (and `macroN=`)
//   profile=1                 index of the active profile
//   profile0.name=Desktop     every profile: name, its mouse, buttons, macros
//   profile0.device=whiteshark/lionel
//   profile0.current=1        the one the user chose among its mouse's profiles
//   profile0.app=game.exe     works while this app is in focus (`auto_profiles=1`)
//   profile0.buttons=100100,…
//   profile0.macro2=…
//   known_mice=046D:C52B|logitech/m705,…    mice the user has chosen
//
// `buttons` and `macros` of `AppConfig` are the working copy of the active
// profile; `profiles[profile]` takes them over when the config is written
// or another profile is activated.
//
// A profile belongs to the mouse model it was made for: mice differ in
// the number and place of their buttons. Each mouse has its own active
// profile. An exported file holds profiles in the same lines under the
// head line `whisker-profiles=1`.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "i18n.hpp"
#include "protocol.hpp"
#include "theme.hpp"

namespace store {

inline constexpr std::string_view STATS_FILE = "stats.txt";

inline constexpr uint8_t DEBOUNCE_DEFAULT = 12;
// `device=` value for a mouse without a driver (statistics only).
inline constexpr std::string_view GENERIC_DEVICE = "generic";
inline constexpr uint8_t SLEEP_DEFAULT = 6;
// Profiles of one mouse.
inline constexpr size_t PROFILE_MAX = 8;
// Profiles of all mice together that the user may make or import.
inline constexpr size_t PROFILE_TOTAL = 64;
// Characters of a profile name.
inline constexpr size_t PROFILE_NAME_MAX = 20;

// A named button layout with its macros. Default member initialisers
// are Rust `impl Default`.
struct Profile {
    // Empty = never named: shown as "Default".
    std::string name;
    // Model id of the mouse it was made for; empty until a mouse with
    // button settings takes it over (profiles of an older config).
    std::string device;
    // The one the user chose among its mouse's profiles. Automatic
    // switching puts another to work for a while and comes back to it.
    bool current = false;
    // File name of the program this profile works for while it is in
    // focus, e.g. "game.exe"; empty for none.
    std::string app;
    std::array<protocol::Action, protocol::BUTTON_COUNT> buttons = protocol::DEFAULT_ACTIONS;
    std::vector<std::vector<protocol::MacroEvent>> macros = std::vector<std::vector<protocol::MacroEvent>>(protocol::MACRO_COUNT);

    bool operator==(const Profile&) const = default;
};

// A mouse the user has chosen: its model id and VID:PID.
struct KnownMouse {
    std::string device;
    std::pair<uint16_t, uint16_t> usb;

    bool operator==(const KnownMouse&) const = default;
};

// Default member initialisers are Rust `impl Default`:
// vendor factory defaults: 1000/1600/2400/3200/5000/6000 DPI, 500 Hz.
struct AppConfig {
    protocol::DpiConfig dpi{.stages = {8, 14, 22, 30, 48, 50}, .enabled = 0x3F, .active = 2};
    protocol::PollingRate polling = protocol::PollingRate::Hz500;
    protocol::Lighting lighting{};
    std::array<uint32_t, protocol::DPI_COLOR_SLOTS> dpi_colors = {0xFF0000, 0x00FF00, 0x0000FF, 0x00FFFF, 0xFFFF00, 0xFF00FF, 0xFFFFFF, 0xFFFFFF};
    uint8_t debounce = DEBOUNCE_DEFAULT;
    protocol::Lod lod = protocol::Lod::Mm2;
    protocol::Power power{.sleep_min = SLEEP_DEFAULT, .dark_while_moving = true};
    // Button actions in device order: L, R, M, Back, Forward, DPI.
    std::array<protocol::Action, protocol::BUTTON_COUNT> buttons = protocol::DEFAULT_ACTIONS;
    std::vector<std::vector<protocol::MacroEvent>> macros = std::vector<std::vector<protocol::MacroEvent>>(protocol::MACRO_COUNT);
    // All profiles, never empty. The active one's entry may be behind
    // `buttons` and `macros`: see `keep_active`.
    std::vector<Profile> profiles = std::vector<Profile>(1);
    // Index of the active profile.
    size_t profile = 0;
    // Profiles follow the app in focus (`Profile::app`).
    bool auto_profiles = false;
    // Mice chosen so far, the last used first: one of them is switched to
    // when it is connected.
    std::vector<KnownMouse> known_mice;
    // Chosen mouse model id, `GENERIC_DEVICE` for statistics only, `None`
    // until the user confirmed one.
    std::optional<std::string> device;
    // VID:PID of the detected mouse the user picked, so a vendor-wide
    // driver opens that one; `None` = any of the model's products.
    std::optional<std::pair<uint16_t, uint16_t>> device_usb;
    // Last DPI stage reported by a stage-only mouse (it reports changes only).
    std::optional<uint8_t> last_stage;
    // First-run install question was answered.
    bool setup_asked = false;
    theme::Choice theme = theme::choice::System{};
    // `None` follows the Windows display language.
    std::optional<i18n::Lang> lang;
    // Mice answered "Not now" in the new-mouse banner, as `mouse_key`.
    std::vector<std::string> ignored_mice;
    // Effects: background grid and texture; subtle animations.
    bool fx_texture = true;
    bool fx_motion = true;
    // The window shows the text mode.
    bool tui = false;
    // Look for a new version once a day.
    bool update_check = true;
    // Unix time of the last completed update check.
    uint64_t update_checked = 0;
    // Version the user chose to skip, e.g. `"0.9.1"`.
    std::optional<std::string> update_skip;
    // Version already announced by a notification.
    std::optional<std::string> update_notified;

    // Puts the working layout and macros into the active profile.
    void keep_active();

    // Makes profile `i` the working one; `false` if there is none.
    bool activate(size_t i);

    // Loads profile `i` as the working one, without keeping the layout
    // worked on, and marks it as the one chosen for its mouse.
    void set_active(size_t i);

    // Puts profile `i` to work for the app in focus: the profile the
    // user chose keeps its mark. `false` if there is none.
    bool work_on(size_t i);

    // The mouse `device` (a model with button settings) is the chosen one:
    // its active profile becomes the working one. Profiles bound to no
    // mouse yet become its own; a mouse without any gets a default one.
    void use_device(std::string_view device);

    // The mouse was chosen: it leads the remembered ones.
    void remember_mouse(std::string_view device, std::pair<uint16_t, uint16_t> usb);
};

// A profile name as stored: letters, digits, spaces, `-` and `.` only,
// no leading or trailing blanks, at most `PROFILE_NAME_MAX` characters.
// Names go into menus: `_` and `&` mark shortcut letters there, and
// invisible or direction-changing characters would mislead.
std::string clean_name(std::string_view name);

// A program's file name as stored and compared, e.g. "game.exe": one
// line, nothing that would break a config line, and no invisible or
// direction-changing characters that would show another name.
std::string clean_app(std::string_view name);

// Profiles as the text of an export file.
std::string export_profiles(std::span<const Profile* const> profiles);

// Profiles of an export file, each safe to send to a mouse; none if the
// text is not such a file.
std::vector<Profile> import_profiles(std::string_view text);

// Reads a file the user picked for import; `None` if it cannot be read
// or is larger than any export.
std::optional<std::string> read_import(const std::filesystem::path& path);

// Writes an export where the user chose; `false` if it failed.
bool write_export(const std::filesystem::path& path, std::string_view text);

// `%APPDATA%\Whisker`, resolved by the shell; `None` disables saving.
std::optional<std::filesystem::path> data_dir();

// Moves settings and statistics from the app's former folder name once.
void migrate_old_dir();

// Writes via temp file + rename so a crash never leaves half a file.
void save_text(std::string_view name, std::string_view text);

std::optional<std::string> load_text(std::string_view name);

// Deletes only the files this app writes, then the folder if it is empty.
void remove_data();

// `key=value` lines as pairs; other lines are ignored. The views point
// into `text` (Rust returns a borrowing iterator).
std::vector<std::pair<std::string_view, std::string_view>> pairs(std::string_view text);

AppConfig load_config();

void save_config(const AppConfig& c);

// Debounce choices offered in the UI, in milliseconds.
inline constexpr std::array<uint8_t, 6> DEBOUNCE_CHOICES = {4, 6, 8, 12, 16, 20};
// Sleep timer choices in minutes (vendor UI offers 3–10).
inline constexpr std::array<uint8_t, 8> SLEEP_CHOICES = {3, 4, 5, 6, 7, 8, 9, 10};

} // namespace store
