// Screens. `draw` paints the whole UI from a `View` snapshot and returns
// the clickable areas (`Hit`) of that frame; the window layer turns mouse
// input on them into `Act`s for the controller. Immediate mode: no widget
// objects, a frame is just a function of state.
//
//  +-----------+----------------------------------------+
//  | Whisker   |  Title                  [status chip]  |
//  |  mouse    |  Tab | Tab   (Buttons, Settings only)  |
//  |  nav x6   |  page content (cards)                  |
//  |           |                                        |
//  | Settings  |                                        |
//  | [status]  |            [toast · Undo]              |
//  | v0.9.0    |                                        |
//  +-----------+----------------------------------------+
//    210 px          content x = 234 .. 796
//
// Private items the view/*.cpp children share are in view/internal.hpp.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "devices.hpp"
#include "gfx.hpp"
#include "platform/platform.hpp"
#include "protocol.hpp"
#include "view/buttons.hpp"
#include "view/device.hpp"
#include "view/report.hpp"
#include "view/update.hpp"

namespace view {

// Rust `pub use buttons::{..}`, `device::{..}`, `report::{..}`, `update::{..}`.
using buttons::button_name;
using buttons::DelayMode;
using buttons::Picker;
using buttons::Tab;
namespace delay_mode = buttons::delay_mode;
using device::Badge;
using device::Banner;
using device::BrandRow;
using device::Detect;
using device::detect_pane_at;
using device::DetectRow;
using device::DetectStep;
using device::DeviceView;
using device::Found;
using device::LIST_ROWS;
using device::Pane;
using report::Answer;
using report::Ask;
using report::CheckView;
using report::PickRow;
using report::REPORT_ROWS;
using report::report_at;
using report::ReportView;
using ReportStep = report::Step;
using update::Install;
using update::note_lines;
using update::notes_cut;
using update::Offer;
using update::Probe;
using update::UpdateView;
using UpdateStep = update::Step;

inline constexpr float WIDTH = 820.0f;
inline constexpr float HEIGHT = 560.0f;

// Screens. Macros is a tab of Buttons; Appearance and Mouse are tabs of
// Settings (`General`).
enum class Page {
    Overview,
    Dpi,
    Polling,
    Lighting,
    Buttons,
    Macros,
    Stats,
    General,
    Appearance,
    Mouse,
};

// Rust `Page::nav`: sidebar entry the page belongs to, e.g. Macros -> Buttons.
Page nav(Page page);

// Whether a page applies to the selected mouse.
bool page_visible(Page page, const devices::Caps& caps);

// Sidebar pages shown for a mouse, in order (also Ctrl+1..6).
std::vector<Page> nav_pages(const devices::Caps& caps);

// Pickable colors for lighting and the DPI indicator.
inline constexpr std::array<uint32_t, 12> PALETTE = {
    0xFF0000, 0xFF6A00, 0xFFD000, 0x7CFF00, 0x00FF00, 0x00FFC8,
    0x00B4FF, 0x0000FF, 0x8000FF, 0xFF00FF, 0xFF3C8C, 0xFFFFFF,
};
inline constexpr std::array<uint32_t, 4> RATES = {125, 250, 500, 1000};

// Pages of the project site the About dialog links to.
enum class Web {
    Site,
    Repo,
};

// Everything the user can click. Also used as the hit id.
// Rust `Act::Nav(p)` is `act::Nav{p}`; match with `std::get_if<act::Nav>`.
namespace act {

struct Nav {
    Page page;
    bool operator==(const Nav&) const = default;
};
struct Activate {
    size_t index;
    bool operator==(const Activate&) const = default;
};
struct Toggle {
    size_t index;
    bool operator==(const Toggle&) const = default;
};
struct Slider {
    size_t index;
    bool operator==(const Slider&) const = default;
};
struct Polling {
    size_t index;
    bool operator==(const Polling&) const = default;
};
struct Period {
    size_t index;
    bool operator==(const Period&) const = default;
};
struct Autostart {
    bool operator==(const Autostart&) const = default;
};
struct Install {
    bool operator==(const Install&) const = default;
};
struct Uninstall {
    bool operator==(const Uninstall&) const = default;
};
struct SetupAutostart {
    bool operator==(const SetupAutostart&) const = default;
};
struct SetupInstall {
    bool operator==(const SetupInstall&) const = default;
};
struct SetupSkip {
    bool operator==(const SetupSkip&) const = default;
};
// 0 = follow system, `i + 1` = `THEMES[i]`.
struct Theme {
    size_t index;
    bool operator==(const Theme&) const = default;
};
// 0 = follow system, `i + 1` = `Lang::ALL[i]`.
struct Lang {
    size_t index;
    bool operator==(const Lang&) const = default;
};
// Index into `Effect::ALL`.
struct Effect {
    size_t index;
    bool operator==(const Effect&) const = default;
};
struct Brightness {
    uint8_t value;
    bool operator==(const Brightness&) const = default;
};
struct Speed {
    uint8_t value;
    bool operator==(const Speed&) const = default;
};
struct Direction {
    protocol::Direction direction;
    bool operator==(const Direction&) const = default;
};
// Palette index.
struct Steady {
    size_t index;
    bool operator==(const Steady&) const = default;
};
// Palette index; toggles the color in the breathing list.
struct Breath {
    size_t index;
    bool operator==(const Breath&) const = default;
};
struct DarkMoving {
    bool operator==(const DarkMoving&) const = default;
};
// Cycles the indicator color of a DPI stage.
struct DpiColor {
    size_t index;
    bool operator==(const DpiColor&) const = default;
};
// Index into `DEBOUNCE_CHOICES`.
struct Debounce {
    size_t index;
    bool operator==(const Debounce&) const = default;
};
struct Lod {
    protocol::Lod lod;
    bool operator==(const Lod&) const = default;
};
// Index into `SLEEP_CHOICES`.
struct Sleep {
    size_t index;
    bool operator==(const Sleep&) const = default;
};
struct EditButton {
    size_t index;
    bool operator==(const EditButton&) const = default;
};
struct ResetButtons {
    bool operator==(const ResetButtons&) const = default;
};
struct PickTab {
    Tab tab;
    bool operator==(const PickTab&) const = default;
};
// Assigns the action to the picked button and closes the picker.
struct PickAction {
    protocol::Action action;
    bool operator==(const PickAction&) const = default;
};
// Toggles a `MOD_*` bit of the keyboard shortcut.
struct PickMod {
    uint8_t bit;
    bool operator==(const PickMod&) const = default;
};
struct PickCapture {
    bool operator==(const PickCapture&) const = default;
};
struct PickInterval {
    uint8_t value;
    bool operator==(const PickInterval&) const = default;
};
struct PickLoops {
    uint8_t value;
    bool operator==(const PickLoops&) const = default;
};
struct PickMacro {
    size_t index;
    bool operator==(const PickMacro&) const = default;
};
struct PickMode {
    protocol::MacroMode mode;
    bool operator==(const PickMode&) const = default;
};
struct PickApply {
    bool operator==(const PickApply&) const = default;
};
struct PickCancel {
    bool operator==(const PickCancel&) const = default;
};
struct MacroSel {
    size_t index;
    bool operator==(const MacroSel&) const = default;
};
struct MacroRecord {
    bool operator==(const MacroRecord&) const = default;
};
struct MacroClear {
    bool operator==(const MacroClear&) const = default;
};
struct MacroDelay {
    DelayMode mode;
    bool operator==(const MacroDelay&) const = default;
};
struct ChangeMouse {
    bool operator==(const ChangeMouse&) const = default;
};
// Slider of a driver-based mouse's single DPI value.
struct BasicDpi {
    bool operator==(const BasicDpi&) const = default;
};
struct BasicRate {
    uint32_t hz;
    bool operator==(const BasicRate&) const = default;
};
// Model row of the detect dialog (index into its models).
struct DetectSel {
    size_t index;
    bool operator==(const DetectSel&) const = default;
};
struct DetectBrand {
    size_t index;
    bool operator==(const DetectBrand&) const = default;
};
// A detected mouse chip.
struct DetectFound {
    size_t index;
    bool operator==(const DetectFound&) const = default;
};
struct DetectUse {
    bool operator==(const DetectUse&) const = default;
};
// Closes the dialog; the current mouse stays.
struct DetectCancel {
    bool operator==(const DetectCancel&) const = default;
};
// From the lists back to the detected mice.
struct DetectBack {
    bool operator==(const DetectBack&) const = default;
};
// From the detected mice to the brand and model lists.
struct DetectList {
    bool operator==(const DetectList&) const = default;
};
// Reverts the last destructive action (toast button, Ctrl+Z).
struct Undo {
    bool operator==(const Undo&) const = default;
};
struct About {
    bool operator==(const About&) const = default;
};
// Closes the About or "assign macro" dialog.
struct CloseDialog {
    bool operator==(const CloseDialog&) const = default;
};
struct OpenWeb {
    Web web;
    bool operator==(const OpenWeb&) const = default;
};
struct Diagnostics {
    bool operator==(const Diagnostics&) const = default;
};
struct CopyDiagnostics {
    bool operator==(const CopyDiagnostics&) const = default;
};
// Copies the command installing the udev rule (Linux).
struct CopyCommand {
    bool operator==(const CopyCommand&) const = default;
};
// Opens the "assign macro to button" dialog.
struct AssignMacro {
    bool operator==(const AssignMacro&) const = default;
};
// Assigns the selected macro to this button.
struct AssignTo {
    size_t index;
    bool operator==(const AssignTo&) const = default;
};
// New-mouse banner: use the new mouse.
struct BannerSwitch {
    bool operator==(const BannerSwitch&) const = default;
};
// New-mouse banner: never ask for this mouse again.
struct BannerDismiss {
    bool operator==(const BannerDismiss&) const = default;
};
// Opens "Help add your mouse".
struct ReportOpen {
    bool operator==(const ReportOpen&) const = default;
};
// A connected mouse in the report's pick list.
struct ReportSel {
    size_t index;
    bool operator==(const ReportSel&) const = default;
};
// Probes the picked mouse (read-only) and shows the report.
struct ReportRead {
    bool operator==(const ReportRead&) const = default;
};
struct ReportCopy {
    bool operator==(const ReportCopy&) const = default;
};
struct ReportIssue {
    bool operator==(const ReportIssue&) const = default;
};
// Starts the guided checks of an experimental driver.
struct ReportCheck {
    bool operator==(const ReportCheck&) const = default;
};
struct ReportAnswer {
    Answer answer;
    bool operator==(const ReportAnswer&) const = default;
};
// Ends the checks; every changed setting is put back.
struct ReportCancelChecks {
    bool operator==(const ReportCancelChecks&) const = default;
};
// Closes the wizard (checks cancelled and restored first).
struct ReportClose {
    bool operator==(const ReportClose&) const = default;
};
// Opens the update dialog (status bar notice, About).
struct UpdateShow {
    bool operator==(const UpdateShow&) const = default;
};
// About: asks the release channel now.
struct UpdateCheck {
    bool operator==(const UpdateCheck&) const = default;
};
// Settings: daily check on / off.
struct UpdateAuto {
    bool operator==(const UpdateAuto&) const = default;
};
// Downloads, verifies and installs the offer, then restarts.
struct UpdateInstall {
    bool operator==(const UpdateInstall&) const = default;
};
struct UpdateLater {
    bool operator==(const UpdateLater&) const = default;
};
struct UpdateSkip {
    bool operator==(const UpdateSkip&) const = default;
};
// Opens the release page in the browser.
struct UpdatePage {
    bool operator==(const UpdatePage&) const = default;
};

} // namespace act

using Act = std::variant<
    act::Nav, act::Activate, act::Toggle, act::Slider, act::Polling, act::Period, act::Autostart, act::Install,
    act::Uninstall, act::SetupAutostart, act::SetupInstall, act::SetupSkip, act::Theme, act::Lang, act::Effect,
    act::Brightness, act::Speed, act::Direction, act::Steady, act::Breath, act::DarkMoving, act::DpiColor,
    act::Debounce, act::Lod, act::Sleep, act::EditButton, act::ResetButtons, act::PickTab, act::PickAction,
    act::PickMod, act::PickCapture, act::PickInterval, act::PickLoops, act::PickMacro, act::PickMode, act::PickApply,
    act::PickCancel, act::MacroSel, act::MacroRecord, act::MacroClear, act::MacroDelay, act::ChangeMouse,
    act::BasicDpi, act::BasicRate, act::DetectSel, act::DetectBrand, act::DetectFound, act::DetectUse,
    act::DetectCancel, act::DetectBack, act::DetectList, act::Undo, act::About, act::CloseDialog, act::OpenWeb,
    act::Diagnostics, act::CopyDiagnostics, act::CopyCommand, act::AssignMacro, act::AssignTo, act::BannerSwitch,
    act::BannerDismiss, act::ReportOpen, act::ReportSel, act::ReportRead, act::ReportCopy, act::ReportIssue,
    act::ReportCheck, act::ReportAnswer, act::ReportCancelChecks, act::ReportClose, act::UpdateShow, act::UpdateCheck,
    act::UpdateAuto, act::UpdateInstall, act::UpdateLater, act::UpdateSkip, act::UpdatePage>;

// Small modal dialogs (the bigger ones have their own state).
enum class Dialog {
    About,
    AssignMacro,
    Update,
};

// Header chip: settings on their way to the mouse.
namespace sync {

struct Hidden {
    bool operator==(const Hidden&) const = default;
};

struct Waiting {
    bool operator==(const Waiting&) const = default;
};

// Fading out; opacity 0..=255. Rust `Sync::Saved(u8)`.
struct Saved {
    uint8_t alpha;
    bool operator==(const Saved&) const = default;
};

} // namespace sync

using Sync = std::variant<sync::Hidden, sync::Waiting, sync::Saved>;

// Keyboard focus: a hit of the frame by position, since the same act
// can sit in several places (logo and About item, mouse name and tab).
struct Focus {
    size_t index;
    Act act;

    // Position of the focused hit among `acts`; `None` if it is gone.
    // The same position if it still holds the act, else its first place.
    std::optional<size_t> locate(std::span<const Act> acts) const;

    bool operator==(const Focus&) const = default;
};

// Bottom message, e.g. "All buttons reset · Undo".
struct Toast {
    std::string text;
    bool undo;

    bool operator==(const Toast&) const = default;
};

namespace kind {

struct Button {};

// Horizontal slider over `steps` positions between `x0` and `x1`.
struct Slider {
    float x0;
    float x1;
    size_t steps;
};

} // namespace kind

using Kind = std::variant<kind::Button, kind::Slider>;

struct Hit {
    Act act;
    gfx::Rect rect;
    Kind kind;
};

enum class Charge {
    Discharging,
    Charging,
    Full,
};

struct StageView {
    uint32_t dpi;
    size_t index;
    bool enabled;
};

struct BasicView {
    std::optional<uint32_t> dpi;
    // Current / total DPI stage for mice that only report the stage.
    std::optional<uint8_t> stage;
    std::optional<uint8_t> stages;
    // Selectable DPI values (slider positions).
    std::vector<uint32_t> values;
    std::vector<uint32_t> rates;
    std::optional<uint32_t> rate;

    bool operator==(const BasicView&) const = default;
};

// Snapshot of what the screens show; owned by the controller.
struct View {
    Page page;
    size_t period;
    bool connected;
    std::string link;
    uint8_t battery;
    // Coarse battery level: shown with "≈", no mid-level warning.
    bool battery_approx;
    Charge charge;
    std::string battery_note;
    std::vector<StageView> stages;
    size_t active;
    size_t steps;
    size_t polling;
    // Report rate measured from mouse input, while the mouse moves.
    std::optional<uint32_t> measured;
    // Last rate measured, kept while the mouse rests (Overview card).
    std::optional<uint32_t> last_rate;
    std::string today_clicks;
    std::string today_distance;
    std::vector<std::pair<std::string_view, std::string>> tiles;
    // Battery history as (0..1 time, 0..100 %) points.
    std::vector<std::pair<float, float>> chart;
    // X axis labels at 0..1, e.g. (0.5, "6.11.").
    std::vector<std::pair<float, std::string>> chart_ticks;
    // First day of a history shorter than the period, e.g. "8.11.".
    std::optional<std::string> chart_since;
    bool autostart;
    bool installed;
    std::string install_dir;
    std::string error;
    std::string data_dir;
    bool ask_setup;
    bool setup_autostart;
    // Selected entries of the appearance pickers (0 = system).
    size_t theme_pick;
    size_t lang_pick;
    protocol::Lighting lighting;
    std::array<uint32_t, protocol::DPI_COLOR_SLOTS> dpi_colors;
    uint8_t debounce;
    protocol::Lod lod;
    protocol::Power power;
    std::array<protocol::Action, protocol::BUTTON_COUNT> buttons;
    std::vector<std::vector<protocol::MacroEvent>> macros;
    // Open "assign action" dialog.
    std::optional<Picker> picker;
    size_t macro_sel;
    bool recording;
    DelayMode delay_mode;
    // Short warning under the buttons list (e.g. last left click removed).
    std::string notice;
    // What the selected mouse supports; hides other pages.
    devices::Caps caps;
    // Selected mouse, shown under the app name.
    std::string device_name;
    DeviceView device;
    // Open "which mouse" dialog.
    std::optional<Detect> detect;
    // DPI and report rate of driver-based mice.
    BasicView basic;
    // The mouse reports a battery level.
    bool has_battery;
    // Keyboard focus ring (Tab).
    std::optional<Focus> focus;
    std::optional<Toast> toast;
    Sync sync;
    std::optional<Dialog> dialog;
    // Diagnostics section of the Mouse tab is expanded.
    bool diagnostics;
    // Opacity of the pulsing recording dot.
    uint8_t pulse;
    // "New mouse connected" offer over the title row.
    std::optional<Banner> banner;
    // The chosen mouse's devices refuse this user (Linux, no udev rule).
    platform::Access access;
    // "Help add your mouse" wizard.
    std::optional<ReportView> report;
    UpdateView update;
};

// Line under the battery bar. A battery reported in a few coarse
// steps (M705) gets no runtime estimate: it would only mislead.
std::string_view battery_hint(const View& v);

// "56 %", or "≈ 50 %" for a coarse level.
std::string battery_text(const View& v);

gfx::Color battery_color(const View& v);

std::vector<Hit> draw(gfx::Gfx& g, const View& v, std::optional<Act> hot);

} // namespace view
