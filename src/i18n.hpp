// UI translations. One table per language, indexed by `T`. `{}` marks a
// value filled in by `fill`, e.g. `fill(tr(T::StageOf), {"2", "6"})`.
// A missing or mis-sized table is a compile error.
#pragma once

#include <array>
#include <cstddef>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace i18n {

enum class T : size_t {
    PageOverview,
    PageDpi,
    PagePolling,
    PageStats,
    PageAppearance,
    PageSettings,
    LinkSearching,
    LinkConnected,
    LinkAsleep,
    LinkNoReceiver,
    Battery,
    Charging,
    FullyCharged,
    EtaPending,
    EtaDays,
    EtaHours,
    ActiveDpi,
    StageOf,
    PollingRate,
    MeasuredValue,
    Today,
    ClicksMoved,
    QuickDpi,
    ColActive,
    PollingHelp,
    PeriodToday,
    PeriodWeek,
    PeriodAll,
    TileClicks,
    TileLeft,
    TileRight,
    TileMiddleSide,
    TileWheel,
    TileDistance,
    ChartTitle,
    ChartNow,
    ChartEmpty,
    Installed,
    NotInstalled,
    InstallDesc,
    Install,
    Uninstall,
    InstallFailed,
    Autostart,
    AutostartDesc,
    About,
    AboutTray,
    DataDir,
    Theme,
    Language,
    FollowSystem,
    SetupTitle,
    SetupText,
    SetupAutostart,
    JustRun,
    TrayOpen,
    TrayQuit,
    TipBattery,
    TipCharging,
    UninstallConfirm,
    PageLighting,
    Debounce,
    DebounceHelp,
    LiftOff,
    SleepAfter,
    Minutes,
    EffectCaption,
    EffOff,
    EffStreaming,
    EffBreathing,
    EffSteady,
    EffNeon,
    EffSnake,
    EffColorful,
    EffWave,
    Brightness,
    Speed,
    DirectionCaption,
    ColorCaption,
    ColorsCaption,
    DarkMoving,
    LightingNote,
    ColCycle,
    PageButtons,
    PageMacros,
    BtnLeft,
    BtnRight,
    BtnMiddle,
    BtnBack,
    BtnForward,
    BtnDpi,
    ActLeft,
    ActRight,
    ActMiddle,
    ActBack,
    ActForward,
    ActDpiLoop,
    ActDisable,
    ActEffect,
    ActFire,
    ActFireHeld,
    ActMacro,
    ModeTimes,
    ModeHeld,
    ModeToggle,
    MediaPlayer,
    PrevTrack,
    NextTrack,
    StopMedia,
    PlayPause,
    Mute,
    VolumeUp,
    VolumeDown,
    Mail,
    Calculator,
    ThisPc,
    Copy,
    Paste,
    Cut,
    SelectAll,
    NewDoc,
    Save,
    Print,
    Explorer,
    Undo,
    CloseWindow,
    ShowDesktop,
    RunDialog,
    Minimize,
    Maximize,
    TabMouse,
    TabMedia,
    TabShortcuts,
    TabKeyboard,
    TabFire,
    TabMacro,
    TabOther,
    PickTitle,
    PressKey,
    Waiting,
    Apply,
    Cancel,
    RestoreDefault,
    Interval,
    Repeat,
    Modifiers,
    KeyCaption,
    Playback,
    MacroPickHint,
    NeedLeft,
    ResetAll,
    Record,
    StopRec,
    Clear,
    DelayCaption,
    DelayRecorded,
    MacroEmpty,
    MacroUsedBy,
    MacroUnused,
    Recording,
    Steps,
    ButtonsNote,
    MacroWarn,
    TabGeneral,
    DetectTitle,
    BadgeFull,
    BadgeExperimental,
    UseMouse,
    NoMouse,
    GenericMouse,
    UnknownMouse,
    ChangeMouse,
    DevModel,
    DevSupport,
    DevConnection,
    LinkReceiver,
    LinkCable,
    DevUsbId,
    DevManufacturer,
    DevProduct,
    DevFirmware,
    DevSensor,
    DevProtocol,
    DevSerial,
    DevStatus,
    NotReported,
    DevOffline,
    ExperimentalNote,
    ActiveLocked,
    OfflineBanner,
    SyncWaiting,
    SyncSaved,
    UndoBtn,
    ToastReset,
    ToastCleared,
    AssignMacro,
    AssignMacroTitle,
    Details,
    Diagnostics,
    CopySupport,
    Copied,
    LegendStats,
    OtherMouse,
    ChartToday,
    ChartAll,
    License,
    Close,
    AboutTagline,
    Disconnected,
    RecordingSteps,
    MacroEmptyHint,
    MacroNone,
    ChartSince,
    DirForward,
    DirReverse,
    NewMouseBanner,
    NewMouseTitle,
    NewMouseTip,
    SwitchMouse,
    NotNow,
    BrandOem,
    OtherBrand,
    OtherBrandMouse,
    BadgePartial,
    DetectedCaption,
    CurrentTag,
    // Detect dialog: the mouse in use talks through a receiver.
    ViaReceiver,
    BackToDetected,
    BrandCaption,
    ModelCaption,
    HelpAddMouse,
    StepOf,
    ReportFinding,
    ReportReading,
    ReportIntro,
    ReportPickCaption,
    ReportRead,
    ReportCaption,
    ReportCheck,
    ReportIssue,
    ReportPasteNote,
    CheckIntro,
    CheckCancel,
    Skip,
    No,
    Yes,
    Done,
    MissingMouse,
    CheckOf,
    CheckDpi,
    CheckRate,
    CheckBattery,
    Measuring,
    ChecksDone,
    ReportNoMouse,
    SearchAgain,
    OpenedInBrowser,
    UpdateAvailable,
    UpdateTitle,
    UpdateInstalled,
    UpdateNotes,
    UpdateNow,
    UpdateLater,
    UpdateSkip,
    UpdateDownloading,
    UpdateFailed,
    UpdatePage,
    UpdateCheck,
    UpdateAuto,
    UpdateAutoDesc,
    UpdateChecking,
    UpToDate,
    UpdateCheckFailed,
    // About: what the daily update check reveals.
    UpdatePrivacy,
    // Linux without the udev rule: the mouse can't be opened.
    AccessNeeded,
    // What to do with the copied command.
    AccessSteps,
    CopyCommand,
    // Detect dialog: from the detected mice to the lists.
    NotListed,
    // Settings › Mouse: firmware known only from the receiver.
    ReceiverFw,
    // Overview: no report rate measured yet.
    MoveMouse,
    // Overview: the last report rate measured, kept when the mouse rests.
    MeasuredMoving,
    // Settings › General: start at sign-in needs the installed copy.
    AutostartLater,
    // Update dialog: the changelog was cut; opens the release page.
    FullNotes,
    // Detect dialog: the mice shown are the last list, a new one is being read.
    DetectRefetching,
    // Notice after a run that crashed or was closed while hung.
    CrashTitle,
    CrashText,
    ShowLog,
    // Report view: the text shown goes to the developers.
    Send,
    Sending,
    // `{}` = the report id to quote.
    Sent,
    SendFailed,
    // Where "Send" takes the text.
    SendHint,
    LogCaption,
    // Copies the id of the sent report.
    CopyId,
    // Sidebar: pages of the PRO version.
    PageProfiles,
    PageOverlay,
    // Overview: link to the DPI page.
    EditStages,
    // On a panel of the PRO version.
    ProOnly,
    // DPI page: title of the list, and `{}` = number of one stage.
    Stages,
    StageN,
    // Settings › Appearance: the effects panel.
    Effects,
    FxMotion,
    FxTexture,
    FxNote,
    // Profiles page: buttons of the list.
    ProfileNew,
    ProfileDuplicate,
    ProfileRename,
    ProfileDelete,
    // Overview panel and the tray menu: the active profile.
    Profile,
    ProfileManage,
    // Name shown for a profile that was never named.
    ProfileDefault,
    // `{}` = number of a new profile.
    ProfileN,
    ColName,
    ProfileActive,
    ProfileNote,
    // While a profile name is typed.
    RenameHint,
    // `{}` = name of the deleted profile.
    ToastProfileDeleted,
    // `{}` = the remembered mouse that was connected.
    SwitchedTo,
    // Profiles page: the active profile, or all of them, to a file and back.
    ProfileExport,
    ProfileExportAll,
    ProfileImport,
    // `{}` = name of the written file.
    ToastExported,
    ToastExportFailed,
    // `{}` = number of profiles taken from the file.
    ToastImported,
    ToastImportNone,
    // Parts of the import toast after "Profiles imported: N"; `{}` = a count.
    ImportElsewhere,
    ImportSame,
    ImportSkipped,
    // Profiles page: profiles that follow the app in focus.
    AutoSwitch,
    AutoSwitchOn,
    AutoNote,
    AutoUnknown,
    ColApp,
    AppChoose,
    AppClear,
    // Dialog: `{}` = name of the profile the app is chosen for.
    AppPickTitle,
    AppPickHint,
    AppPickEmpty,
};

enum class Lang {
    En,
    Sk,
    Cs,
    Pl,
    De,
    Fr,
    Es,
    Pt,
    It,
    Ja,
    Ko,
    ZhHans,
    ZhHant,
};

// Rust `Lang::ALL`.
inline constexpr std::array<Lang, 13> LANG_ALL = {
    Lang::En, Lang::Sk, Lang::Cs, Lang::Pl, Lang::De, Lang::Fr, Lang::Es,
    Lang::Pt, Lang::It, Lang::Ja, Lang::Ko, Lang::ZhHans, Lang::ZhHant,
};

// Rust `Lang::code`: stable id used in the config file.
std::string_view code(Lang l);

// Rust `Lang::native`: name in the language itself, shown in the picker.
std::string_view native(Lang l);

// Rust `Lang::from_code`.
std::optional<Lang> from_code(std::string_view code);

void set_lang(Lang l);

Lang lang();

std::string_view tr(T k);

// Runs `f` with texts in `l`, then restores the UI language; e.g. a
// support report in English (UI thread only).
template <class F>
auto with_lang(Lang l, F f) -> std::invoke_result_t<F> {
    const Lang ui = lang();
    set_lang(l);
    if constexpr (std::is_void_v<std::invoke_result_t<F>>) {
        f();
        set_lang(ui);
    } else {
        auto r = f();
        set_lang(ui);
        return r;
    }
}

// Replaces each `{}` with the next argument: `fill("{} of {}", {"2", "6"})`.
std::string fill(std::string_view s, std::span<const std::string_view> args);

// `fill` with a braced list of arguments (a span cannot bind one before C++26).
inline std::string fill(std::string_view s, std::initializer_list<std::string_view> args) {
    return fill(s, std::span<const std::string_view>(args.begin(), args.size()));
}

// OS UI language mapped to a supported one, English otherwise.
Lang system_lang();

} // namespace i18n
