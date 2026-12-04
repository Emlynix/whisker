// Screens. `draw` paints the whole UI from a `View` snapshot and returns
// the clickable areas (`Hit`) of that frame; the window layer turns mouse
// input on them into `Act`s for the controller. Immediate mode: no widget
// objects, a frame is just a function of state.
//
//  +--------------------------------------------------------+
//  | [logo] WHISKER [mouse name]                    [–] [×] |  title bar 32, drags the window
//  +-----------+--------------------------------------------+
//  | nav x6    |  PAGE TITLE               [status chip]    |
//  | ///////// |  Tab | Tab   (Buttons, Settings only)      |
//  | [PRO]     |  page content (panels)                     |
//  | Profiles  |                                            |
//  | Overlay … |              [toast · Undo]                |
//  | Settings  |                                            |
//  +-----------+--------------------------------------------+
//  | ■ Connected · 78 %                    Update available |  status bar 24
//  +--------------------------------------------------------+
//    176 px          content x = 194 .. 782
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
#include "view/kit.hpp"
#include "view/report.hpp"
#include "view/tui.hpp"
#include "view/update.hpp"

namespace view {

// Rust `pub use buttons::{..}`, `device::{..}`, `report::{..}`,
// `tui::{..}`, `update::{..}`. `pub mod kit` is view/kit.hpp.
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
using report::report_lines;
using report::ReportView;
using report::Sending;
using ReportKind = report::Kind;
using ReportStep = report::Step;
using tui::page_of_key;
using tui::TextBox;
using tui::TextStyle;
using tui::TextUi;
using update::Install;
using update::note_lines;
using update::notes_cut;
using update::Offer;
using update::Probe;
using update::UpdateView;
using UpdateStep = update::Step;

inline constexpr float WIDTH = 800.0f;
inline constexpr float HEIGHT = 600.0f;

// Screens. Macros is a tab of Buttons; Appearance, Mouse and About are
// tabs of Settings (`General`).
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
    About,
    Profiles,
    // Page of the PRO version: a mock-up here (`view::pro`).
    Overlay,
};

// Rust `Page::nav`: sidebar entry the page belongs to, e.g. Macros -> Buttons.
Page nav(Page page);

// Whether a page applies to the selected mouse.
bool page_visible(Page page, const devices::Caps& caps);

// Sidebar pages shown for a mouse, in order (also Ctrl+1..7).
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

// DPI page: the active stage one step down (-1) or up (1).
struct StageNudge {
    int8_t step;
    bool operator==(const StageNudge&) const = default;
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

// Makes this row of the chosen mouse's profiles the active one.
struct Profile {
    size_t index;
    bool operator==(const Profile&) const = default;
};

struct ProfileNew {
    bool operator==(const ProfileNew&) const = default;
};

// A copy of the active profile.
struct ProfileDuplicate {
    bool operator==(const ProfileDuplicate&) const = default;
};

// Starts (or ends) typing the active profile's name.
struct ProfileRename {
    bool operator==(const ProfileRename&) const = default;
};

// Deletes the active profile.
struct ProfileDelete {
    bool operator==(const ProfileDelete&) const = default;
};

// Writes the active profile, or all profiles of all mice, to a file.
struct ProfileExport {
    bool operator==(const ProfileExport&) const = default;
};

struct ProfileExportAll {
    bool operator==(const ProfileExportAll&) const = default;
};

// Adds the profiles of a file.
struct ProfileImport {
    bool operator==(const ProfileImport&) const = default;
};

// Profiles follow the app in focus: on or off.
struct AutoSwitch {
    bool operator==(const AutoSwitch&) const = default;
};

// Opens the list of recently seen apps for the active profile.
struct AppChoose {
    bool operator==(const AppChoose&) const = default;
};

// Row of that list: the app the active profile works for.
struct AppPick {
    size_t index;
    bool operator==(const AppPick&) const = default;
};

// The active profile works for no app.
struct AppClear {
    bool operator==(const AppClear&) const = default;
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

// Switches between the graphical and the text mode.
struct ToggleTui {
    bool operator==(const ToggleTui&) const = default;
};

// Opens or closes the language list.
struct LangMenu {
    bool operator==(const LangMenu&) const = default;
};

// Settings › Appearance › Effects.
struct FxTexture {
    bool operator==(const FxTexture&) const = default;
};

struct FxMotion {
    bool operator==(const FxMotion&) const = default;
};

// A control of a PRO mock-up: answers the pointer, does nothing.
struct Mock {
    uint8_t id;
    bool operator==(const Mock&) const = default;
};

// A control of the attached edition's page, by the id it gave it.
struct Ext {
    uint16_t id;
    bool operator==(const Ext&) const = default;
};

// Title bar: its empty part (moves the window) and the window buttons.
struct Caption {
    bool operator==(const Caption&) const = default;
};

struct WinMinimize {
    bool operator==(const WinMinimize&) const = default;
};

struct WinClose {
    bool operator==(const WinClose&) const = default;
};

// Crash notice: opens the diagnostic log.
struct ShowLog {
    bool operator==(const ShowLog&) const = default;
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

// Sends the text shown to the developers.
struct ReportSend {
    bool operator==(const ReportSend&) const = default;
};

// The id of the sent report to the clipboard.
struct ReportCopyId {
    bool operator==(const ReportCopyId&) const = default;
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
    act::Nav, act::Activate, act::Toggle, act::Slider, act::StageNudge, act::Polling, act::Period, act::Autostart,
    act::Install, act::Uninstall, act::SetupAutostart, act::SetupInstall, act::SetupSkip, act::Theme, act::Lang,
    act::Effect, act::Brightness, act::Speed, act::Direction, act::Steady, act::Breath, act::DarkMoving,
    act::DpiColor, act::Debounce, act::Lod, act::Sleep, act::EditButton, act::ResetButtons, act::PickTab,
    act::PickAction, act::PickMod, act::PickCapture, act::PickInterval, act::PickLoops, act::PickMacro,
    act::PickMode, act::PickApply, act::PickCancel, act::MacroSel, act::MacroRecord, act::MacroClear,
    act::MacroDelay, act::Profile, act::ProfileNew, act::ProfileDuplicate, act::ProfileRename, act::ProfileDelete,
    act::ProfileExport, act::ProfileExportAll, act::ProfileImport, act::AutoSwitch, act::AppChoose, act::AppPick,
    act::AppClear, act::ChangeMouse, act::BasicDpi, act::BasicRate, act::DetectSel, act::DetectBrand,
    act::DetectFound, act::DetectUse, act::DetectCancel, act::DetectBack, act::DetectList, act::Undo, act::About,
    act::CloseDialog, act::ToggleTui, act::LangMenu, act::FxTexture, act::FxMotion, act::Mock, act::Ext,
    act::Caption, act::WinMinimize, act::WinClose, act::ShowLog, act::OpenWeb, act::Diagnostics,
    act::CopyDiagnostics, act::CopyCommand, act::AssignMacro, act::AssignTo, act::BannerSwitch, act::BannerDismiss,
    act::ReportOpen, act::ReportSel, act::ReportRead, act::ReportCopy, act::ReportSend, act::ReportCopyId,
    act::ReportIssue, act::ReportCheck, act::ReportAnswer, act::ReportCancelChecks, act::ReportClose,
    act::UpdateShow, act::UpdateCheck, act::UpdateAuto, act::UpdateInstall, act::UpdateLater, act::UpdateSkip,
    act::UpdatePage>;

// Small modal dialogs (the bigger ones have their own state).
enum class Dialog {
    // The last run crashed or was closed while hung.
    Crashed,
    AssignMacro,
    Update,
    // The recently seen apps, to pick one for the active profile.
    AppPick,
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

// A row of the Profiles page.
struct ProfileRow {
    std::string name;
    // Program the profile works for while it is in focus; empty for none.
    std::string app;
    // Buttons that differ from the default layout.
    size_t remapped;
    // Recorded macros.
    size_t macros;

    bool operator==(const ProfileRow&) const = default;
};

// Bottom message, e.g. "All buttons reset · Undo".
struct Toast {
    std::string text;
    bool undo;

    bool operator==(const Toast&) const = default;
};

namespace kind {

struct Button {};

// Empty part of the title bar: dragging it moves the window.
struct Caption {};

// Horizontal slider over `steps` positions between `x0` and `x1`.
struct Slider {
    float x0;
    float x1;
    size_t steps;
};

} // namespace kind

using Kind = std::variant<kind::Button, kind::Caption, kind::Slider>;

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
    // Effects: background grid and texture, subtle animations.
    bool fx_texture;
    bool fx_motion;
    // Opacity of the connection mark; it breathes while animations run.
    uint8_t status_pulse;
    // Text mode: the window drawn as a terminal screen (`view::tui`).
    bool tui;
    size_t lang_pick;
    // The language list is open (Settings › General).
    bool lang_menu;
    protocol::Lighting lighting;
    std::array<uint32_t, protocol::DPI_COLOR_SLOTS> dpi_colors;
    uint8_t debounce;
    protocol::Lod lod;
    protocol::Power power;
    std::array<protocol::Action, protocol::BUTTON_COUNT> buttons;
    std::vector<std::vector<protocol::MacroEvent>> macros;
    // Profiles of the chosen mouse.
    std::vector<ProfileRow> profiles;
    // Row of the active profile.
    size_t profile;
    // The active profile's new name while it is typed.
    std::optional<std::string> rename;
    // Profiles follow the app in focus.
    bool auto_profiles;
    // This system tells which app is in focus.
    bool auto_known;
    // Programs seen in focus lately, the last first.
    std::vector<std::string> apps;
    // Open "assign action" dialog.
    std::optional<Picker> picker;
    size_t macro_sel;
    bool recording;
    DelayMode delay_mode;
    // Short warning under the buttons list (e.g. last left click removed).
    std::string notice;
    // What the selected mouse supports; hides other pages.
    devices::Caps caps;
    // Where the chosen mouse has its buttons: the drawing on the Buttons page.
    devices::Layout layout;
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
