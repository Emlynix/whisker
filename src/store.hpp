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
#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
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
    // Look for a new version once a day.
    bool update_check = true;
    // Unix time of the last completed update check.
    uint64_t update_checked = 0;
    // Version the user chose to skip, e.g. `"0.9.1"`.
    std::optional<std::string> update_skip;
    // Version already announced by a notification.
    std::optional<std::string> update_notified;
};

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
