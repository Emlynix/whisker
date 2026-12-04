// Profiles: named button layouts with their macros. One is active; its
// layout is what the Buttons and Macros pages edit and what the mouse
// has. Switching sends the other layout to the mouse.
//
//   Profiles page · Overview · tray menu ── Act::Profile(i) / TrayAction::Profile(i)
//          │
//          ▼
//   switch_profile ── AppConfig::activate ── SetButtons to the mouse ── config.txt
//
// A profile belongs to the mouse it was made for; the pages and the tray
// list only the chosen mouse's profiles, so `Act::Profile(i)` counts rows
// of that list. Export writes the active profile or all of them to a
// file the user picks; import adds a file's profiles to the list.
//
// Automatic switching: a profile may name a program. Once a second the
// app in focus is looked up; while it is that program, its profile works.
//
//   app in focus      working profile
//   game.exe          the profile with app = game.exe
//   anything else     the profile the user chose (`Profile::current`),
//                     which is never one that works for an app
//   Whisker itself    no change, so the working profile can be edited
#include "app/profiles.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "app/internal.hpp"
#include "devices.hpp"
#include "i18n.hpp"
#include "log.hpp"
#include "mouse.hpp"
#include "platform/platform.hpp"
#include "protocol.hpp"
#include "shell.hpp"
#include "store.hpp"
#include "util.hpp"
#include "view.hpp"

namespace app {

namespace profiles {

// What a new profile starts from.
enum class Seed {
    // The default layout, no macros.
    Blank,
    // A copy of the active profile.
    Active,
};

// Which profiles an export takes.
enum class Scope {
    // The active profile.
    Active,
    // Every profile of every mouse: a backup.
    All,
};

namespace {

using i18n::fill;
using i18n::T;
using i18n::tr;
using protocol::DEFAULT_ACTIONS;
using shell::Mods;
using store::AppConfig;
using store::Profile;
using store::PROFILE_MAX;
using store::PROFILE_NAME_MAX;
using store::PROFILE_TOTAL;
using view::ProfileRow;

// Programs remembered for the "choose app" list, the last seen first.
constexpr size_t RECENT_APPS = 8;

// Extension of an exported file.
constexpr std::string_view PROFILE_EXT = "whisker";

constexpr uint16_t VK_BACK = 0x08;
constexpr uint16_t VK_RETURN = 0x0D;
constexpr uint16_t VK_ESCAPE = 0x1B;
constexpr uint16_t VK_SPACE = 0x20;
constexpr uint16_t VK_0 = 0x30;
constexpr uint16_t VK_9 = 0x39;
constexpr uint16_t VK_A = 0x41;
constexpr uint16_t VK_Z = 0x5A;
constexpr uint16_t VK_NUMPAD0 = 0x60;
constexpr uint16_t VK_NUMPAD9 = 0x69;
constexpr uint16_t VK_MINUS = 0xBD;
constexpr uint16_t VK_PERIOD = 0xBE;

// Rust `a.eq_ignore_ascii_case(b)`.
bool same_ci(std::string_view a, std::string_view b) {
    return a.size() == b.size() && util::ascii_lower(a) == util::ascii_lower(b);
}

// Rust `String::pop()`: drops the last character, all its UTF-8 bytes.
void pop_char(std::string& s) {
    while (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xC0) == 0x80) {
        s.pop_back();
    }
    if (!s.empty()) {
        s.pop_back();
    }
}

// Rust `s.trim_end()` (names hold ASCII blanks only).
std::string_view trim_end(std::string_view s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
        s.remove_suffix(1);
    }
    return s;
}

// Rust `path.file_name().to_string_lossy()`.
std::string file_name_of(const std::filesystem::path& p) {
    const std::u8string s = p.filename().u8string();
    return std::string(s.begin(), s.end());
}

// The name shown: a profile never named is "Default".
std::string label(const Profile& p) {
    return p.name.empty() ? std::string(tr(T::ProfileDefault)) : p.name;
}

// Model id of the chosen mouse; empty before the first choice.
std::string_view device_of(const AppConfig& cfg) {
    return cfg.device ? std::string_view(*cfg.device) : std::string_view();
}

// Indexes of the chosen mouse's profiles, in list order: the ones the
// pages and the tray show.
std::vector<size_t> own(const AppConfig& cfg) {
    const std::string_view device = device_of(cfg);
    std::vector<size_t> out;
    for (size_t i = 0; i < cfg.profiles.size(); i++) {
        if (cfg.profiles[i].device == device) {
            out.push_back(i);
        }
    }
    return out;
}

// Rows of the Profiles page with the row of the active profile; the
// active one counts the working layout.
std::pair<std::vector<ProfileRow>, size_t> rows(const AppConfig& cfg) {
    const std::vector<size_t> mine = own(cfg);
    const auto row = [&](size_t k) {
        const Profile& p = cfg.profiles[k];
        const bool active = k == cfg.profile;
        const auto& buttons = active ? cfg.buttons : p.buttons;
        const auto& macros = active ? cfg.macros : p.macros;

        size_t remapped = 0;
        for (size_t b = 0; b < buttons.size(); b++) {
            remapped += buttons[b] != DEFAULT_ACTIONS[b] ? 1 : 0;
        }
        const size_t recorded = static_cast<size_t>(std::ranges::count_if(macros, [](const auto& m) { return !m.empty(); }));
        return ProfileRow{.name = label(p), .app = p.app, .remapped = remapped, .macros = recorded};
    };

    std::vector<ProfileRow> out;
    for (size_t k : mine) {
        out.push_back(row(k));
    }
    const auto at = std::ranges::find(mine, cfg.profile);
    const size_t active = at == mine.end() ? 0 : static_cast<size_t>(at - mine.begin());
    return {std::move(out), active};
}

// Names of the profiles of `device`.
std::vector<std::string_view> names_of(const AppConfig& cfg, std::string_view device) {
    std::vector<std::string_view> out;
    for (const Profile& p : cfg.profiles) {
        if (p.device == device) {
            out.push_back(p.name);
        }
    }
    return out;
}

bool contains(const std::vector<std::string_view>& taken, std::string_view name) {
    return std::ranges::find(taken, name) != taken.end();
}

// "Profile N" with the lowest N none of `taken` has.
std::string free_name(const std::vector<std::string_view>& taken) {
    const auto name = [](size_t n) { return fill(tr(T::ProfileN), {std::to_string(n)}); };
    size_t n = 1;
    while (contains(taken, name(n))) {
        n++;
    }
    return name(n);
}

// `base` with the lowest free number from 2, e.g. "FPS" -> "FPS 2";
// `base` is cut to leave room for the number.
std::string numbered(const std::vector<std::string_view>& taken, std::string_view base) {
    // Room for " 2" .. " 9": a mouse has at most `PROFILE_MAX` profiles.
    constexpr size_t SUFFIX = 2;
    std::u32string chars = utf8::chars(base);
    if (chars.size() > PROFILE_NAME_MAX - SUFFIX) {
        chars.resize(PROFILE_NAME_MAX - SUFFIX);
    }
    const std::string cut = utf8::encode(chars);
    const auto name = [&](size_t n) { return std::string(trim_end(cut)) + " " + std::to_string(n); };
    size_t n = 2;
    while (contains(taken, name(n))) {
        n++;
    }
    return name(n);
}

// Appends a profile of the chosen mouse and makes it the active one;
// `false` when the mouse's list, or the whole one, is full.
bool add(AppConfig& cfg, Seed seed) {
    if (own(cfg).size() >= PROFILE_MAX || cfg.profiles.size() >= PROFILE_TOTAL) {
        return false;
    }
    cfg.keep_active();
    const std::string device(device_of(cfg));
    const std::vector<std::string_view> taken = names_of(cfg, device);
    Profile fresh;
    switch (seed) {
    case Seed::Blank:
        fresh.name = free_name(taken);
        fresh.device = device;
        break;
    case Seed::Active: {
        const Profile& from = cfg.profiles[cfg.profile];
        fresh = from;
        fresh.name = numbered(taken, label(from));
        fresh.device = device;
        // The app stays with the original: a program has one profile.
        fresh.app.clear();
        break;
    }
    }
    cfg.profiles.push_back(std::move(fresh));
    return cfg.activate(cfg.profiles.size() - 1);
}

// Deletes the active profile; the mouse's profile taking its place
// becomes active. The mouse's last profile stays. Returns what Undo puts
// back.
std::optional<Undo> remove(AppConfig& cfg) {
    const std::vector<size_t> before = own(cfg);
    const auto it = std::ranges::find(before, cfg.profile);
    if (it == before.end()) {
        return std::nullopt;
    }
    const size_t row = static_cast<size_t>(it - before.begin());
    if (before.size() <= 1) {
        return std::nullopt;
    }
    cfg.keep_active();
    const size_t at = cfg.profile;
    Profile gone = std::move(cfg.profiles[at]);
    cfg.profiles.erase(cfg.profiles.begin() + static_cast<std::ptrdiff_t>(at));
    const std::vector<size_t> after = own(cfg);
    cfg.set_active(after[std::min(row, after.size() - 1)]);
    return Undo{undo::Profile{.at = at, .profile = std::move(gone)}};
}

} // namespace

// Undo of `remove`: the profile is back at its place and active.
void restore(AppConfig& cfg, size_t at, Profile profile) {
    cfg.keep_active();
    at = std::min(at, cfg.profiles.size());
    cfg.profiles.insert(cfg.profiles.begin() + static_cast<std::ptrdiff_t>(at), std::move(profile));
    cfg.set_active(at);
}

namespace {

// The profile that works when no app asks for another: the one the user
// chose, unless that works for an app (it would then work in every other
// app too); then the mouse's first profile without an app.
std::optional<size_t> chosen(const AppConfig& cfg) {
    const std::string_view device = device_of(cfg);
    std::optional<size_t> first;
    for (size_t i = 0; i < cfg.profiles.size(); i++) {
        const Profile& p = cfg.profiles[i];
        if (p.device != device || !p.app.empty()) {
            continue;
        }
        if (p.current) {
            return i;
        }
        if (!first) {
            first = i;
        }
    }
    return first;
}

// The profile automatic switching wants at work while `front` is the
// app in focus; `None` to leave things as they are: switching is off,
// the app is unknown or Whisker itself (`own`), or the profile works
// already.
std::optional<size_t> auto_target(const AppConfig& cfg, std::optional<std::string_view> front, std::string_view own) {
    if (!cfg.auto_profiles) {
        return std::nullopt;
    }
    if (!front || same_ci(*front, own)) {
        return std::nullopt;
    }
    const std::string_view device = device_of(cfg);
    std::optional<size_t> for_front;
    for (size_t i = 0; i < cfg.profiles.size(); i++) {
        const Profile& p = cfg.profiles[i];
        if (p.device == device && !p.app.empty() && same_ci(p.app, *front)) {
            for_front = i;
            break;
        }
    }
    const std::optional<size_t> target = for_front ? for_front : chosen(cfg);
    return util::filter(target, [&](size_t i) { return i != cfg.profile; });
}

// Puts `app` first among the recently seen ones.
void note_app(std::vector<std::string>& recent, std::string_view app) {
    std::erase_if(recent, [&](const std::string& a) { return same_ci(a, app); });
    recent.insert(recent.begin(), std::string(app));
    if (recent.size() > RECENT_APPS) {
        recent.resize(RECENT_APPS);
    }
}

// Gives `app` to the working profile; a program has one profile, so any
// other profile of the mouse loses it. An empty name takes it away.
// A profile that gets an app stops being the chosen one: the mouse's
// first profile without an app is, so other apps do not get this one.
void set_app(AppConfig& cfg, std::string_view name) {
    std::string app = store::clean_app(name);
    const std::string device(device_of(cfg));
    for (Profile& p : cfg.profiles) {
        if (p.device == device && same_ci(p.app, app)) {
            p.app.clear();
        }
    }
    if (cfg.profile >= cfg.profiles.size()) {
        return;
    }
    Profile& p = cfg.profiles[cfg.profile];
    p.app = std::move(app);
    if (p.app.empty() || !std::exchange(p.current, false)) {
        return;
    }
    for (Profile& next : cfg.profiles) {
        if (next.device == device && next.app.empty()) {
            next.current = true;
            return;
        }
    }
}

// File name of this program, as the app in focus is named.
std::string own_app() {
    const auto exe = platform::current_exe();
    if (!exe || !exe->has_filename()) {
        return {};
    }
    return file_name_of(*exe);
}

// The text of an export and the file name proposed for it.
std::pair<std::string, std::string> export_(AppConfig& cfg, Scope scope) {
    constexpr std::string_view ALL_NAME = "whisker-profiles";
    cfg.keep_active();
    std::vector<const Profile*> picked;
    std::string name;
    switch (scope) {
    case Scope::Active:
        if (cfg.profile < cfg.profiles.size()) {
            picked.push_back(&cfg.profiles[cfg.profile]);
            name = label(cfg.profiles[cfg.profile]);
        }
        break;
    case Scope::All:
        for (const Profile& p : cfg.profiles) {
            picked.push_back(&p);
        }
        name = ALL_NAME;
        break;
    }
    return {store::export_profiles(picked), name + "." + std::string(PROFILE_EXT)};
}

// What became of the profiles of an imported file.
struct Imported {
    // Added to the chosen mouse: they show in the list.
    size_t here = 0;
    // Added to other mice: shown once such a mouse is chosen.
    size_t elsewhere = 0;
    // The same profile is already there.
    size_t same = 0;
    // Made for a mouse Whisker does not know, or over a mouse's limit.
    size_t skipped = 0;
    // The working layout was replaced: it has to go to the mouse.
    bool layout = false;

    bool operator==(const Imported&) const = default;
};

// A profile as a mouse gets it at first: never named, nothing changed.
bool untouched(const Profile& p) {
    return p.name.empty() && p.app.empty() && p.buttons == DEFAULT_ACTIONS &&
           std::ranges::all_of(p.macros, [](const auto& m) { return m.empty(); });
}

// Marks profile `i` as its mouse's active one; on the chosen mouse it
// becomes the working one.
void make_current(AppConfig& cfg, size_t i) {
    if (cfg.profiles[i].device == device_of(cfg)) {
        cfg.set_active(i);
        return;
    }
    const std::string device = cfg.profiles[i].device;
    for (size_t k = 0; k < cfg.profiles.size(); k++) {
        if (cfg.profiles[k].device == device) {
            cfg.profiles[k].current = k == i;
        }
    }
}

// The present id of a known model with button settings, for `merge`.
using ModelOf = std::optional<std::string> (*)(std::string_view);

// Adds the profiles of an imported file. A profile keeps the mouse it
// was made for (one made for none goes to the chosen mouse) and waits
// there until that mouse is chosen.
//
//   the same profile is already there     -> left out (a file imported twice)
//   its mouse has only the untouched one  -> takes its place; the file's
//                                            active mark holds (a restore)
//   its mouse is unknown, or has 8        -> skipped (`model` gives the
//                                            present id of a known model
//                                            with button settings)
//   the name is taken on its mouse        -> gets a number, "FPS 2"
Imported merge(AppConfig& cfg, std::vector<Profile> incoming, ModelOf model) {
    cfg.keep_active();
    const std::string chosen_dev(device_of(cfg));
    Imported out;
    // Mice whose untouched profile gave way: the file says which is active.
    std::vector<std::string> restored;
    const auto was_restored = [&](const std::string& d) { return std::ranges::find(restored, d) != restored.end(); };

    for (Profile& p : incoming) {
        if (p.device.empty()) {
            p.device = chosen_dev;
        }
        const auto same = [&](const Profile& q) {
            return q.device == p.device && q.name == p.name && q.buttons == p.buttons && q.macros == p.macros;
        };
        if (std::ranges::any_of(cfg.profiles, same)) {
            out.same += 1;
            continue;
        }
        // Only a mouse with button settings has profiles; an old id of
        // the model becomes its present one.
        std::optional<std::string> id = model(p.device);
        if (!id) {
            out.skipped += 1;
            continue;
        }
        p.device = std::move(*id);

        std::vector<size_t> theirs;
        for (size_t i = 0; i < cfg.profiles.size(); i++) {
            if (cfg.profiles[i].device == p.device) {
                theirs.push_back(i);
            }
        }
        // A mouse with nothing of its own yet is restored from the file.
        const bool fresh = theirs.size() == 1 && untouched(cfg.profiles[theirs[0]]) && !was_restored(p.device);
        if (theirs.empty() || fresh) {
            restored.push_back(p.device);
            p.current = true;
        }
        size_t at = cfg.profiles.size();
        if (fresh) {
            at = theirs[0];
        } else if (theirs.size() >= PROFILE_MAX || cfg.profiles.size() >= PROFILE_TOTAL) {
            out.skipped += 1;
            continue;
        }

        // A program has one profile of a mouse: the one that has it keeps it.
        if (std::ranges::any_of(theirs, [&](size_t i) { return !fresh && same_ci(cfg.profiles[i].app, p.app); })) {
            p.app.clear();
        }
        std::vector<std::string_view> names;
        for (size_t i : theirs) {
            if (!fresh) {
                names.push_back(cfg.profiles[i].name);
            }
        }
        if (contains(names, p.name)) {
            p.name = numbered(names, label(p));
        }
        const bool active = std::exchange(p.current, false) && was_restored(p.device);
        const bool here = p.device == chosen_dev;
        if (fresh) {
            cfg.profiles[at] = std::move(p);
        } else {
            cfg.profiles.push_back(std::move(p));
        }
        if (active) {
            make_current(cfg, at);
            out.layout |= here;
        }
        if (here) {
            out.here += 1;
        } else {
            out.elsewhere += 1;
        }
    }
    return out;
}

// The present id of a catalogue model that has button settings.
std::optional<std::string> with_buttons(std::string_view id) {
    const devices::Model* m = devices::by_id(id);
    if (m == nullptr || !m->caps.buttons) {
        return std::nullopt;
    }
    return m->id;
}

// The toast after an import: what was added here, and what the list
// does not show.
std::string import_note(Imported i) {
    if (i == Imported{}) {
        return std::string(tr(T::ToastImportNone));
    }
    std::string note = fill(tr(T::ToastImported), {std::to_string(i.here)});
    const std::array<std::pair<size_t, T>, 3> parts = {{
        {i.elsewhere, T::ImportElsewhere},
        {i.same, T::ImportSame},
        {i.skipped, T::ImportSkipped},
    }};
    for (const auto& [count, part] : parts) {
        if (count > 0) {
            note += " · " + fill(tr(part), {std::to_string(count)});
        }
    }
    return note;
}

// The character a key types into a profile name: letters, digits, space,
// `-` and `.` (what `store::clean_name` keeps). The app gets keys, not
// text, so other characters cannot be typed. Digits come with or without
// Shift: Slovak and Czech keyboards have them on Shift.
std::optional<char> typed(uint16_t vk, Mods m) {
    if (m.ctrl || m.alt || m.win) {
        return std::nullopt;
    }
    const auto ascii = [&](char base, uint16_t from) { return static_cast<char>(base + static_cast<uint8_t>(vk - from)); };
    if (vk >= VK_A && vk <= VK_Z) {
        return m.shift ? ascii('A', VK_A) : ascii('a', VK_A);
    }
    if (vk >= VK_0 && vk <= VK_9) {
        return ascii('0', VK_0);
    }
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) {
        return ascii('0', VK_NUMPAD0);
    }
    if (vk == VK_SPACE) {
        return ' ';
    }
    if (vk == VK_MINUS && !m.shift) {
        return '-';
    }
    if (vk == VK_PERIOD && !m.shift) {
        return '.';
    }
    return std::nullopt;
}

} // namespace

} // namespace profiles

using namespace profiles;
namespace window = platform::window;

// Profile names and counts for the pages, and the tray's list. A mouse
// without button settings has no use for profiles: no list.
void Controller::sync_profiles() {
    std::tie(view.profiles, view.profile) = rows(cfg);
    view.auto_profiles = cfg.auto_profiles && view.auto_known;
    std::vector<std::string> names;
    if (view.caps.buttons) {
        for (const view::ProfileRow& r : view.profiles) {
            names.push_back(r.name);
        }
    }
    window::set_tray_profiles(names, view.profile);
    sync_app_watch();
}

void Controller::profile_act(::view::Act a) {
    namespace act = ::view::act;
    std::visit(util::overloaded{
                   [&](const act::Profile& p) { switch_profile(p.index); },
                   [&](const act::ProfileNew&) { add_profile(Seed::Blank); },
                   [&](const act::ProfileDuplicate&) { add_profile(Seed::Active); },
                   [&](const act::ProfileRename&) { view.rename = std::string(); },
                   [&](const act::ProfileDelete&) { delete_profile(); },
                   [&](const act::ProfileExport&) { export_profiles(Scope::Active); },
                   [&](const act::ProfileExportAll&) { export_profiles(Scope::All); },
                   [&](const act::ProfileImport&) { import_profiles(); },
                   [&](const act::AutoSwitch&) { toggle_auto(); },
                   [&](const act::AppChoose&) { view.dialog = ::view::Dialog::AppPick; },
                   [&](const act::AppPick& p) { pick_app(p.index); },
                   [&](const act::AppClear&) { assign_app(""); },
                   [](const auto&) {},
               },
               a);
}

// The app in focus is looked up while it matters: switching is on, or
// the window is open and may show the "choose app" list. Never in a
// demo, where nothing outside the window counts.
void Controller::sync_app_watch() {
    const bool wanted = view.caps.buttons && view.auto_known && (cfg.auto_profiles || visible) && !platform::demo();
    if (wanted == app_watch) {
        return;
    }
    app_watch = wanted;
    if (wanted) {
        window::set_timer(TIMER_APP, APP_MS);
    } else {
        window::kill_timer(TIMER_APP);
    }
}

// One look at the app in focus: it joins the recent ones, and its
// profile is put to work once the app is in front for a second look
// (focus that only passes by, as a notification's, switches nothing).
// The mouse gets the layout only if it differs from the one at work;
// the config is not written: the chosen profile has not changed.
void Controller::watch_app() {
    std::optional<std::string> now = platform::foreground_app().transform([](const std::string& a) { return store::clean_app(a); });
    now = util::filter(std::move(now), [](const std::string& a) { return !a.empty(); });
    const bool settled = now.has_value() && now == front;
    front = now;
    const std::string mine = own_app();
    if (now && !same_ci(*now, mine)) {
        const std::optional<std::string> before = view.apps.empty() ? std::nullopt : std::optional(view.apps.front());
        note_app(view.apps, *now);
        if (view.dialog == ::view::Dialog::AppPick && before != now) {
            window::invalidate();
        }
    }
    const std::optional<std::string_view> seen = now ? std::optional<std::string_view>(*now) : std::nullopt;
    const std::optional<size_t> i = util::filter(auto_target(cfg, seen, mine), [&](size_t) { return settled; });
    if (!i) {
        return;
    }
    log_::log("auto profile %zu", *i);
    leave_layout();
    put_to_work(*i);
}

// Puts profile `i` to work without choosing it; the mouse gets its
// layout only if that differs from the one at work.
void Controller::put_to_work(size_t i) {
    const auto before = std::pair(cfg.buttons, cfg.macros);
    if (!cfg.work_on(i)) {
        return;
    }
    view.buttons = cfg.buttons;
    view.macros = cfg.macros;
    view.notice.clear();
    if (before != std::pair(cfg.buttons, cfg.macros)) {
        send_setting(::mouse::Command{::mouse::command::SetButtons{cfg.buttons, cfg.macros}});
    }
    sync_profiles();
    window::invalidate();
}

// Before the app ends: a profile put to work for an app gives way to
// the chosen one, so the mouse is not left with the app's layout.
void Controller::settle_profile() {
    const auto i = util::filter(chosen(cfg), [&](size_t k) { return k != cfg.profile && view.caps.buttons && cfg.auto_profiles; });
    if (i) {
        put_to_work(*i);
    }
}

// Turns the switching on or off; off, the chosen profile works again.
void Controller::toggle_auto() {
    cfg.auto_profiles = !cfg.auto_profiles && view.auto_known;
    std::optional<size_t> picked;
    for (size_t i : own(cfg)) {
        if (cfg.profiles[i].current) {
            picked = i;
            break;
        }
    }
    picked = util::filter(picked, [&](size_t i) { return i != cfg.profile; });
    if (picked && !cfg.auto_profiles) {
        leave_layout();
        cfg.set_active(*picked);
        layout_changed();
        return;
    }
    store::save_config(cfg);
    sync_profiles();
}

// A program picked from the recent ones for the working profile.
void Controller::pick_app(size_t i) {
    view.dialog = std::nullopt;
    if (i < view.apps.size()) {
        const std::string app = view.apps[i];
        assign_app(app);
    }
}

void Controller::assign_app(std::string_view app) {
    set_app(cfg, app);
    store::save_config(cfg);
    sync_profiles();
}

// Makes row `row` of the chosen mouse's profiles the active one and
// sends its layout to the mouse.
void Controller::switch_profile(size_t row) {
    const std::vector<size_t> mine = own(cfg);
    if (row >= mine.size()) {
        return;
    }
    const size_t i = mine[row];
    if (!view.caps.buttons || i == cfg.profile) {
        return;
    }
    leave_layout();
    if (cfg.activate(i)) {
        layout_changed();
    }
}

void Controller::add_profile(Seed seed) {
    leave_layout();
    if (add(cfg, seed)) {
        layout_changed();
    }
}

void Controller::delete_profile() {
    leave_layout();
    const std::string name = view.profile < view.profiles.size() ? view.profiles[view.profile].name : std::string();
    std::optional<Undo> undo = remove(cfg);
    if (!undo) {
        return;
    }
    layout_changed();
    show_toast(fill(tr(T::ToastProfileDeleted), {name}), std::move(undo));
}

// Ends what edits the working layout: a recording, an open picker, and
// an undo that belongs to this layout.
void Controller::leave_layout() {
    stop_recording();
    view.picker = std::nullopt;
    if (view.dialog == ::view::Dialog::AssignMacro) {
        view.dialog = std::nullopt;
    }
    drop_undo();
}

// Another layout is the working one: show it, send it, save it.
void Controller::layout_changed() {
    view.buttons = cfg.buttons;
    view.macros = cfg.macros;
    view.notice.clear();
    send_setting(::mouse::Command{::mouse::command::SetButtons{cfg.buttons, cfg.macros}});
    store::save_config(cfg);
    sync_profiles();
    window::invalidate();
}

// A key while a profile name is typed; `false` when none is. The
// field lives on the Profiles page only: anywhere else it is over.
bool Controller::rename_key(uint16_t vk, ::shell::Mods m) {
    if (view.page != ::view::Page::Profiles || modal()) {
        end_rename();
        return false;
    }
    std::string old = view.profile < view.profiles.size() ? view.profiles[view.profile].name : std::string();
    if (!view.rename) {
        return false;
    }
    std::string& text = *view.rename;
    switch (vk) {
    case VK_RETURN:
        end_rename();
        break;
    case VK_ESCAPE:
        view.rename = std::nullopt;
        break;
    case VK_BACK:
        // Nothing typed yet: Backspace edits the old name.
        if (text.empty()) {
            text = std::move(old);
        }
        pop_char(text);
        break;
    default: {
        const auto c = util::filter(typed(vk, m), [&](char) { return utf8::count(text) < PROFILE_NAME_MAX; });
        if (c) {
            text.push_back(*c);
        }
        break;
    }
    }
    return true;
}

// Stores the typed name; nothing typed keeps the old one. `true` if a
// name was being typed.
bool Controller::end_rename() {
    if (!view.rename) {
        return false;
    }
    const std::string text = std::move(*view.rename);
    view.rename = std::nullopt;
    std::string name = store::clean_name(text);
    if (name.empty()) {
        return true;
    }
    if (cfg.profile < cfg.profiles.size()) {
        cfg.profiles[cfg.profile].name = std::move(name);
    }
    store::save_config(cfg);
    sync_profiles();
    return true;
}

// Asks where to save, then writes the profiles there. The dialog opens
// after this event; its answer comes back through the controller.
void Controller::export_profiles(Scope scope) {
    if (std::exchange(asking_file, true)) {
        return;
    }
    auto [text, name] = export_(cfg, scope);
    const std::string_view title = tr(scope == Scope::All ? T::ProfileExportAll : T::ProfileExport);
    window::ask_file(::shell::FileAsk::Save, title, name, PROFILE_EXT,
                     [text = std::move(text)](std::optional<std::filesystem::path> path) {
                         post([path = std::move(path), text](Controller& c) { c.on_export(path, text); });
                     });
}

void Controller::on_export(std::optional<std::filesystem::path> path, std::string_view text) {
    asking_file = false;
    if (!path) {
        return;
    }
    const std::string note = store::write_export(*path, text) ? fill(tr(T::ToastExported), {file_name_of(*path)})
                                                              : std::string(tr(T::ToastExportFailed));
    show_toast(note, std::nullopt);
}

void Controller::import_profiles() {
    if (std::exchange(asking_file, true)) {
        return;
    }
    window::ask_file(::shell::FileAsk::Open, tr(T::ProfileImport), "", PROFILE_EXT,
                     [](std::optional<std::filesystem::path> path) {
                         post([path = std::move(path)](Controller& c) { c.on_import(path); });
                     });
}

// Adds the profiles of the picked file and says where they went.
void Controller::on_import(std::optional<std::filesystem::path> path) {
    asking_file = false;
    if (!path) {
        return;
    }
    std::vector<store::Profile> incoming =
        store::read_import(*path).transform([](const std::string& text) { return store::import_profiles(text); }).value_or(std::vector<store::Profile>{});
    leave_layout();
    const Imported got = merge(cfg, std::move(incoming), with_buttons);
    log_::log("profiles imported: Imported { here: %zu, elsewhere: %zu, same: %zu, skipped: %zu, layout: %s }", got.here,
              got.elsewhere, got.same, got.skipped, got.layout ? "true" : "false");
    if (got.layout) {
        // A restore put another layout to work: the mouse gets it.
        layout_changed();
    } else {
        store::save_config(cfg);
        sync_profiles();
    }
    show_toast(import_note(got), std::nullopt);
}

} // namespace app

#ifdef WHISKER_TESTS
#include "test.hpp"

namespace {

using namespace app::profiles;
using app::Undo;
using protocol::Action;
using protocol::DEFAULT_ACTIONS;
using store::AppConfig;
using store::Profile;
using store::PROFILE_MAX;
using store::PROFILE_NAME_MAX;

constexpr std::string_view LIONEL = "whiteshark/lionel";
constexpr std::string_view OTHER = "eternico/aet-ms480b";

// The two mice of the tests are known; any other is not.
std::optional<std::string> known(std::string_view id) {
    if (id == LIONEL || id == OTHER) {
        return std::string(id);
    }
    return std::nullopt;
}

// The default layout with Back and Forward swapped.
constexpr std::array<Action, protocol::BUTTON_COUNT> SWAPPED = {DEFAULT_ACTIONS[0], DEFAULT_ACTIONS[1], DEFAULT_ACTIONS[2],
                                                                DEFAULT_ACTIONS[4], DEFAULT_ACTIONS[3], DEFAULT_ACTIONS[5]};

// A config whose chosen mouse is `device`, with its first profile.
AppConfig on_mouse(std::string_view device) {
    AppConfig cfg{};
    cfg.device = std::string(device);
    cfg.use_device(device);
    return cfg;
}

Profile named(std::string_view name, std::string_view device) {
    Profile p{};
    p.name = std::string(name);
    p.device = std::string(device);
    return p;
}

std::string repeat(char c, size_t n) {
    return std::string(n, c);
}

} // namespace

TEST_CASE("a_new_profile_is_blank_and_active") {
    AppConfig cfg{};
    cfg.buttons[4] = Action{protocol::action::Disable{}};
    CHECK(add(cfg, Seed::Blank));
    CHECK((std::pair(cfg.profiles.size(), cfg.profile) == std::pair(size_t{2}, size_t{1})));
    CHECK(cfg.buttons == DEFAULT_ACTIONS);
    // The layout that was being edited stays with its profile.
    CHECK(cfg.profiles[0].buttons[4] == Action{protocol::action::Disable{}});
    CHECK_EQ(cfg.profiles[1].name, "Profile 1");
}

TEST_CASE("a_duplicate_copies_the_working_layout") {
    AppConfig cfg{};
    cfg.buttons[4] = Action{protocol::action::Disable{}};
    CHECK(add(cfg, Seed::Active));
    CHECK(cfg.buttons[4] == Action{protocol::action::Disable{}});
    CHECK_EQ(cfg.profiles[1].name, "Default 2");
    CHECK(cfg.activate(0));
    CHECK(add(cfg, Seed::Active));
    CHECK_EQ(cfg.profiles[2].name, "Default 3");
    CHECK(add(cfg, Seed::Blank));
    CHECK_EQ(cfg.profiles[3].name, "Profile 1");

    // A long name is cut so the number fits.
    cfg.profiles[3].name = repeat('A', PROFILE_NAME_MAX);
    CHECK(add(cfg, Seed::Active));
    CHECK_EQ(cfg.profiles[4].name, repeat('A', PROFILE_NAME_MAX - 2) + " 2");
}

TEST_CASE("the_list_is_full_at_its_limit") {
    AppConfig cfg{};
    while (add(cfg, Seed::Blank)) {
    }
    CHECK_EQ(cfg.profiles.size(), PROFILE_MAX);
}

TEST_CASE("delete_activates_the_neighbour_and_undo_puts_it_back") {
    AppConfig cfg{};
    CHECK(add(cfg, Seed::Blank));
    cfg.buttons[3] = Action{protocol::action::Disable{}};
    std::optional<Undo> undo = remove(cfg);
    auto* removed = undo ? std::get_if<app::undo::Profile>(&*undo) : nullptr;
    if (removed == nullptr) {
        CHECK(!"a second profile can be deleted");
        return;
    }
    const size_t at = removed->at;
    Profile gone = removed->profile;
    CHECK((std::tuple(cfg.profiles.size(), cfg.profile, at) == std::tuple(size_t{1}, size_t{0}, size_t{1})));
    CHECK(cfg.buttons == DEFAULT_ACTIONS);
    // Deleted with its last edit.
    CHECK(gone.buttons[3] == Action{protocol::action::Disable{}});

    restore(cfg, at, gone);
    CHECK((std::pair(cfg.profiles.size(), cfg.profile) == std::pair(size_t{2}, size_t{1})));
    CHECK(cfg.buttons[3] == Action{protocol::action::Disable{}});
}

TEST_CASE("the_last_profile_stays") {
    AppConfig cfg{};
    CHECK_EQ(remove(cfg), std::nullopt);
    CHECK_EQ(cfg.profiles.size(), size_t{1});
}

TEST_CASE("rows_count_what_a_profile_changes") {
    using protocol::Edge;
    using protocol::MacroEvent;
    AppConfig cfg{};
    cfg.buttons[4] = Action{protocol::action::Disable{}};
    cfg.macros[0] = {MacroEvent{.ev = protocol::Ev{protocol::ev::Key{0x04, Edge::Down}}, .delay_ms = 10}};
    CHECK(add(cfg, Seed::Blank));
    const auto [r, _] = rows(cfg);
    CHECK((std::pair(r[0].remapped, r[0].macros) == std::pair(size_t{1}, size_t{1})));
    CHECK((std::pair(r[1].remapped, r[1].macros) == std::pair(size_t{0}, size_t{0})));
    CHECK_EQ(r[0].name, "Default");
}

TEST_CASE("the_list_is_the_chosen_mouses_own") {
    AppConfig cfg = on_mouse(LIONEL);
    CHECK(add(cfg, Seed::Blank));
    cfg.device = std::string(OTHER);
    cfg.use_device(OTHER);
    CHECK(add(cfg, Seed::Blank));

    // Two of the Lionel, two of the other mouse: each sees its own.
    CHECK_EQ(cfg.profiles.size(), size_t{4});
    CHECK((own(cfg) == std::vector<size_t>{2, 3}));
    const auto [listed, active] = rows(cfg);
    CHECK((std::pair(listed.size(), active) == std::pair(size_t{2}, size_t{1})));
    // The new one is numbered among its mouse's names only.
    CHECK_EQ(cfg.profiles[3].name, "Profile 1");

    // Deleting leaves the other mouse's profiles alone.
    CHECK(remove(cfg).has_value());
    CHECK_EQ(cfg.profile, size_t{2});
    CHECK_EQ(cfg.profiles[cfg.profile].device, OTHER);
    // The mouse's last profile stays.
    CHECK_EQ(remove(cfg), std::nullopt);
    CHECK_EQ(cfg.profiles.size(), size_t{3});
}

TEST_CASE("export_takes_the_active_profile_or_all") {
    AppConfig cfg = on_mouse(LIONEL);
    CHECK(add(cfg, Seed::Blank));
    cfg.buttons[4] = Action{protocol::action::Disable{}};

    auto [text, name] = export_(cfg, Scope::Active);
    CHECK_EQ(name, "Profile 1.whisker");
    const auto one = store::import_profiles(text);
    CHECK_EQ(one.size(), size_t{1});
    // With the edit not yet kept.
    CHECK_EQ(one[0].device, LIONEL);
    CHECK(one[0].buttons[4] == Action{protocol::action::Disable{}});

    auto [all, all_name] = export_(cfg, Scope::All);
    CHECK_EQ(store::import_profiles(all).size(), size_t{2});
    CHECK_EQ(all_name, "whisker-profiles.whisker");
}

TEST_CASE("import_adds_profiles_to_their_mouse") {
    AppConfig cfg = on_mouse(LIONEL);
    cfg.profiles[0].name = "Work";
    // An own name; made for no mouse; for another mouse; for an unknown one.
    Profile work = named("Work", LIONEL);
    work.current = true;
    work.buttons = SWAPPED;
    const std::vector<Profile> file = {work, named("Free", ""), named("Desk", OTHER), named("Ghost", "nobody/none")};
    const Imported got = merge(cfg, file, known);
    CHECK((got == Imported{.here = 2, .elsewhere = 1, .skipped = 1}));
    std::vector<std::pair<std::string, std::string>> listed;
    for (const Profile& p : cfg.profiles) {
        listed.emplace_back(p.name, p.device);
    }
    const std::vector<std::pair<std::string, std::string>> want = {
        {"Work", std::string(LIONEL)}, {"Work 2", std::string(LIONEL)}, {"Free", std::string(LIONEL)}, {"Desk", std::string(OTHER)}};
    CHECK(listed == want);
    // A mouse in use keeps its active profile; one new here gets its first.
    CHECK_EQ(cfg.profile, size_t{0});
    std::vector<bool> current;
    for (const Profile& p : cfg.profiles) {
        current.push_back(p.current);
    }
    CHECK((current == std::vector<bool>{true, false, false, true}));

    // "Free" and "Desk" are there now; "Work" differs from both of that name.
    const Imported again = merge(cfg, file, known);
    CHECK((again == Imported{.here = 1, .same = 2, .skipped = 1}));
}

TEST_CASE("a_backup_is_restored_over_untouched_profiles") {
    // The backup: two profiles of the Lionel, the second active; one of another mouse.
    AppConfig old = on_mouse(LIONEL);
    old.buttons = SWAPPED;
    CHECK(add(old, Seed::Blank));
    old.profiles[1].name = "FPS";
    Profile desk = named("Desk", OTHER);
    desk.current = true;
    old.profiles.push_back(desk);
    const auto [text, _] = export_(old, Scope::All);

    // A new installation: the mouse has its untouched starting profile.
    AppConfig cfg = on_mouse(LIONEL);
    const Imported got = merge(cfg, store::import_profiles(text), known);
    CHECK((got == Imported{.here = 2, .elsewhere = 1, .layout = true}));
    // As it was, no leftover default.
    CHECK(cfg.profiles == old.profiles);
    CHECK_EQ(cfg.profile, size_t{1});
    CHECK(cfg.buttons == DEFAULT_ACTIONS);

    // The same file again adds nothing.
    const Imported again = merge(cfg, store::import_profiles(text), known);
    CHECK((again == Imported{.same = 3}));
    CHECK_EQ(cfg.profiles.size(), size_t{3});
}

TEST_CASE("import_stops_at_a_mouses_limit") {
    AppConfig cfg = on_mouse(LIONEL);
    cfg.profiles[0].name = "Mine";
    std::vector<Profile> many;
    for (size_t n = 0; n < PROFILE_MAX + 3; n++) {
        many.push_back(named("P" + std::to_string(n), LIONEL));
    }
    const Imported got = merge(cfg, many, known);
    CHECK((std::pair(got.here, got.skipped) == std::pair(PROFILE_MAX - 1, size_t{4})));
    CHECK_EQ(own(cfg).size(), PROFILE_MAX);
}

TEST_CASE("the_import_note_says_what_the_list_does_not_show") {
    CHECK_EQ(import_note(Imported{}), "No profiles to import in this file.");
    CHECK_EQ(import_note(Imported{.here = 2}), "Profiles imported: 2");
    const Imported mixed{.here = 0, .elsewhere = 5, .same = 1, .skipped = 2, .layout = false};
    CHECK_EQ(import_note(mixed), "Profiles imported: 0 · for other mice: 5 · already there: 1 · skipped: 2");
}

TEST_CASE("the_app_in_focus_picks_the_working_profile") {
    AppConfig cfg = on_mouse(LIONEL);
    CHECK(add(cfg, Seed::Blank));
    CHECK(cfg.activate(0));
    set_app(cfg, "Game.exe");
    CHECK(cfg.activate(1));
    CHECK(cfg.profiles[1].current);
    constexpr std::string_view OWN = "whisker.exe";

    // Off: nothing moves by itself.
    CHECK_EQ(auto_target(cfg, "game.exe", OWN), std::nullopt);
    cfg.auto_profiles = true;
    // The game comes to the front: its profile, whatever the letter case.
    CHECK_EQ(auto_target(cfg, "game.exe", OWN), std::optional<size_t>(0));
    CHECK(cfg.work_on(0));
    // At work already.
    CHECK_EQ(auto_target(cfg, "game.exe", OWN), std::nullopt);
    // Whisker in front, or an app that cannot be told: as it is, to edit it.
    CHECK_EQ(auto_target(cfg, "Whisker.exe", OWN), std::nullopt);
    CHECK_EQ(auto_target(cfg, std::nullopt, OWN), std::nullopt);
    // Any other app: back to the profile the user chose.
    CHECK_EQ(auto_target(cfg, "explorer.exe", OWN), std::optional<size_t>(1));
}

TEST_CASE("a_profile_with_an_app_is_never_the_chosen_one") {
    // The usual way: make a profile, give it the game.
    AppConfig cfg = on_mouse(LIONEL);
    cfg.auto_profiles = true;
    CHECK(add(cfg, Seed::Blank));
    // New and chosen, as any profile picked by hand.
    CHECK(cfg.profiles[1].current);
    set_app(cfg, "game.exe");
    CHECK((std::pair(cfg.profiles[0].current, cfg.profiles[1].current) == std::pair(true, false)));
    // Leaving the game leads back to the plain profile, not to this one.
    CHECK_EQ(auto_target(cfg, "explorer.exe", "whisker.exe"), std::optional<size_t>(0));

    // A copy of it does not take the game along.
    CHECK(add(cfg, Seed::Active));
    CHECK_EQ(cfg.profiles[1].app, "game.exe");
    CHECK_EQ(cfg.profiles[2].app, "");

    // An imported profile for the same game comes without it.
    Profile imp = named("Imp", LIONEL);
    imp.app = "GAME.EXE";
    CHECK_EQ(merge(cfg, {imp}, known).here, size_t{1});
    CHECK_EQ(cfg.profiles[3].app, "");
}

TEST_CASE("a_program_has_one_profile_of_a_mouse") {
    AppConfig cfg = on_mouse(LIONEL);
    CHECK(add(cfg, Seed::Blank));
    set_app(cfg, "game.exe");
    CHECK(cfg.activate(0));
    set_app(cfg, "GAME.exe");
    CHECK_EQ(cfg.profiles[0].app, "GAME.exe");
    CHECK_EQ(cfg.profiles[1].app, "");
    set_app(cfg, "");
    CHECK_EQ(cfg.profiles[0].app, "");
}

TEST_CASE("recent_apps_keep_the_last_seen_first") {
    std::vector<std::string> recent;
    for (std::string_view app : {"a.exe", "b.exe", "A.EXE"}) {
        note_app(recent, app);
    }
    CHECK((recent == std::vector<std::string>{"A.EXE", "b.exe"}));
    for (size_t n = 0; n < RECENT_APPS + 3; n++) {
        note_app(recent, std::to_string(n) + ".exe");
    }
    CHECK_EQ(recent.size(), RECENT_APPS);
}

TEST_CASE("a_name_is_typed_from_keys") {
    const shell::Mods plain{};
    const shell::Mods shift{.shift = true};
    const std::array<std::pair<uint16_t, shell::Mods>, 8> keys = {{
        {0x46, shift},
        {0x50, plain},
        {0x53, plain},
        {VK_SPACE, plain},
        {0x32, plain},
        {0x33, shift},
        {VK_MINUS, plain},
        {VK_MINUS, shift},
    }};
    std::string word;
    for (const auto& [vk, m] : keys) {
        if (const auto c = typed(vk, m)) {
            word.push_back(*c);
        }
    }
    CHECK_EQ(word, "Fps 23-");
    // Shortcuts and other keys type nothing.
    CHECK_EQ(typed(VK_A, shell::Mods{.ctrl = true}), std::nullopt);
    CHECK_EQ(typed(0x70, plain), std::nullopt);
}
#endif
