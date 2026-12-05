// Controller: the only place that connects the UI with the services.
//
//   platform window --Act--> Controller --> MouseService --> HidLink
//        ^                       |-------> Stats (input hook)
//        +-- view::draw(View) ---+-------> store / autostart / install
//
// Lives on the UI thread in a thread-local; other threads reach it with
// `window::post(.. with_ctrl(..))`.
#include "app.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <numbers>
#include <ranges>
#include <string>
#include <thread>
#include <type_traits>

#include "app/internal.hpp"
#include "app/report.hpp"
#include "app/watch.hpp"
#include "edition.hpp"
#include "feedback.hpp"
#include "keys.hpp"
#include "log.hpp"
#include "theme.hpp"
#include "util.hpp"
#include "whisker.hpp"

namespace app {

namespace {

namespace act = ::view::act;
namespace autostart = ::platform::autostart;
namespace hid = ::platform::hid;
namespace install = ::platform::install;
namespace window = ::platform::window;

using ::devices::Caps;
using ::devices::DpiUi;
using ::devices::Entry;
using ::devices::Family;
using ::devices::Link;
using ::devices::Match;
using ::devices::Model;
using ::devices::Support;
using ::devices::CAPS_NONE;
using ::drivers::Ability;
using ::drivers::Ident;
using ::drivers::Pick;
using ::hid_link::DeviceInfo;
using ::hid_link::HidDevice;
using ::i18n::fill;
using ::i18n::Lang;
using ::i18n::T;
using ::i18n::tr;
using ::mouse::Command;
using ::mouse::Event;
using ::mouse::MouseService;
using ::mouse::Probe;
using ::mouse::Target;
using ::platform::Access;
using ::protocol::Action;
using ::protocol::MacroEvent;
using ::protocol::PollingRate;
using ::protocol::Status;
using ::shell::Hooks;
using ::shell::KeyEvent;
using ::shell::Mods;
using ::shell::Phase;
using ::stats::Period;
using ::store::AppConfig;
using ::store::KnownMouse;
using ::tray::Level;
using ::tray::TrayAction;
using ::view::Act;
using ::view::Answer;
using ::view::Ask;
using ::view::Badge;
using ::view::Banner;
using ::view::BasicView;
using ::view::BrandRow;
using ::view::Charge;
using ::view::CheckView;
using ::view::DelayMode;
using ::view::Detect;
using ::view::DetectRow;
using ::view::DetectStep;
using ::view::DeviceView;
using ::view::Dialog;
using ::view::Focus;
using ::view::Found;
using ::view::Hit;
using ::view::Page;
using ::view::Pane;
using ::view::PickRow;
using ::view::Picker;
using ::view::ReportKind;
using ::view::ReportStep;
using ::view::ReportView;
using ::view::Sending;
using ::view::StageView;
using ::view::Toast;
using ::view::UpdateView;
using ::view::View;
using ::view::Web;
using updater::Trigger;
using updater::Updates;
using verify::Check;
using verify::Start;
using verify::Verify;
using Duration = std::chrono::nanoseconds;
// Rust `Option<&str>` for a stored device id.
using DeviceId = std::optional<std::string_view>;

constexpr size_t TIMER_REFRESH = 1;
constexpr size_t TIMER_SAVE = 2;
constexpr size_t TIMER_TOAST = 3;
constexpr size_t TIMER_FADE = 4;
constexpr size_t TIMER_PULSE = 5;
constexpr size_t TIMER_SCAN = 6;
constexpr size_t TIMER_UPDATE = 7;
// Subtle animations: only while the window is shown.
constexpr size_t TIMER_FX = 8;
// Five frames a second are plenty for a mark that breathes in 2.4 s.
constexpr uint32_t FX_TICK_MS = 200;
constexpr std::chrono::milliseconds STATUS_PULSE{2400};
// How often connected mice are listed to notice a new one.
constexpr uint32_t SCAN_MS = 4000;
// Longest wait at exit for the mouse to take back changed settings.
constexpr std::chrono::milliseconds FLUSH_LIMIT{2000};
constexpr uint32_t REFRESH_MS = 1000;
constexpr uint32_t SAVE_MS = 60'000;
// How long a toast (and its Undo) stays.
constexpr uint32_t TOAST_MS = 5000;
constexpr uint32_t FADE_TICK_MS = 50;
constexpr uint32_t PULSE_TICK_MS = 50;
// One breath of the recording dot.
constexpr std::chrono::milliseconds PULSE_PERIOD{1000};
// "Saved to mouse" stays solid, then fades out.
constexpr std::chrono::milliseconds SAVED_HOLD{1500};
constexpr std::chrono::milliseconds SAVED_FADE{1000};
constexpr uint64_t CHART_DAYS = 7;
// Most day labels under the battery chart.
constexpr uint64_t CHART_MAX_TICKS = 7;
constexpr std::string_view REPO_URL = "https://github.com/Emlynix/whisker";
constexpr std::string_view NEW_ISSUE_URL = "https://github.com/Emlynix/whisker/issues/new";
// Rust `u8::MAX`: full opacity.
constexpr uint8_t OPAQUE = 255;
// Thousands separator of `group`.
constexpr std::string_view NBSP = " ";

// Windows virtual-key codes the controller reacts to (Linux maps to them).
constexpr uint16_t VK_TAB = 0x09;
constexpr uint16_t VK_RETURN = 0x0D;
constexpr uint16_t VK_ESCAPE = 0x1B;
constexpr uint16_t VK_SPACE = 0x20;
constexpr uint16_t VK_LEFT = 0x25;
constexpr uint16_t VK_UP = 0x26;
constexpr uint16_t VK_RIGHT = 0x27;
constexpr uint16_t VK_DOWN = 0x28;
constexpr uint16_t VK_PRIOR = 0x21;
constexpr uint16_t VK_NEXT = 0x22;
constexpr uint16_t VK_1 = 0x31;
constexpr uint16_t VK_Z = 0x5A;
constexpr uint16_t VK_COMMA = 0xBC;

// Rust `thread_local! CTRL: RefCell<Option<Controller>>`. Never freed:
// at exit the process ends without dropping it (see main.cpp), so the
// mouse service's worker is not waited for.
thread_local Controller* CTRL = nullptr;
// Rust `RefCell` borrow flag: set while `with_ctrl` runs.
thread_local bool BORROWED = false;

struct Borrow {
    Borrow() {
        BORROWED = true;
    }
    ~Borrow() {
        BORROWED = false;
    }
    Borrow(const Borrow&) = delete;
    Borrow& operator=(const Borrow&) = delete;
};

// Runs `f` on the controller; skipped if it is busy (re-entrant message).
// Rust `Option<R>`; `bool` for `()`.
template <class F>
auto with_ctrl(F&& f) {
    using R = std::invoke_result_t<F&, Controller&>;
    using Out = std::conditional_t<std::is_void_v<R>, bool, std::optional<R>>;
    if (CTRL == nullptr || BORROWED) {
        return Out{};
    }
    const Borrow borrow;
    if constexpr (std::is_void_v<R>) {
        f(*CTRL);
        return true;
    } else {
        return Out{f(*CTRL)};
    }
}

// `cfg.device.as_deref()`.
DeviceId device_id(const AppConfig& cfg) {
    if (!cfg.device) {
        return std::nullopt;
    }
    return std::string_view(*cfg.device);
}

// `device.and_then(devices::by_id)`.
const Model* model_of(DeviceId device) {
    return device ? ::devices::by_id(*device) : nullptr;
}

// Rust `path.display().to_string()`.
std::string display(const std::filesystem::path& p) {
    const std::u8string s = p.u8string();
    return std::string(s.begin(), s.end());
}

// Rust `items.join(sep)`.
template <class R>
std::string join(const R& items, std::string_view sep) {
    std::string out;
    bool first = true;
    for (const auto& s : items) {
        if (!first) {
            out += sep;
        }
        out += s;
        first = false;
    }
    return out;
}

// Readings (about 2 s apart) a restore is re-sent for.
constexpr uint8_t RESTORE_TRIES = 10;

// Commands still needed to put `r` back, given a reading.
std::vector<Command> restore_cmds(const Restore& r, std::optional<uint32_t> dpi, std::optional<uint32_t> rate) {
    std::vector<Command> out;
    if (r.dpi && dpi && *r.dpi != *dpi) {
        out.push_back(::mouse::command::SetBasicDpi{*r.dpi});
    }
    if (r.rate && rate && *r.rate != *rate) {
        out.push_back(::mouse::command::SetBasicRate{*r.rate});
    }
    return out;
}

// Checks change settings through the mouse service, like the UI does.
// Rust `impl Knobs for MouseService`.
class MouseKnobs final : public verify::Knobs {
public:
    explicit MouseKnobs(const MouseService& m) : m_(m) {}

    void set_dpi(uint32_t dpi) override {
        m_.send(::mouse::command::SetBasicDpi{dpi});
    }

    void set_rate(uint32_t hz) override {
        m_.send(::mouse::command::SetBasicRate{hz});
    }

private:
    const MouseService& m_;
};

// What must be re-sent to the mouse after an undo.
enum class Resend {
    Buttons,
    Macros,
    // Another profile is the working one.
    Layout,
};

enum class Layout {
    Stored,
    Refused,
};

// ---- look and catalogue ---------------------------------------------------

std::optional<size_t> rate_position(PollingRate r) {
    const auto& all = ::protocol::polling_rate::ALL;
    const auto it = std::ranges::find(all, r);
    if (it == all.end()) {
        return std::nullopt;
    }
    return static_cast<size_t>(it - all.begin());
}

size_t rate_index(PollingRate r) {
    return rate_position(r).value_or(0);
}

// Debug builds in demo mode: sample programs for the "choose app" list.
std::vector<std::string> demo_apps() {
    if (!::platform::demo()) {
        return {};
    }
    return {"game.exe", "blender.exe", "firefox.exe"};
}

Caps caps_of(DeviceId device);

// Makes the chosen mouse's active profile the working one. Only a model
// with button settings has profiles; for any other the layout stays.
void bind_profiles(AppConfig& cfg) {
    if (!cfg.device || !caps_of(*cfg.device).buttons) {
        return;
    }
    const std::string device = *cfg.device;
    cfg.use_device(device);
}

// Applies the configured theme and language to the UI.
void apply_look(const AppConfig& cfg) {
    ::theme::apply(cfg.theme);
    ::i18n::set_lang(cfg.lang ? *cfg.lang : ::i18n::system_lang());
    const ::theme::Theme& t = ::theme::current();
    const ::platform::Shade shade = t.dark ? ::platform::Shade::Dark : ::platform::Shade::Light;
    window::set_title_colors(::platform::TitleColors{.bg = t.bg, .text = t.text, .border = t.border, .shade = shade});
}

// Pages to show for the configured mouse. Until one is chosen, show all.
Caps caps_of(DeviceId device) {
    if (!device) {
        return ::devices::default_model().caps;
    }
    const Model* m = ::devices::by_id(*device);
    return m != nullptr ? m->caps : CAPS_NONE;
}

// Where the chosen mouse has its buttons; the usual layout for an entry
// that is not one model.
::devices::Layout layout_of(DeviceId device) {
#ifndef NDEBUG
    // Debug builds: WHISKER_LAYOUT="left 4, top 2, sniper" draws any mouse.
    if (const char* text = std::getenv("WHISKER_LAYOUT")) {
        if (const std::optional<::devices::Layout> l = ::devices::parse_layout(text)) {
            return *l;
        }
    }
#endif
    const Model* model = device ? ::devices::by_id(*device) : &::devices::default_model();
    if (model == nullptr || !model->layout) {
        return ::devices::layout::GENERIC;
    }
    return *model->layout;
}

// Catalogue caps cut down to what the opened mouse reports: a
// Logitech M705 has no DPI or report rate to set, so no such pages.
// Stage mice (Lionel) describe themselves fully in the catalogue.
Caps narrow_caps(Caps caps, const Ability& ability) {
    if (caps.dpi != DpiUi::Single) {
        return caps;
    }
    const DpiUi dpi = ability.dpi || ability.stages ? caps.dpi : DpiUi::None;
    Caps out = caps;
    out.dpi = dpi;
    out.polling = caps.polling && !ability.rates.empty();
    return out;
}

// Tray tooltip percentage: "50" or "≈ 50".
std::string approx_pct(uint8_t pct, bool approx) {
    if (approx) {
        return "≈ " + std::to_string(pct);
    }
    return std::to_string(pct);
}

// Devices the driver may open for the configured mouse; any for "other".
Pick pick_for(DeviceId device, std::optional<std::pair<uint16_t, uint16_t>> usb) {
    const Model* m = model_of(device);
    return m != nullptr ? m->pick(usb) : Pick{};
}

// Driver for the configured mouse; until one is chosen, the Lionel driver.
Target target_of(DeviceId device) {
    if (!device) {
        return ::mouse::target::Lionel{};
    }
    const Model* m = ::devices::by_id(*device);
    if (m == nullptr) {
        return ::mouse::target::Nothing{};
    }
    return ::devices::family::target(m->family);
}

// Whether an event can come from the driver now in use. Events queued
// by the previous driver arrive after a switch and must not overwrite
// the new mouse's state.
bool belongs_to(const Event& ev, const Target& t) {
    namespace tg = ::mouse::target;
    const bool driver = std::holds_alternative<tg::Hidpp>(t) || std::holds_alternative<tg::Razer>(t) ||
                        std::holds_alternative<tg::Eternico>(t) || std::holds_alternative<tg::Sinowealth>(t) ||
                        std::holds_alternative<tg::SteelSeries>(t) || std::holds_alternative<tg::OemHid>(t) ||
                        std::holds_alternative<tg::Asus>(t) || std::holds_alternative<tg::Corsair>(t) ||
                        std::holds_alternative<tg::Roccat>(t);
    const bool lionel = std::holds_alternative<tg::Lionel>(t);
    return std::visit(util::overloaded{
                          [&](const ::mouse::event::Status&) { return lionel; },
                          [&](const ::mouse::event::Device&) { return lionel || driver; },
                          [&](const ::mouse::event::Ident&) { return driver; },
                          [&](const ::mouse::event::Basic&) { return driver || std::holds_alternative<tg::Bluetooth>(t); },
                          [&](const ::mouse::event::Offline&) { return !std::holds_alternative<tg::Nothing>(t); },
                          [&](const ::mouse::event::Absent&) { return !std::holds_alternative<tg::Nothing>(t); },
                          // Asked for by the report wizard, whatever the driver.
                          [](const ::mouse::event::Probe&) { return true; },
                      },
                      ev);
}

// Clears what the previous mouse reported; flags follow the new one's
// capabilities until it reports itself.
void forget_mouse(View& v, Caps caps) {
    v.basic = BasicView{};
    v.connected = false;
    v.access = Access::Granted;
    v.battery = 0;
    v.last_rate = std::nullopt;
    v.battery_approx = false;
    v.charge = Charge::Discharging;
    v.has_battery = caps.battery;
    v.link = tr(T::LinkSearching);
}

std::pair<std::string_view, Badge> support_badge(Support s) {
    switch (s) {
    case Support::Full:
        return {tr(T::BadgeFull), Badge::Good};
    case Support::Experimental:
        return {tr(T::BadgeExperimental), Badge::Warn};
    case Support::Partial:
        return {tr(T::BadgePartial), Badge::Partial};
    case Support::StatsOnly:
        return {tr(T::LegendStats), Badge::Muted};
    }
    util::unreachable();
}

// Statistics count the configured mouse only; "other mouse" counts all mice.
std::optional<uint16_t> stats_vendor(DeviceId device) {
    if (!device) {
        return ::devices::default_model().vid;
    }
    const Model* m = ::devices::by_id(*device);
    if (m == nullptr) {
        return std::nullopt;
    }
    return m->vid;
}

std::string device_name(DeviceId device) {
    if (const Model* m = model_of(device)) {
        return m->full_name();
    }
    if (device) {
        return std::string(tr(T::GenericMouse));
    }
    return ::devices::default_model().full_name();
}

// Name of an "other mouse": what it reports, else the generic name.
std::string other_name(const DeviceInfo* info) {
    if (info != nullptr && !info->product.empty()) {
        return info->product;
    }
    return std::string(tr(T::GenericMouse));
}

// "Other brand › Other mouse".
const Model& other_entry() {
    const Model* m = ::devices::entry(::store::GENERIC_DEVICE);
    return m != nullptr ? *m : ::devices::default_model();
}

// A connected mouse's catalogue entry and its display name. Unknown mice
// map to "other mouse" (statistics only).
std::pair<std::string, const Model*> detected(const DeviceInfo& d) {
    const auto unknown = [&] { return d.product.empty() ? std::string(tr(T::UnknownMouse)) : d.product; };
    const Match found = ::devices::match_device(d);
    if (const auto* k = std::get_if<::devices::match::Known>(&found)) {
        const Model* m = k->_0;
        // Auto entries name the product the vendor reports.
        if (m->entry == Entry::Auto && !d.product.empty()) {
            return {::devices::brand_of(*m).title() + " " + d.product, m};
        }
        return {m->full_name(), m};
    }
    if (const auto* g = std::get_if<::devices::match::Guess>(&found)) {
        return {unknown(), g->_0};
    }
    return {unknown(), &other_entry()};
}

// An auto-detect entry named by what the mouse reports, brand first:
// "Marathon Mouse/Performance Plus M705" -> "Logitech Marathon …".
std::string auto_name(const Model& m, std::string_view reported) {
    const std::string brand = ::devices::brand_of(m).title();
    // Rust `trim_start_matches`: every leading copy goes.
    while (!brand.empty() && reported.starts_with(brand)) {
        reported.remove_prefix(brand.size());
    }
    return brand + " " + std::string(util::trim(reported));
}

// (brand, model) list positions of a catalogue id (old ids too).
std::optional<std::pair<size_t, size_t>> locate(std::string_view id) {
    id = ::devices::migrate_id(id);
    const auto brands = ::devices::brands();
    for (size_t b = 0; b < brands.size(); b++) {
        const auto& models = brands[b].models;
        for (size_t k = 0; k < models.size(); k++) {
            if (models[k].id == id) {
                return std::pair{b, k};
            }
        }
    }
    return std::nullopt;
}

using Live = std::optional<std::pair<std::string, Support>>;

// Model rows of brand `b`; the mouse in use (`live`) shows the support
// its driver found.
std::vector<DetectRow> model_rows(size_t b, const Live& live) {
    const auto brands = ::devices::brands();
    if (b >= brands.size()) {
        return {};
    }
    std::vector<DetectRow> rows;
    for (const Model& m : brands[b].models) {
        const bool proven = live && live->first == m.id;
        const auto [badge, kind] = support_badge(proven ? live->second : m.support);
        std::vector<std::string> ids;
        for (const auto& [p, _] : m.pids) {
            ids.push_back(util::format("%04X", static_cast<unsigned>(p)));
        }
        const std::string pids = join(ids, "/");
        const std::string sub = m.vid == 0 ? std::string() : util::format("%04X:", static_cast<unsigned>(m.vid)) + (pids.empty() ? "*" : pids);
        rows.push_back(DetectRow{.title = m.title(), .sub = sub, .badge = std::string(badge), .kind = kind, .choice = m.id});
    }
    return rows;
}

// Scrolls both lists so their selection is visible.
void reveal(Detect& d) {
    const auto keep = [](size_t& top, size_t sel) {
        if (sel < top) {
            top = sel;
        } else if (sel >= top + ::view::LIST_ROWS) {
            top = sel + 1 - ::view::LIST_ROWS;
        }
    };
    keep(d.brand_top, d.brand);
    keep(d.model_top, d.model);
}

// The mouse in use as its driver named it, e.g. "Logitech Marathon
// Mouse/Performance Plus M705" / "Supported · in use · via receiver"
// instead of "Logitech USB Receiver". Unchanged until identified.
void identified(Found& f, const Model& m, const DeviceInfo& d, std::string_view reported) {
    if (m.entry != Entry::Auto || reported.empty()) {
        return;
    }
    const auto [badge, kind] = support_badge(::devices::support_of(m, reported));
    f.title = auto_name(m, reported);
    f.badge = std::string(badge);
    f.kind = kind;
    f.via = m.link_of(d.pid) == Link::Receiver ? std::optional<T>(T::ViaReceiver) : std::nullopt;
}

// The detect dialog for `mice`; preselects the current mouse, else the
// first detected one Whisker can drive, else the first brand. `reported`
// is the name the driver read from the mouse in use ("" if none).
Detect detect_state(std::span<const DeviceInfo> mice, DeviceId device, std::optional<std::pair<uint16_t, uint16_t>> usb,
                    std::string_view reported) {
    std::vector<BrandRow> brands;
    for (const ::devices::Brand& b : ::devices::brands()) {
        brands.push_back(BrandRow{.name = b.title(), .kind = support_badge(b.best()).second});
    }
    const DeviceId current = device.transform(::devices::migrate_id);
    Live live;
    if (const Model* m = model_of(current)) {
        live = std::pair{m->id, ::devices::support_of(*m, reported)};
    }
    std::vector<Found> found;
    for (const DeviceInfo& d : mice) {
        auto [title, m] = detected(d);
        const auto [brand, model] = locate(m->id).value_or(std::pair<size_t, size_t>{0, 0});
        const std::pair<uint16_t, uint16_t> usb_here{d.vid, d.pid};
        const bool is_current = current == std::string_view(m->id) && (!usb || *usb == usb_here);
        const auto [badge, kind] = support_badge(m->support);
        Found f{.title = std::move(title),
                .badge = std::string(badge),
                .kind = kind,
                .current = is_current,
                .via = std::nullopt,
                .brand = brand,
                .model = model,
                .usb = usb_here};
        if (is_current) {
            identified(f, *m, d, reported);
        }
        found.push_back(std::move(f));
    }

    const auto position = [&](auto pred) -> std::optional<size_t> {
        const auto it = std::ranges::find_if(found, pred);
        if (it == found.end()) {
            return std::nullopt;
        }
        return static_cast<size_t>(it - found.begin());
    };
    const std::optional<size_t> drivable = position([](const Found& f) { return f.kind != Badge::Muted; });
    std::optional<size_t> chip = position([](const Found& f) { return f.current; });
    if (!chip && !current) {
        chip = drivable ? drivable : !found.empty() ? std::optional<size_t>(0) : std::nullopt;
    }
    std::pair<size_t, size_t> at{0, 0};
    if (chip) {
        at = {found[*chip].brand, found[*chip].model};
    } else if (current) {
        at = locate(*current).value_or(std::pair<size_t, size_t>{0, 0});
    }
    // Step 1 lists the detected mice; with none, the catalogue right away.
    const DetectStep step = found.empty() ? DetectStep::List : DetectStep::Found;
    std::vector<DetectRow> models = model_rows(at.first, live);
    Detect d{.step = step,
             .found = std::move(found),
             .brands = std::move(brands),
             .models = std::move(models),
             .brand = at.first,
             .model = at.second,
             .live = std::move(live),
             .chip = chip,
             .kept = std::nullopt,
             .pane = Pane::Models,
             .brand_top = 0,
             .model_top = 0,
             .keys = false,
             .refetching = false};
    reveal(d);
    return d;
}

// The dialog while the first list of mice is still being read on its
// thread: no detected rows and nothing to pick.
Detect searching_state(DeviceId device) {
    Detect d = detect_state({}, device, std::nullopt, "");
    d.step = DetectStep::Searching;
    return d;
}

void pick_brand(Detect& d, size_t b) {
    if (b >= d.brands.size() || b == d.brand) {
        return;
    }
    d.brand = b;
    d.models = model_rows(b, d.live);
    d.model = 0;
    d.model_top = 0;
    d.chip = std::nullopt;
    reveal(d);
}

void pick_model(Detect& d, size_t k) {
    if (k >= d.models.size()) {
        return;
    }
    d.model = k;
    // Still the detected mouse only if the chip points at this model.
    if (d.chip && !(d.found[*d.chip].brand == d.brand && d.found[*d.chip].model == k)) {
        d.chip = std::nullopt;
    }
    reveal(d);
}

void pick_found(Detect& d, size_t i) {
    if (i >= d.found.size()) {
        return;
    }
    const size_t b = d.found[i].brand, k = d.found[i].model;
    if (b != d.brand) {
        d.brand = b;
        d.models = model_rows(b, d.live);
        d.model_top = 0;
    }
    d.model = k;
    d.chip = i;
    reveal(d);
}

// "My mouse isn't listed": step 2, remembering the step 1 pick.
void show_list(Detect& d) {
    d.step = DetectStep::List;
    d.kept = d.chip;
    d.keys = false;
}

// "Back" (or Esc) on step 2: step 1 as it was left. False when nothing
// was detected, so there is no step 1.
bool step_back(Detect& d) {
    if (d.step == DetectStep::Found || d.found.empty()) {
        return false;
    }
    d.step = DetectStep::Found;
    if (d.kept && !d.chip) {
        pick_found(d, *d.kept);
    }
    return true;
}

// Row of the detected mouse `usb` in a rebuilt dialog; none if unplugged.
std::optional<size_t> found_at(const Detect& d, std::pair<uint16_t, uint16_t> usb) {
    const auto it = std::ranges::find_if(d.found, [&](const Found& f) { return f.usb == usb; });
    if (it == d.found.end()) {
        return std::nullopt;
    }
    return static_cast<size_t>(it - d.found.begin());
}

// A scan found other mice while the dialog is open: its rows and
// preselection replace the old ones (`..` arguments as in `detect_state`),
// but the step, the pane, the scroll and the mouse picked stay as they
// were. A dialog that had shown no mouse yet – still looking for mice, or
// opened with none found – becomes the fresh one.
//
//   old rows  ->  new rows      step 1: pick (by VID:PID) -> same row
//                               step 2: brand, model, tops, pane -> kept
void merge_detect(Detect& d, std::span<const DeviceInfo> mice, DeviceId device, std::optional<std::pair<uint16_t, uint16_t>> usb,
                  std::string_view reported) {
    const auto usb_of = [&](std::optional<size_t> row) -> std::optional<std::pair<uint16_t, uint16_t>> {
        if (!row || *row >= d.found.size()) {
            return std::nullopt;
        }
        return d.found[*row].usb;
    };
    const auto pick = usb_of(d.chip);
    const auto keep = usb_of(d.kept);
    const DetectStep old_step = d.step;
    const Pane pane = d.pane;
    const size_t brand = d.brand, model = d.model, brand_top = d.brand_top, model_top = d.model_top;
    const bool shown = !d.found.empty();
    d = detect_state(mice, device, usb, reported);
    // Nothing shown yet: the dialog was still looking for mice or opened
    // with none found, so it has nothing of its own to keep.
    if (!shown) {
        return;
    }
    const std::optional<size_t> fresh = d.chip;
    const std::optional<size_t> chip = pick.and_then([&](auto u) { return found_at(d, u); });
    const std::optional<size_t> kept = keep.and_then([&](auto u) { return found_at(d, u); });
    d.chip = chip;
    d.kept = kept;
    d.pane = pane;
    if (old_step == DetectStep::Found) {
        // Step 1: the model list follows the mouse picked; a pick whose
        // mouse is gone falls back to what a dialog opened now preselects.
        if (const std::optional<size_t> i = d.chip ? d.chip : fresh) {
            pick_found(d, *i);
        }
        return;
    }
    // Step 2: their browsing of the catalogue, its lists still scrolled to
    // the same rows, over the new detected mice.
    d.step = DetectStep::List;
    d.brand = std::min(brand, util::saturating_sub(d.brands.size(), size_t{1}));
    d.models = model_rows(d.brand, d.live);
    d.model = std::min(model, util::saturating_sub(d.models.size(), size_t{1}));
    d.brand_top = std::min(brand_top, util::saturating_sub(d.brands.size(), size_t{1}));
    d.model_top = std::min(model_top, util::saturating_sub(d.models.size(), size_t{1}));
    reveal(d);
}

// Arrow keys in the dialog; nothing to move while the mice are still being
// listed. Step 1: Up/Down move among the detected mice. Step 2: Up/Down move
// in the list, Left/Right (and Tab) switch lists.
bool detect_key(Detect& d, uint16_t vk) {
    if (d.step == DetectStep::Searching) {
        return false;
    }
    const auto step = [](size_t i, size_t n, bool down) { return down ? std::min(i + 1, util::saturating_sub(n, size_t{1})) : util::saturating_sub(i, size_t{1}); };
    const bool down = vk == VK_DOWN;
    if (d.step == DetectStep::Found) {
        if (vk != VK_UP && vk != VK_DOWN) {
            return false;
        }
        // Nothing picked yet: either key picks the first.
        const size_t i = d.chip ? step(*d.chip, d.found.size(), down) : 0;
        pick_found(d, i);
        return true;
    }
    d.keys = true;
    const bool vertical = vk == VK_UP || vk == VK_DOWN;
    if (vertical && d.pane == Pane::Brands) {
        pick_brand(d, step(d.brand, d.brands.size(), down));
    } else if (vertical && d.pane == Pane::Models) {
        pick_model(d, step(d.model, d.models.size(), down));
    } else if (vk == VK_LEFT) {
        d.pane = Pane::Brands;
    } else if (vk == VK_RIGHT) {
        d.pane = Pane::Models;
    } else if (vk == VK_TAB && d.pane == Pane::Brands) {
        d.pane = Pane::Models;
    } else if (vk == VK_TAB && d.pane == Pane::Models) {
        d.pane = Pane::Brands;
    } else {
        return false;
    }
    return true;
}

// Mouse wheel over a list: scrolls it (`notches` > 0 = up).
void detect_wheel(Detect& d, Pane pane, int32_t notches) {
    size_t& top = pane == Pane::Brands ? d.brand_top : d.model_top;
    const size_t count = pane == Pane::Brands ? d.brands.size() : d.models.size();
    const auto max = static_cast<int32_t>(util::saturating_sub(count, ::view::LIST_ROWS));
    top = static_cast<size_t>(std::clamp(static_cast<int32_t>(top) - notches, 0, max));
}

using Choice = std::pair<std::string, std::optional<std::pair<uint16_t, uint16_t>>>;

// Model id and detected USB ids "Use" stores; none while the mice are still
// being listed, nor on step 1 before a pick.
std::optional<Choice> detect_choice(const Detect& d) {
    if (d.step == DetectStep::Searching) {
        return std::nullopt;
    }
    if (d.step == DetectStep::Found && !d.chip) {
        return std::nullopt;
    }
    if (d.model >= d.models.size()) {
        return std::nullopt;
    }
    std::optional<std::pair<uint16_t, uint16_t>> usb;
    if (d.chip && *d.chip < d.found.size()) {
        usb = d.found[*d.chip].usb;
    }
    return Choice{d.models[d.model].choice, usb};
}

// Identity for "Not now": VID:PID, plus the serial when the mouse has
// one (kept to letters and digits, the config is comma-separated).
std::string mouse_key(const DeviceInfo& d) {
    const std::string id = util::format("%04X:%04X", static_cast<unsigned>(d.vid), static_cast<unsigned>(d.pid));
    std::string serial;
    for (const char c : d.serial) {
        const bool alnum = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
        if (alnum) {
            serial.push_back(c);
        }
    }
    if (serial.empty()) {
        return id;
    }
    return id + ":" + serial;
}

bool contains(std::span<const std::string> list, std::string_view s) {
    return std::ranges::find(list, s) != list.end();
}

// A mouse worth offering: connected since the last scan (`seen`), in the
// catalogue with settings support (not statistics only), not the current
// model and not dismissed. Unknown mice never are; until a mouse is
// chosen, the first-run dialog asks anyway.
const DeviceInfo* new_mouse(std::span<const DeviceInfo> mice, std::span<const std::string> seen, DeviceId device,
                            std::span<const std::string> ignored) {
    if (!device) {
        return nullptr;
    }
    const std::string_view current = ::devices::migrate_id(*device);
    // The chosen model's own shared receiver (Bolt for an MX Master) is no news.
    const auto paired = [&](const DeviceInfo& d) {
        const Model* c = ::devices::by_id(current);
        return c != nullptr && c->on_receiver(d);
    };
    for (const DeviceInfo& d : mice) {
        const std::string key = mouse_key(d);
        const Match found = ::devices::match_device(d);
        const auto* k = std::get_if<::devices::match::Known>(&found);
        if (k == nullptr) {
            continue;
        }
        const Model& m = *k->_0;
        if (m.support != Support::StatsOnly && m.id != current && !paired(d) && !contains(seen, key) && !contains(ignored, key)) {
            return &d;
        }
    }
    return nullptr;
}

// `"046D:C52B"`, as `mouse_key` starts.
std::string usb_id(std::pair<uint16_t, uint16_t> usb) {
    return util::format("%04X:%04X", static_cast<unsigned>(usb.first), static_cast<unsigned>(usb.second));
}

// Whether the chosen mouse is among the connected ones. A choice made
// from the lists has no USB ids: any product of its model counts; "other
// mouse" without ids cannot be told, so it counts as connected.
bool chosen_connected(std::span<const DeviceInfo> mice, std::string_view device, std::optional<std::pair<uint16_t, uint16_t>> usb) {
    if (usb) {
        return std::ranges::any_of(mice, [&](const DeviceInfo& d) { return std::pair{d.vid, d.pid} == *usb; });
    }
    if (device == ::store::GENERIC_DEVICE) {
        return true;
    }
    const std::string_view id = ::devices::migrate_id(device);
    return std::ranges::any_of(mice, [&](const DeviceInfo& d) {
        const Match found = ::devices::match_device(d);
        const auto* k = std::get_if<::devices::match::Known>(&found);
        return k != nullptr && k->_0->id == id;
    });
}

// The remembered mouse to switch to by itself, if any:
//
//   a remembered mouse was connected since the last scan   -> that one
//   the chosen mouse is gone and a remembered one is there -> the last used
//
// `seen` are the keys of the last scan; `None` at start, when nothing is
// news. Never the chosen mouse itself, and nothing before the first choice.
const KnownMouse* remembered(std::span<const DeviceInfo> mice, std::optional<std::span<const std::string>> seen, const AppConfig& cfg) {
    if (!cfg.device) {
        return nullptr;
    }
    const std::string_view device = *cfg.device;
    const auto chosen = [&](const KnownMouse& k) { return k.device == device && std::optional(k.usb) == cfg.device_usb; };
    const auto connected = [&](const KnownMouse& k) {
        return std::ranges::any_of(mice, [&](const DeviceInfo& d) { return std::pair{d.vid, d.pid} == k.usb; });
    };
    std::vector<const KnownMouse*> ready;
    for (const KnownMouse& k : cfg.known_mice) {
        if (!chosen(k) && connected(k)) {
            ready.push_back(&k);
        }
    }

    const auto fresh = [&](const KnownMouse* k) {
        if (!seen) {
            return false;
        }
        const std::string id = usb_id(k->usb);
        return std::ranges::none_of(*seen, [&](const std::string& key) { return key.starts_with(id); });
    };
    if (const auto it = std::ranges::find_if(ready, fresh); it != ready.end()) {
        return *it;
    }
    if (chosen_connected(mice, device, cfg.device_usb)) {
        return nullptr;
    }
    return ready.empty() ? nullptr : ready.front();
}

// The banner for a catalogue mouse ("Brand Model"); `None` for any other.
std::optional<Banner> banner_of(const DeviceInfo& d) {
    const Match found = ::devices::match_device(d);
    const auto* k = std::get_if<::devices::match::Known>(&found);
    if (k == nullptr) {
        return std::nullopt;
    }
    const auto [badge, kind] = support_badge(k->_0->support);
    return Banner{.name = detected(d).first, .badge = std::string(badge), .kind = kind};
}

// Device id "Switch" stores: what the detect dialog would.
std::string offer_choice(const DeviceInfo& d) {
    return detected(d).second->id;
}

// Remembers a "Not now" for this mouse: it is not switched to either.
void ignore_mouse(AppConfig& cfg, const DeviceInfo& d) {
    std::erase_if(cfg.known_mice, [&](const KnownMouse& k) { return k.usb == std::pair{d.vid, d.pid}; });
    std::string key = mouse_key(d);
    if (!contains(cfg.ignored_mice, key)) {
        cfg.ignored_mice.push_back(std::move(key));
    }
}

// Device to store when the dialog is cancelled. The first-run question
// settles on "other mouse" so it isn't asked again until "Change mouse";
// later the current choice stays (`None`). A dialog that was still looking
// for mice has asked nothing, so it leaves the question to its answer.
std::optional<std::string_view> cancel_choice(DetectStep step, DeviceId device) {
    if (step == DetectStep::Searching || device) {
        return std::nullopt;
    }
    return ::store::GENERIC_DEVICE;
}

// Default layout; the old one for Undo, `None` if nothing changed.
std::optional<Undo> reset_layout(AppConfig& cfg) {
    if (cfg.buttons == ::protocol::DEFAULT_ACTIONS) {
        return std::nullopt;
    }
    const auto before = std::exchange(cfg.buttons, ::protocol::DEFAULT_ACTIONS);
    return undo::Buttons{before};
}

// Empties macro `i`; its steps for Undo, `None` if it was empty.
std::optional<Undo> clear_macro(AppConfig& cfg, size_t i) {
    if (i >= cfg.macros.size() || cfg.macros[i].empty()) {
        return std::nullopt;
    }
    return undo::Macro{i, std::exchange(cfg.macros[i], {})};
}

// Puts back what an undo captured.
Resend apply_undo(AppConfig& cfg, Undo u) {
    if (auto* b = std::get_if<undo::Buttons>(&u)) {
        cfg.buttons = b->buttons;
        return Resend::Buttons;
    }
    if (auto* m = std::get_if<undo::Macro>(&u)) {
        if (m->index < cfg.macros.size()) {
            cfg.macros[m->index] = std::move(m->events);
        }
        return Resend::Macros;
    }
    auto& p = util::must(std::get_if<undo::Profile>(&u));
    profiles::restore(cfg, p.at, std::move(p.profile));
    return Resend::Layout;
}

// Whether a dialog or picker covers the page.
enum class Cover {
    Modal,
    Free,
};

// Stores a button layout; refused if no button would stay a left click.
// A pending undo is stale after any other edit, so it is dropped.
Layout store_layout(AppConfig& cfg, std::optional<Undo>& undo, const std::array<Action, ::protocol::BUTTON_COUNT>& buttons) {
    if (std::ranges::find(buttons, Action{::protocol::action::Mouse{::protocol::MB_LEFT}}) == buttons.end()) {
        return Layout::Refused;
    }
    undo = std::nullopt;
    cfg.buttons = buttons;
    return Layout::Stored;
}

// Another mouse is chosen: an undo for the previous one must not reach it.
// One picked among the connected mice (`usb`) is remembered for the
// automatic switch, and a former "Not now" for it is over.
void switch_device(AppConfig& cfg, std::optional<Undo>& undo, std::string choice, std::optional<std::pair<uint16_t, uint16_t>> usb) {
    undo = std::nullopt;
    if (usb) {
        cfg.remember_mouse(choice, *usb);
        const std::string id = usb_id(*usb);
        std::erase_if(cfg.ignored_mice, [&](const std::string& key) { return key.starts_with(id); });
    }
    cfg.device = std::move(choice);
    cfg.device_usb = usb;
}

// Ctrl+Z: puts back the pending undo; waits while a dialog is open.
std::optional<Resend> ctrl_z(AppConfig& cfg, std::optional<Undo>& undo, Cover cover) {
    if (cover == Cover::Modal || !undo) {
        return std::nullopt;
    }
    Undo u = std::move(*undo);
    undo = std::nullopt;
    return apply_undo(cfg, std::move(u));
}

// What a pressed key does, given the focus and the acts of the last frame.
namespace key {
struct Close {
    bool operator==(const Close&) const = default;
};
struct Focus {
    Step step;
    bool operator==(const Focus&) const = default;
};
// Activate this element.
struct Press {
    Act act;
    bool operator==(const Press&) const = default;
};
// Enter with nothing focused: the dialog's default button.
struct Default {
    bool operator==(const Default&) const = default;
};
struct Nudge {
    Step step;
    bool operator==(const Nudge&) const = default;
};
struct Undo {
    bool operator==(const Undo&) const = default;
};
struct Page {
    ::view::Page page;
    bool operator==(const Page&) const = default;
};
struct Ignore {
    bool operator==(const Ignore&) const = default;
};
} // namespace key

using Key = std::variant<key::Close, key::Focus, key::Press, key::Default, key::Nudge, key::Undo, key::Page, key::Ignore>;

// Ctrl is the shortcut modifier.
bool command_key(Mods m) {
    return m.ctrl;
}

// Ctrl+1..7 opens the nth page of the sidebar, Ctrl+, Settings.
std::optional<Page> page_shortcut(uint16_t vk, Mods m, const Caps& caps) {
    if (!command_key(m)) {
        return std::nullopt;
    }
    if (vk == VK_COMMA) {
        return Page::General;
    }
    if (vk < VK_1) {
        return std::nullopt;
    }
    const size_t n = vk - VK_1;
    const std::vector<Page> pages = ::view::nav_pages(caps);
    if (n >= pages.size()) {
        return std::nullopt;
    }
    return pages[n];
}

// The focused act if it is still among `acts`.
std::optional<Act> focused(std::optional<Focus> focus, std::span<const Act> acts) {
    if (!focus) {
        return std::nullopt;
    }
    return focus->locate(acts).transform([&](size_t i) { return acts[i]; });
}

Key key_action(uint16_t vk, Mods m, std::optional<Focus> focus, std::span<const Act> acts, const Caps& caps, Cover cover) {
    // A focus left over from another page or dialog is no focus.
    const std::optional<Act> f = focused(focus, acts);
    switch (vk) {
    case VK_ESCAPE:
        return key::Close{};
    case VK_TAB:
        return key::Focus{m.shift ? Step::Prev : Step::Next};
    case VK_RETURN:
    case VK_SPACE:
        // Sliders move with the arrow keys instead.
        if (f && (std::holds_alternative<act::Slider>(*f) || std::holds_alternative<act::BasicDpi>(*f))) {
            return key::Ignore{};
        }
        if (f) {
            return key::Press{*f};
        }
        if (vk == VK_RETURN) {
            return key::Default{};
        }
        return key::Ignore{};
    case VK_LEFT:
        return key::Nudge{Step::Prev};
    case VK_RIGHT:
        return key::Nudge{Step::Next};
    default:
        break;
    }
    if (vk == VK_Z && command_key(m)) {
        return key::Undo{};
    }
    const std::optional<Page> p = page_shortcut(vk, m, caps);
    if (p && cover == Cover::Free) {
        return key::Page{*p};
    }
    return key::Ignore{};
}

// Mouse tab rows from the catalogue, USB identity and status, in the
// current language.
DeviceView device_rows(const MouseFacts& f) {
    const Model* model = f.model;
    const DeviceInfo* info = f.info ? &*f.info : nullptr;
    std::vector<std::pair<T, std::string>> rows;
    std::string status;
    // The mouse's own firmware, for the Overview line.
    std::string firmware;

    std::string name = model == nullptr ? other_name(info) : f.name;
    rows.emplace_back(T::DevModel, std::move(name));
    // What the mouse calls itself decides verified auto-detected models.
    const std::string_view reported = f.ident ? std::string_view(f.ident->name) : std::string_view();
    std::optional<Support> support;
    if (model != nullptr) {
        support = ::devices::support_of(*model, reported);
        rows.emplace_back(T::DevSupport, std::string(support_badge(support.value_or(model->support)).first));
        std::string link;
        if (const auto l = info != nullptr ? model->link_of(info->pid) : std::nullopt) {
            link = std::string(*l == Link::Receiver ? tr(T::LinkReceiver) : tr(T::LinkCable));
        }
        rows.emplace_back(T::DevConnection, std::move(link));
    }
    const Ident* ident = f.ident && model != nullptr && ::devices::family::has_driver(model->family) ? &*f.ident : nullptr;
    if (info != nullptr && info->bt_address) {
        // AA:BB:CC:DD:EE:FF
        const std::string& addr = *info->bt_address;
        std::vector<std::string> pretty;
        for (size_t k = 0; k < addr.size(); k += 2) {
            pretty.push_back(addr.substr(k, 2));
        }
        rows.emplace_back(T::DevConnection, "Bluetooth LE · " + join(pretty, ":"));
    }
    if (info != nullptr) {
        const DeviceInfo& i = *info;
        rows.emplace_back(T::DevUsbId, util::format("%04X:%04X", static_cast<unsigned>(i.vid), static_cast<unsigned>(i.pid)));
        rows.emplace_back(T::DevManufacturer, i.manufacturer);
        rows.emplace_back(T::DevProduct, i.product);
        std::optional<std::string> own;
        if (ident != nullptr && !ident->firmware.empty()) {
            own = ident->firmware;
        }
        // Behind a receiver, bcdDevice is the receiver's version, not the mouse's.
        const bool receiver = model != nullptr && model->link_of(i.pid) == Link::Receiver;
        const std::string usb_fw = ::devices::bcd_version(i.version);
        const bool mouses = own.has_value() || !receiver;
        const std::string fw = own ? *own : receiver ? fill(tr(T::ReceiverFw), {usb_fw}) : usb_fw;
        if (mouses) {
            firmware = fw;
        }
        rows.emplace_back(T::DevFirmware, fw);
        const std::string serial = ident != nullptr && !ident->serial.empty() ? ident->serial : i.serial;
        rows.emplace_back(T::DevSerial, serial);
    }
    if (ident != nullptr) {
        rows.emplace_back(T::DevProtocol, ident->protocol);
    }
    if (f.status && model != nullptr) {
        const Status& s = *f.status;
        const auto known = ::devices::sensor_name(s.sensor);
        const std::string sensor = known ? std::string(*known) : util::format("0x%02X", static_cast<unsigned>(s.sensor));
        rows.emplace_back(T::DevSensor, sensor);
        rows.emplace_back(T::DevProtocol, "Telink · M022");
        // Payload bytes of the status reply, for bug reports (Diagnostics).
        constexpr size_t RAW_FROM = 5, RAW_TO = 24;
        std::vector<std::string> raw;
        for (size_t k = RAW_FROM; k < RAW_TO; k++) {
            raw.push_back(util::format("%02X", static_cast<unsigned>(s.raw[k])));
        }
        status = join(raw, " ");
    }

    // Only driver-based or Bluetooth mice have a connection state to report.
    const bool driven = (model != nullptr && model->family != Family::NoDriver) || (info != nullptr && info->bt_address);
    const bool offline = driven && !f.connected && info != nullptr;
    const bool experimental = support == Support::Experimental;
    return DeviceView{.rows = std::move(rows), .firmware = firmware, .status = status, .offline = offline, .experimental = experimental};
}

// Rebuilds the view texts made from translations after a language switch.
void relabel(View& v, T link, const MouseFacts& facts) {
    v.link = tr(link);
    v.device = device_rows(facts);
}

// Empty wizard view at `step`.
ReportView report_view(ReportStep step) {
    return ReportView{
        .kind = ReportKind::Mouse,
        .step = step,
        .rows = {},
        .sel = 0,
        .lines = {},
        .top = 0,
        .note = {},
        .note_bad = false,
        .sending = Sending::Ready,
        .sent = std::nullopt,
        .can_check = false,
        .check = std::nullopt,
    };
}

// "Acme Glide" · "1234:5678 · USB · current".
PickRow pick_row(const HidDevice& d, std::optional<std::pair<uint16_t, uint16_t>> current) {
    const std::string_view link = d.collections.empty() ? std::string_view() : report::transport(d.collections.front().second.transport);
    std::string sub = report::usb_id(d.info) + " · " + std::string(link);
    if (current == std::pair<uint16_t, uint16_t>{d.info.vid, d.info.pid}) {
        sub = sub + " · " + std::string(tr(T::CurrentTag));
    }
    return PickRow{.title = report::product(d.info), .sub = sub};
}

// Drivers that may know a vendor id, catalogue order, each once.
std::vector<Target> probe_targets(uint16_t vid) {
    std::vector<Target> out;
    for (const Family f : ::devices::families_for(vid)) {
        if (f != Family::NoDriver) {
            out.push_back(::devices::family::target(f));
        }
    }
    return out;
}

// Moves the report text by `lines`, within the text.
void scroll_report(ReportView& r, int32_t lines) {
    const auto max = static_cast<int32_t>(util::saturating_sub(r.lines.size(), ::view::REPORT_ROWS));
    r.top = static_cast<size_t>(std::clamp(static_cast<int32_t>(r.top) + lines, 0, std::max(max, 0)));
}

// Wheel over the wizard: the pick list moves the selection, the
// report scrolls three lines a notch.
void report_wheel(ReportView& r, int32_t notches) {
    constexpr int32_t LINES_PER_NOTCH = 3;
    if (r.step == ReportStep::Pick) {
        const auto last = static_cast<int32_t>(util::saturating_sub(r.rows.size(), size_t{1}));
        r.sel = static_cast<size_t>(std::clamp(static_cast<int32_t>(r.sel) - notches, 0, std::max(last, 0)));
        return;
    }
    scroll_report(r, -notches * LINES_PER_NOTCH);
}

// Up / Down pick a mouse; on the report they scroll, Page Up / Down by a page.
bool report_key(ReportView& r, uint16_t vk) {
    const auto page = static_cast<int32_t>(::view::REPORT_ROWS);
    const bool pick = r.step == ReportStep::Pick, result = r.step == ReportStep::Result;
    if (pick && vk == VK_UP) {
        r.sel = util::saturating_sub(r.sel, size_t{1});
    } else if (pick && vk == VK_DOWN) {
        r.sel = std::min(r.sel + 1, util::saturating_sub(r.rows.size(), size_t{1}));
    } else if (result && vk == VK_UP) {
        scroll_report(r, -1);
    } else if (result && vk == VK_DOWN) {
        scroll_report(r, 1);
    } else if (result && vk == VK_PRIOR) {
        scroll_report(r, -page);
    } else if (result && vk == VK_NEXT) {
        scroll_report(r, page);
    } else {
        return false;
    }
    return true;
}

// Title, question, live value and answers of the open check.
CheckView check_view(const Verify& v, Check c, std::optional<uint32_t> measured) {
    const auto [n, total] = v.position();
    const Start& s = v.start();
    std::string_view name;
    std::string question, value;
    Ask ask = Ask::YesNo;
    switch (c) {
    case Check::Dpi:
        question = fill(tr(T::CheckDpi), {std::to_string(v.test_dpi()), std::to_string(s.dpi.value_or(0))});
        name = "DPI";
        break;
    case Check::Rate:
        value = measured ? fill(tr(T::MeasuredValue), {std::to_string(*measured) + " Hz"}) : std::string(tr(T::Measuring));
        question = fill(tr(T::CheckRate), {std::to_string(v.test_rate())});
        name = "Hz";
        ask = Ask::Measure;
        break;
    case Check::Battery:
        question = fill(tr(T::CheckBattery), {std::to_string(s.battery.value_or(0))});
        name = tr(T::Battery);
        break;
    }
    const std::string title = fill(tr(T::CheckOf), {std::to_string(n), std::to_string(total), name});
    return CheckView{.title = title, .question = question, .value = value, .ask = ask};
}

// "Bluetooth LE · B6:6B:18:D7:1E:00" -> "Bluetooth LE · XX:XX:XX:XX:1E:00";
// other values unchanged.
std::string mask_address(std::string_view value) {
    constexpr size_t PARTS = 6;
    constexpr size_t KEEP = 2;
    const size_t space = value.rfind(' ');
    const std::string_view head = space == std::string_view::npos ? std::string_view() : value.substr(0, space);
    const std::string_view addr = space == std::string_view::npos ? value : value.substr(space + 1);
    const std::vector<std::string_view> parts = util::split(addr, ':');
    const auto hex = [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); };
    const bool is_mac = parts.size() == PARTS && std::ranges::all_of(parts, [&](std::string_view p) { return p.size() == 2 && std::ranges::all_of(p, hex); });
    if (!is_mac) {
        return std::string(value);
    }
    std::vector<std::string_view> masked;
    for (size_t i = 0; i < PARTS; i++) {
        masked.push_back(i < PARTS - KEEP ? std::string_view("XX") : parts[i]);
    }
    const std::string_view sep = head.empty() ? "" : " ";
    return std::string(head) + std::string(sep) + join(masked, ":");
}

// Text for "Copy for support": version, OS, the Mouse tab's rows and
// the raw status. Pasted into public issues, so the serial number is
// left out and a Bluetooth address keeps only its last two bytes. The
// caller builds it in English (`i18n::with_lang`).
std::string support_text(std::span<const std::pair<T, std::string>> rows, std::string_view status, std::string_view os) {
    std::vector<std::string> lines = {std::string(APP_NAME) + " " + WHISKER_VERSION, "OS: " + std::string(os)};
    for (const auto& [k, v] : rows) {
        if (k == T::DevSerial) {
            continue;
        }
        const std::string shown = v.empty() ? std::string(tr(T::NotReported)) : mask_address(v);
        lines.push_back(std::string(tr(k)) + ": " + shown);
    }
    if (!status.empty()) {
        lines.push_back(std::string(tr(T::DevStatus)) + ": " + std::string(status));
    }
    return join(lines, "\n");
}

// Next or previous clickable element, wrapping; the first Tab starts at
// the beginning (Shift+Tab at the end).
std::optional<Focus> next_focus(std::span<const Act> acts, std::optional<Focus> cur, Step step) {
    const size_t n = acts.size();
    if (n == 0) {
        return std::nullopt;
    }
    const std::optional<size_t> at = cur ? cur->locate(acts) : std::nullopt;
    size_t j = 0;
    if (!at) {
        j = step == Step::Next ? 0 : n - 1;
    } else {
        j = step == Step::Next ? (*at + 1) % n : (*at + n - 1) % n;
    }
    return Focus{.index = j, .act = acts[j]};
}

// Opacity of the recording dot `e` into the recording: full at the
// start of each period, down to a third halfway.
uint8_t pulse_alpha(Duration e) {
    constexpr float LOW = 0.33f;
    const float ratio = std::chrono::duration<float>(e).count() / std::chrono::duration<float>(PULSE_PERIOD).count();
    const float phase = ratio - std::trunc(ratio);
    const float wave = 0.5f + 0.5f * std::cos(phase * 2.0f * std::numbers::pi_v<float>);
    return util::to_int<uint8_t>((LOW + (1.0f - LOW) * wave) * static_cast<float>(OPAQUE));
}

// Opacity of "Saved to mouse" `e` after the confirmation; `None` once gone.
std::optional<uint8_t> fade_alpha(Duration e) {
    if (e < SAVED_HOLD) {
        return OPAQUE;
    }
    const Duration fading = e - SAVED_HOLD;
    const float left = 1.0f - std::chrono::duration<float>(fading).count() / std::chrono::duration<float>(SAVED_FADE).count();
    if (!(left > 0.0f)) {
        return std::nullopt;
    }
    return util::to_int<uint8_t>(left * static_cast<float>(OPAQUE));
}

// Macro modifier bits (left/right) -> shortcut `MOD_*` bit.
uint8_t shortcut_mod(uint8_t bits) {
    switch (bits) {
    case 0x01:
    case 0x10:
        return ::protocol::MOD_CTRL;
    case 0x02:
    case 0x20:
        return ::protocol::MOD_SHIFT;
    case 0x04:
    case 0x40:
        return ::protocol::MOD_ALT;
    default:
        return ::protocol::MOD_WIN;
    }
}

#ifndef NDEBUG
// Debug builds: `WHISKER_DEMO=1` turns "no receiver" / "asleep" into a
// connected mouse at 78 %, for screenshots without the mouse at hand.
Event demo_status(Event ev, size_t active) {
    constexpr const char* DEMO_VAR = "WHISKER_DEMO";
    constexpr uint8_t DEMO_BATTERY = 78;
    const bool quiet = std::holds_alternative<::mouse::event::Absent>(ev) || std::holds_alternative<::mouse::event::Offline>(ev);
    if (std::getenv(DEMO_VAR) == nullptr || !quiet) {
        return ev;
    }
    return ::mouse::event::Status{Status{
        .battery = DEMO_BATTERY,
        .charge = ::protocol::Charge::Discharging,
        .active_stage = active,
        .sensor = ::protocol::sensor().id,
        .raw = {},
    }};
}
#endif

// ---- formatting ------------------------------------------------------------

// `12345` -> `"12 345"` (non-breaking space).
std::string group(uint64_t n) {
    const std::string s = std::to_string(n);
    std::string out;
    for (size_t i = 0; i < s.size(); i++) {
        if (i > 0 && (s.size() - i) % 3 == 0) {
            out += NBSP;
        }
        out.push_back(s[i]);
    }
    return out;
}

std::string distance(double m) {
    if (m < 1000.0) {
        return util::format("%.0f m", m);
    }
    std::string s = util::format("%.2f km", m / 1000.0);
    std::ranges::replace(s, '.', ',');
    return s;
}

std::string battery_note(std::optional<double> hours) {
    constexpr double DAYS_FROM_HOURS = 48.0;
    if (!hours) {
        return std::string(tr(T::EtaPending));
    }
    const double h = *hours;
    // Rust `f64::to_string` of a whole number has no decimals.
    if (h >= DAYS_FROM_HOURS) {
        return fill(tr(T::EtaDays), {util::format("%.0f", std::round(h / 24.0))});
    }
    return fill(tr(T::EtaHours), {util::format("%.0f", std::max(std::round(h), 1.0))});
}

// Date `days_back` days ago, e.g. "11/9" (English, East Asian) or "9.11.".
std::string day_label(int64_t days_back) {
    const auto [m, d] = ::stats::month_day(days_back);
    switch (::i18n::lang()) {
    case Lang::En:
    case Lang::Ja:
    case Lang::Ko:
    case Lang::ZhHans:
    case Lang::ZhHant:
        return util::format("%lld/%lld", static_cast<long long>(m), static_cast<long long>(d));
    default:
        return util::format("%lld.%lld.", static_cast<long long>(d), static_cast<long long>(m));
    }
}

using Points = std::vector<std::pair<float, float>>;
using Ticks = std::vector<std::pair<float, std::string>>;

// Battery samples of the last days as (0..1 time, %) points.
// Battery samples of the period as (0..1 time, %) points, plus X labels:
// hours back for today (last 24 h), dates for 7 days and all history.
// A history shorter than the period starts the axis at its first sample
// and returns that day ("collecting since").
std::tuple<Points, Ticks, std::optional<std::string>> chart(std::span<const ::stats::BatterySample> samples, uint64_t now, Period period) {
    constexpr std::array<uint64_t, 3> HOUR_TICKS = {18, 12, 6};
    constexpr uint64_t HOUR_SECS = 3600;
    const auto div_ceil = [](uint64_t a, uint64_t b) { return a / b + (a % b != 0 ? 1 : 0); };
    uint64_t days = 1;
    switch (period) {
    case Period::Today:
        days = 1;
        break;
    case Period::Week:
        days = CHART_DAYS;
        break;
    case Period::All:
        // Whole days back to the oldest sample.
        days = samples.empty() ? 1 : std::max<uint64_t>(div_ceil(util::saturating_sub(now, samples.front().t), DAY_SECS), 1);
        break;
    }
    const uint64_t period_start = util::saturating_sub(now, days * DAY_SECS);
    std::optional<uint64_t> first;
    if (!samples.empty() && samples.front().t > period_start && samples.front().t < now) {
        first = samples.front().t;
    }
    const uint64_t start = first.value_or(period_start);
    const uint64_t span = std::max<uint64_t>(now - start, 1);
    const auto at = [&](uint64_t back) { return 1.0f - static_cast<float>(back) / static_cast<float>(span); };
    Points points;
    for (const ::stats::BatterySample& s : samples) {
        if (s.t >= start) {
            points.emplace_back(static_cast<float>(s.t - start) / static_cast<float>(span), static_cast<float>(s.pct));
        }
    }

    Ticks ticks;
    if (period == Period::Today) {
        for (const uint64_t h : HOUR_TICKS) {
            if (h * HOUR_SECS <= span) {
                ticks.emplace_back(at(h * HOUR_SECS), util::format("−%llu h", static_cast<unsigned long long>(h)));
            }
        }
        ticks.emplace_back(1.0f, std::string(tr(T::ChartNow)));
    } else {
        const uint64_t step = div_ceil(days, CHART_MAX_TICKS);
        for (uint64_t d = 0; d <= days; d += step) {
            if (d * DAY_SECS <= span) {
                ticks.emplace_back(at(d * DAY_SECS), day_label(static_cast<int64_t>(d)));
            }
        }
    }
    const std::optional<std::string> since = first.transform([&](uint64_t t) { return day_label(static_cast<int64_t>((now - t) / DAY_SECS)); });
    return {std::move(points), std::move(ticks), since};
}

View initial_view(const AppConfig& cfg, bool ask_setup) {
    const DeviceId device = device_id(cfg);
    size_t theme_pick = 0;
    if (const auto* fixed = std::get_if<::theme::choice::Fixed>(&cfg.theme)) {
        theme_pick = fixed->_0 + 1;
    }
    size_t lang_pick = 0;
    if (cfg.lang) {
        const auto it = std::ranges::find(::i18n::LANG_ALL, *cfg.lang);
        if (it != ::i18n::LANG_ALL.end()) {
            lang_pick = static_cast<size_t>(it - ::i18n::LANG_ALL.begin()) + 1;
        }
    }
    return View{
        .page = Page::Overview,
        .period = 0,
        .connected = false,
        .link = std::string(tr(T::LinkSearching)),
        .battery = 0,
        .battery_approx = false,
        .charge = Charge::Discharging,
        .battery_note = {},
        .stages = {},
        .active = cfg.dpi.active,
        .steps = ::protocol::dpi_steps(),
        .polling = rate_index(cfg.polling),
        .measured = std::nullopt,
        .last_rate = std::nullopt,
        .today_clicks = "0",
        .today_distance = "0 m",
        .tiles = {},
        .chart = {},
        .chart_ticks = {},
        .chart_since = std::nullopt,
        .autostart = autostart::is_enabled(),
        .installed = install::is_installed_copy(),
        .install_dir = install::install_dir().transform(display).value_or(""),
        .error = {},
        .data_dir = ::store::data_dir().transform(display).value_or(""),
        .ask_setup = ask_setup,
        .setup_autostart = true,
        .theme_pick = theme_pick,
        .fx_texture = cfg.fx_texture,
        .fx_motion = cfg.fx_motion,
        .status_pulse = OPAQUE,
        .tui = cfg.tui,
        .lang_pick = lang_pick,
        .lang_menu = false,
        .lighting = cfg.lighting,
        .dpi_colors = cfg.dpi_colors,
        .debounce = cfg.debounce,
        .lod = cfg.lod,
        .power = cfg.power,
        .buttons = cfg.buttons,
        .macros = cfg.macros,
        .profiles = {},
        .profile = cfg.profile,
        .rename = std::nullopt,
        .auto_profiles = cfg.auto_profiles,
        .auto_known = ::platform::foreground_known(),
        .apps = demo_apps(),
        .picker = std::nullopt,
        .macro_sel = 0,
        .recording = false,
        .delay_mode = ::view::delay_mode::Recorded{},
        .notice = {},
        .caps = caps_of(device),
        .layout = layout_of(device),
        .device_name = device_name(device),
        .device = DeviceView{},
        .detect = std::nullopt,
        .basic = BasicView{},
        // Until a reading arrives: only mice that can report a battery show one.
        .has_battery = caps_of(device).battery,
        .focus = std::nullopt,
        .toast = std::nullopt,
        .sync = ::view::sync::Hidden{},
        .dialog = std::nullopt,
        .diagnostics = false,
        .pulse = OPAQUE,
        .banner = std::nullopt,
        .access = Access::Granted,
        .report = std::nullopt,
        .update = UpdateView::new_(cfg.update_check, updater::install_kind()),
    };
}

// Names of the `Act` variants in their order, for the log.
constexpr std::array<std::string_view, std::variant_size_v<Act>> ACT_NAMES = {
    "Nav", "Activate", "Toggle", "Slider", "StageNudge", "Polling", "Period", "Autostart", "Install", "Uninstall",
    "SetupAutostart", "SetupInstall", "SetupSkip", "Theme", "Lang", "Effect", "Brightness", "Speed", "Direction",
    "Steady", "Breath", "DarkMoving", "DpiColor", "Debounce", "Lod", "Sleep", "EditButton", "ResetButtons", "PickTab",
    "PickAction", "PickMod", "PickCapture", "PickInterval", "PickLoops", "PickMacro", "PickMode", "PickApply",
    "PickCancel", "MacroSel", "MacroRecord", "MacroClear", "MacroDelay", "Profile", "ProfileNew", "ProfileDuplicate",
    "ProfileRename", "ProfileDelete", "ProfileExport", "ProfileExportAll", "ProfileImport", "AutoSwitch", "AppChoose",
    "AppPick", "AppClear", "ChangeMouse", "BasicDpi", "BasicRate", "DetectSel", "DetectBrand", "DetectFound",
    "DetectUse", "DetectCancel", "DetectBack", "DetectList", "Undo", "About", "CloseDialog", "ToggleTui", "LangMenu",
    "FxTexture", "FxMotion", "Mock", "Ext", "Caption", "WinMinimize", "WinClose", "ShowLog", "OpenWeb", "Diagnostics",
    "CopyDiagnostics", "CopyCommand", "AssignMacro", "AssignTo", "BannerSwitch", "BannerDismiss", "ReportOpen",
    "ReportSel", "ReportRead", "ReportCopy", "ReportSend", "ReportCopyId", "ReportIssue", "ReportCheck", "ReportAnswer",
    "ReportCancelChecks", "ReportClose", "UpdateShow", "UpdateCheck", "UpdateAuto", "UpdateInstall", "UpdateLater",
    "UpdateSkip", "UpdatePage",
};

// Rust `format!("{a:?}")`: the variant's name and, for a variant that
// carries an index, the index ("Slider(2)").
std::string act_name(const Act& a) {
    std::string out(ACT_NAMES[a.index()]);
    std::visit(
        [&](const auto& x) {
            if constexpr (requires { size_t{x.index}; }) {
                out += "(" + std::to_string(x.index) + ")";
            }
        },
        a);
    return out;
}

// ---- window hooks ----------------------------------------------------------

std::vector<Hit> hook_draw(gfx::Gfx& g, std::optional<Act> hot) {
    return with_ctrl([&](Controller& c) {
               std::vector<Hit> hits = ::view::draw(g, c.view, hot);
               // Tab order: each act once, in drawing order.
               c.acts.clear();
               for (const Hit& h : hits) {
                   c.acts.push_back(h.act);
               }
               return hits;
           })
        .value_or(std::vector<Hit>{});
}

// A click: the keyboard focus ring goes away.
void hook_act(Act a) {
    with_ctrl([&](Controller& c) {
        c.view.focus = std::nullopt;
        c.on_act(a);
    });
}

// Mouse wheel: scrolls a list of the detect dialog, the only scrolling place.
void hook_wheel(float x, float y, int32_t notches) {
    with_ctrl([&](Controller& c) {
        if (c.view.report && ::view::report_at(x, y)) {
            report_wheel(*c.view.report, notches);
            window::invalidate();
            return;
        }
        // Only step 2 has lists.
        if (!c.view.detect || c.view.detect->step != DetectStep::List) {
            return;
        }
        if (const auto pane = ::view::detect_pane_at(x, y)) {
            detect_wheel(*c.view.detect, *pane, notches);
            window::invalidate();
        }
    });
}

void hook_drag(Act a, size_t value, Phase phase) {
    if (std::holds_alternative<act::BasicDpi>(a)) {
        with_ctrl([&](Controller& c) { c.drag_basic_dpi(value, phase); });
        return;
    }
    const auto* slider = std::get_if<act::Slider>(&a);
    if (slider == nullptr) {
        return;
    }
    const size_t i = slider->index;
    with_ctrl([&](Controller& c) {
        if (phase == Phase::Move) {
            c.preview_stage(i, value);
        } else {
            c.set_stage(i, value);
        }
    });
}

void hook_timer(size_t id) {
    with_ctrl([&](Controller& c) {
        if (id == TIMER_REFRESH) {
            c.refresh_stats();
        } else if (id == TIMER_SAVE && !c.removed) {
            c.stats.save();
        } else if (id == TIMER_TOAST) {
            c.hide_toast();
        } else if (id == TIMER_FADE) {
            c.fade_sync();
        } else if (id == TIMER_PULSE) {
            c.pulse();
        } else if (id == TIMER_SCAN) {
            c.scan();
        } else if (id == TIMER_UPDATE) {
            c.auto_check();
        } else if (id == TIMER_FX) {
            c.animate();
        } else if (id == TIMER_APP) {
            c.watch_app();
        }
    });
}

void hook_tray(TrayAction a) {
    std::visit(util::overloaded{
                   [](const ::tray::tray_action::Open&) { with_ctrl([](Controller& c) { c.show(); }); },
                   [](const ::tray::tray_action::About&) {
                       with_ctrl([](Controller& c) {
                           c.show();
                           c.on_act(act::About{});
                       });
                   },
                   [](const ::tray::tray_action::Quit&) { window::quit(); },
                   [](const ::tray::tray_action::Profile& p) {
                       const size_t i = p._0;
                       with_ctrl([i](Controller& c) {
                           ::log_::log("tray profile %zu", i);
                           c.end_rename();
                           c.switch_profile(i);
                           // The menu's mark follows even when nothing changed.
                           c.sync_profiles();
                           window::invalidate();
                       });
                   },
               },
               static_cast<const TrayAction::variant&>(a));
}

void hook_hidden() {
    with_ctrl([](Controller& c) { c.on_hidden(); });
}

void hook_focus_lost() {
    with_ctrl([](Controller& c) { c.on_focus_lost(); });
}

bool hook_key(KeyEvent k) {
    return with_ctrl([&](Controller& c) { return c.on_key(k); }).value_or(false);
}

// Windows light/dark switch matters when the theme follows the system.
void hook_settings() {
    with_ctrl([](Controller& c) {
        apply_look(c.cfg);
        window::invalidate();
    });
}

} // namespace

// Runs `f` on the UI thread from any thread.
void post(std::function<void(Controller&)> f) {
    window::post([f = std::move(f)]() { with_ctrl(f); });
}

void run(StartMode mode, ::log_::Last last) {
    const Hooks hooks{
        .draw = hook_draw,
        .act = hook_act,
        .drag = hook_drag,
        .wheel = hook_wheel,
        .timer = hook_timer,
        .tray = hook_tray,
        .hidden = hook_hidden,
        .settings = hook_settings,
        .key = hook_key,
        .focus_lost = hook_focus_lost,
    };
    if (!window::create(APP_NAME, ::view::WIDTH, ::view::HEIGHT, hooks)) {
        return;
    }

    AppConfig cfg = ::store::load_config();
    bind_profiles(cfg);
    apply_look(cfg);
    const bool first_run = !cfg.setup_asked && !install::is_installed_copy();
    const Target target = target_of(device_id(cfg));
    Pick pick = pick_for(device_id(cfg), cfg.device_usb);
    View view = initial_view(cfg, first_run);
    // Leaked on purpose (Rust: never dropped before the process exits).
    CTRL = new Controller{
        .view = std::move(view),
        .cfg = std::move(cfg),
        .stats = ::stats::Stats::start(),
        .mouse = MouseService::start(target, std::move(pick),
                                     [](Event ev) {
                                         post([ev = std::move(ev)](Controller& c) {
                                             c.on_mouse(ev);
                                             c.publish_live();
                                         });
                                     }),
        .status = std::nullopt,
        .link = T::LinkSearching,
        .level = ::tray::level::Offline{},
        .period = Period::Today,
        .removed = false,
        .last_step = std::nullopt,
        .device_info = std::nullopt,
        .mice = {},
        .ident = std::nullopt,
        .basic_online = false,
        .target = target,
        .undo_ = std::nullopt,
        .saved_at = std::nullopt,
        .acts = {},
        .rec_start = std::chrono::steady_clock::now(),
        .visible = false,
        .seen = std::nullopt,
        .scanning = false,
        .offer = std::nullopt,
        .wizard = std::nullopt,
        .restore = std::nullopt,
        .updates = Updates{},
        .started = std::chrono::steady_clock::now(),
        .send_seq = 0,
        .send_busy = false,
        .asking_file = false,
        .app_watch = false,
        .front = std::nullopt,
    };
    CTRL->stats.set_vendor(stats_vendor(device_id(CTRL->cfg)));
    with_ctrl([](Controller& c) {
        c.sync_stages();
        c.refresh_stats();
        c.sync_profiles();
    });

    // Which mice are connected; asks the user on first run.
    std::thread([] {
        auto mice = ::hid_link::list_mice();
        post([mice = std::move(mice)](Controller& c) { c.on_mice(mice); });
    }).detach();

    if (!::platform::demo()) {
        ::platform::single::listen([] { post([](Controller& c) { c.show(); }); }, [] { window::post(window::quit); });
    }
    ::edition::with([](::edition::Edition& e) { e.start(); });
    window::set_timer(TIMER_SAVE, SAVE_MS);
    window::set_timer(TIMER_SCAN, SCAN_MS);
    window::set_timer(TIMER_UPDATE, updater::POLL_MS);
    with_ctrl([](Controller& c) { c.auto_check(); });
    watch::start();
    // Shown with the window: a start into the tray stays quiet.
    if (last == ::log_::Last::Crashed) {
        with_ctrl([](Controller& c) { c.view.dialog = Dialog::Crashed; });
    }

    if (mode == StartMode::Visible || first_run) {
        with_ctrl([](Controller& c) { c.show(); });
    }
    window::run();
    watch::stop();
    ::edition::with([](::edition::Edition& e) { e.quit(); });

    // Guided checks may have changed a setting: put it back before exit.
    with_ctrl([](Controller& c) {
        c.close_report();
        c.settle_profile();
        c.mouse.flush(FLUSH_LIMIT);
    });
    with_ctrl([](Controller& c) {
        if (!c.removed) {
            c.stats.save();
            return;
        }
        // Uninstalled: the edition's threads ran until `quit` above and
        // may have written their files (a licence key) back since.
        ::store::remove_data();
    });
}

// ---- window ----

void Controller::show() {
    visible = true;
    sync_profiles();
    window::show();
    mouse.send(::mouse::command::Visible{true});
    mouse.send(::mouse::command::RefreshNow{});
    refresh_stats();
    window::set_timer(TIMER_REFRESH, REFRESH_MS);
    sync_fx_timer();
}

// The animation timer runs only while there is something to animate
// and someone to see it.
void Controller::sync_fx_timer() {
    if (visible && cfg.fx_motion) {
        window::set_timer(TIMER_FX, FX_TICK_MS);
        return;
    }
    window::kill_timer(TIMER_FX);
    view.status_pulse = OPAQUE;
}

// One animation frame: the connection mark breathes. Nothing moves
// while the window is not the one the user works in.
void Controller::animate() {
    constexpr float LOW = 0.35F;
    if (!window::is_active() || !view.connected) {
        return;
    }
    const float elapsed = std::chrono::duration<float>(std::chrono::steady_clock::now() - started).count();
    const float period = std::chrono::duration<float>(STATUS_PULSE).count();
    const float ratio = elapsed / period;
    // Rust `f32::fract`.
    const float phase = ratio - std::trunc(ratio);
    const float wave = 0.5F + 0.5F * std::cos(phase * 2.0F * std::numbers::pi_v<float>);
    view.status_pulse = util::to_int<uint8_t>((LOW + (1.0F - LOW) * wave) * static_cast<float>(OPAQUE));
    window::invalidate();
}

// Graphical or text mode; remembered like the theme.
void Controller::toggle_tui() {
    cfg.tui = !cfg.tui;
    view.tui = cfg.tui;
    view.focus = std::nullopt;
    ::store::save_config(cfg);
}

void Controller::toggle_fx(Act a) {
    if (std::holds_alternative<act::FxTexture>(a)) {
        cfg.fx_texture = !cfg.fx_texture;
    } else {
        cfg.fx_motion = !cfg.fx_motion;
    }
    view.fx_texture = cfg.fx_texture;
    view.fx_motion = cfg.fx_motion;
    ::store::save_config(cfg);
    sync_fx_timer();
}

// Hidden window: slow polling, no UI refresh timer.
void Controller::on_hidden() {
    visible = false;
    sync_profiles();
    // Checks change settings: never leave them changed out of sight.
    cancel_checks();
    on_focus_lost();
    window::kill_timer(TIMER_REFRESH);
    window::kill_timer(TIMER_FX);
    mouse.send(::mouse::command::Visible{false});
    if (!removed) {
        stats.save();
    }
}

// Keyboard input stops reaching us: end recording and key capture.
void Controller::on_focus_lost() {
    end_rename();
    stop_recording();
    if (view.picker) {
        view.picker->capturing = false;
    }
    window::invalidate();
}

void Controller::on_act(Act a) {
    const auto before = overlay();
    ::log_::log("act %s", act_name(a).c_str());
    // A press ends typing a profile name and keeps what was typed;
    // on "Rename" itself that is all it does.
    if (end_rename() && std::holds_alternative<act::ProfileRename>(a)) {
        window::invalidate();
        return;
    }
    act(a);
    // Any other press closes the open language list.
    if (!std::holds_alternative<act::LangMenu>(a)) {
        view.lang_menu = false;
    }
    // Page or dialog changed: the focused element is gone.
    if (std::holds_alternative<act::Nav>(a) || overlay() != before) {
        view.focus = std::nullopt;
    }
    publish_live();
    window::invalidate();
}

// Hands the numbers of the mouse to the attached edition.
void Controller::publish_live() const {
    if (!::edition::attached()) {
        return;
    }
    const View& v = view;
    const bool stages = v.caps.dpi == DpiUi::Stages;
    std::optional<uint32_t> dpi = v.basic.dpi;
    if (stages) {
        dpi = v.active < v.stages.size() ? std::optional<uint32_t>(v.stages[v.active].dpi) : std::nullopt;
    }
    std::optional<uint32_t> rate_hz;
    if (v.caps.polling && stages) {
        rate_hz = v.polling < ::view::RATES.size() ? std::optional<uint32_t>(::view::RATES[v.polling]) : std::nullopt;
    } else if (v.caps.polling) {
        rate_hz = v.basic.rate;
    }

    ::edition::publish(::edition::Slow{
        .connected = v.connected,
        .battery = v.connected && v.has_battery ? std::optional<uint8_t>(v.battery) : std::nullopt,
        .charging = v.charge != Charge::Discharging,
        .dpi = dpi,
        .rate_hz = rate_hz,
    });
}

// Which dialogs are open, to notice one opening or closing.
std::tuple<bool, bool, bool, std::optional<Dialog>, std::optional<ReportStep>> Controller::overlay() const {
    const std::optional<ReportStep> report = view.report.transform([](const ReportView& r) { return r.step; });
    return {view.ask_setup, view.detect.has_value(), view.picker.has_value(), view.dialog, report};
}

void Controller::act(Act a) {
    std::visit(util::overloaded{
                   [&](const act::Nav& n) {
                       stop_recording();
                       view.page = n.page;
                   },
                   [&](const act::Activate& x) { activate_stage(x.index); },
                   [&](const act::Toggle& x) { toggle_stage(x.index); },
                   [](const act::Slider&) {},
                   [&](const act::Polling& x) { set_polling(x.index); },
                   [&](const act::Period& x) { set_period(x.index); },
                   [&](const act::Autostart&) { set_autostart(!view.autostart); },
                   [&](const act::Install&) { answer_setup(true, view.autostart); },
                   [&](const act::Uninstall&) { uninstall(); },
                   [&](const act::SetupAutostart&) { view.setup_autostart = !view.setup_autostart; },
                   [&](const act::SetupInstall&) { answer_setup(true, view.setup_autostart); },
                   [&](const act::SetupSkip&) { answer_setup(false, view.setup_autostart); },
                   [&](const act::Theme& x) { set_theme(x.index); },
                   [&](const act::Lang& x) { set_lang(x.index); },
                   [&](const act::Effect&) { edit_lighting(a); },
                   [&](const act::Brightness&) { edit_lighting(a); },
                   [&](const act::Speed&) { edit_lighting(a); },
                   [&](const act::Direction&) { edit_lighting(a); },
                   [&](const act::Steady&) { edit_lighting(a); },
                   [&](const act::Breath&) { edit_lighting(a); },
                   [&](const act::DarkMoving&) {
                       cfg.power.dark_while_moving = !cfg.power.dark_while_moving;
                       push_power();
                   },
                   [&](const act::Sleep& x) {
                       cfg.power.sleep_min = ::store::SLEEP_CHOICES[std::min(x.index, ::store::SLEEP_CHOICES.size() - 1)];
                       push_power();
                   },
                   [&](const act::DpiColor& x) { cycle_dpi_color(x.index); },
                   [&](const act::Debounce& x) {
                       cfg.debounce = ::store::DEBOUNCE_CHOICES[std::min(x.index, ::store::DEBOUNCE_CHOICES.size() - 1)];
                       view.debounce = cfg.debounce;
                       send_setting(::mouse::command::SetDebounce{cfg.debounce});
                       ::store::save_config(cfg);
                   },
                   [&](const act::EditButton& x) {
                       view.notice.clear();
                       view.picker = Picker::for_button(x.index, cfg.buttons[x.index]);
                   },
                   [&](const act::ResetButtons&) { reset_buttons(); },
                   [&](const act::PickTab&) { edit_picker(a); },
                   [&](const act::PickMod&) { edit_picker(a); },
                   [&](const act::PickCapture&) { edit_picker(a); },
                   [&](const act::PickInterval&) { edit_picker(a); },
                   [&](const act::PickLoops&) { edit_picker(a); },
                   [&](const act::PickMacro&) { edit_picker(a); },
                   [&](const act::PickMode&) { edit_picker(a); },
                   [&](const act::PickAction&) { edit_picker(a); },
                   [&](const act::PickApply&) {
                       if (!view.picker) {
                           return;
                       }
                       if (const auto action = view.picker->built()) {
                           assign(*action);
                       }
                   },
                   [&](const act::PickCancel&) { view.picker = std::nullopt; },
                   [&](const act::MacroSel& x) {
                       stop_recording();
                       view.macro_sel = std::min(x.index, cfg.macros.size() - 1);
                   },
                   [&](const act::MacroRecord&) {
                       if (view.recording) {
                           stop_recording();
                           return;
                       }
                       drop_undo();
                       cfg.macros[view.macro_sel].clear();
                       view.macros = cfg.macros;
                       view.recording = true;
                       last_step = std::nullopt;
                       rec_start = std::chrono::steady_clock::now();
                       view.pulse = OPAQUE;
                       window::set_timer(TIMER_PULSE, PULSE_TICK_MS);
                   },
                   [&](const act::MacroClear&) { clear_selected_macro(); },
                   [&](const act::MacroDelay& x) {
                       view.delay_mode = x.mode;
                       // A fixed delay also rewrites the steps already recorded.
                       if (const auto* fixed = std::get_if<::view::delay_mode::Fixed>(&x.mode)) {
                           for (MacroEvent& e : cfg.macros[view.macro_sel]) {
                               e.delay_ms = fixed->ms;
                           }
                           macros_changed();
                       }
                   },
                   [&](const act::Profile&) { profile_act(a); },
                   [&](const act::ProfileNew&) { profile_act(a); },
                   [&](const act::ProfileDuplicate&) { profile_act(a); },
                   [&](const act::ProfileRename&) { profile_act(a); },
                   [&](const act::ProfileDelete&) { profile_act(a); },
                   [&](const act::ProfileExport&) { profile_act(a); },
                   [&](const act::ProfileExportAll&) { profile_act(a); },
                   [&](const act::ProfileImport&) { profile_act(a); },
                   [&](const act::AutoSwitch&) { profile_act(a); },
                   [&](const act::AppChoose&) { profile_act(a); },
                   [&](const act::AppPick&) { profile_act(a); },
                   [&](const act::AppClear&) { profile_act(a); },
                   [&](const act::ChangeMouse&) { open_detect_scan(); },
                   [&](const act::BannerSwitch&) { switch_to_offer(); },
                   [&](const act::BannerDismiss&) { ignore_offer(); },
                   [](const act::BasicDpi&) {},
                   [&](const act::BasicRate& x) {
                       view.basic.rate = x.hz;
                       send_setting(::mouse::command::SetBasicRate{x.hz});
                   },
                   [&](const act::DetectSel&) { detect_pick(a); },
                   [&](const act::DetectBrand&) { detect_pick(a); },
                   [&](const act::DetectFound&) { detect_pick(a); },
                   [&](const act::DetectBack&) { detect_pick(a); },
                   [&](const act::DetectList&) { detect_pick(a); },
                   [&](const act::DetectUse&) { choose_device(); },
                   [&](const act::DetectCancel&) { cancel_detect(); },
                   [&](const act::Lod& x) {
                       cfg.lod = x.lod;
                       view.lod = x.lod;
                       send_setting(::mouse::command::SetLod{x.lod});
                       ::store::save_config(cfg);
                   },
                   [&](const act::Undo&) { undo(); },
                   [&](const act::About&) {
                       stop_recording();
                       view.page = Page::About;
                   },
                   [&](const act::AssignMacro&) { view.dialog = Dialog::AssignMacro; },
                   [&](const act::StageNudge& x) {
                       const size_t i = view.active;
                       const auto last = static_cast<int64_t>(util::saturating_sub(::protocol::dpi_steps(), size_t{1}));
                       if (i < cfg.dpi.stages.size()) {
                           const int64_t at = static_cast<int64_t>(cfg.dpi.stages[i]) + x.step;
                           set_stage(i, static_cast<size_t>(std::clamp(at, int64_t{0}, last)));
                       }
                   },
                   [&](const act::CloseDialog&) { view.dialog = std::nullopt; },
                   // Moving the window is the platform's business; a mock-up has none.
                   [](const act::Caption&) {},
                   [](const act::Mock&) {},
                   [](const act::Ext& x) {
                       const uint16_t id = x.id;
                       ::edition::with([id](::edition::Edition& e) { e.press(id); });
                   },
                   [&](const act::FxTexture&) { toggle_fx(a); },
                   [&](const act::FxMotion&) { toggle_fx(a); },
                   [&](const act::ToggleTui&) { toggle_tui(); },
                   [&](const act::LangMenu&) { view.lang_menu = !view.lang_menu; },
                   [](const act::WinMinimize&) { window::minimize(); },
                   // Closing hides: the app stays in the tray.
                   [](const act::WinClose&) { window::close(); },
                   [&](const act::ShowLog&) { show_log(); },
                   [&](const act::AssignTo& x) { assign_macro(x.index); },
                   [&](const act::OpenWeb& x) {
                       const std::string_view url = x.web == Web::Site ? SITE_URL : REPO_URL;
                       ::platform::open_url(url);
                   },
                   [&](const act::Diagnostics&) { view.diagnostics = !view.diagnostics; },
                   [&](const act::CopyDiagnostics&) { copy_diagnostics(); },
                   [&](const act::CopyCommand&) { copy_command(); },
                   [&](const act::ReportOpen&) { open_report(); },
                   [&](const act::ReportSel& x) {
                       if (view.report) {
                           view.report->sel = std::min(x.index, util::saturating_sub(view.report->rows.size(), size_t{1}));
                       }
                   },
                   [&](const act::ReportRead&) { read_report(); },
                   [&](const act::ReportCopy&) { copy_report(); },
                   [&](const act::ReportSend&) { send_report(); },
                   [&](const act::ReportCopyId&) { copy_report_id(); },
                   [&](const act::ReportIssue&) { open_issue(); },
                   [&](const act::ReportCheck&) { start_checks(); },
                   [&](const act::ReportAnswer& x) { answer_check(x.answer); },
                   [&](const act::ReportCancelChecks&) { cancel_checks(); },
                   [&](const act::ReportClose&) { close_report(); },
                   [&](const act::UpdateShow&) { show_update(); },
                   [&](const act::UpdateCheck&) { start_check(Trigger::Manual); },
                   [&](const act::UpdateAuto&) { toggle_update_auto(); },
                   [&](const act::UpdateInstall&) { install_update(); },
                   [&](const act::UpdateLater&) { view.dialog = std::nullopt; },
                   [&](const act::UpdateSkip&) { skip_update(); },
                   [](const act::UpdatePage&) {
                       const std::optional<::edition::Channel> channel = ::edition::channel();
                       ::platform::open_url(channel ? channel->page : SITE_URL);
                   },
               },
               a);
}

// ---- device status ----

void Controller::on_mouse(Event ev) {
    if (!belongs_to(ev, target)) {
        return;
    }
#ifndef NDEBUG
    ev = demo_status(std::move(ev), view.active);
#endif
    T new_link = T::LinkConnected;
    Level new_level = ::tray::level::Offline{};
    if (auto* d = std::get_if<::mouse::event::Device>(&ev)) {
        device_info = std::move(d->_0);
        view.access = Access::Granted;
        refresh_device();
        return;
    }
    if (auto* id = std::get_if<::mouse::event::Ident>(&ev)) {
        on_ident(std::move(id->_0), std::move(id->_1));
        return;
    }
    if (auto* p = std::get_if<::mouse::event::Probe>(&ev)) {
        on_probe(p->_0, std::move(p->_1));
        return;
    }
    if (const auto* b = std::get_if<::mouse::event::Basic>(&ev)) {
        const ::drivers::Reading& r = b->_0;
        basic_online = true;
        check_restore(r.dpi, r.rate_hz);
        view.basic.rate = r.rate_hz;
        view.basic.dpi = r.dpi;
        if (r.stage && r.stage != cfg.last_stage) {
            cfg.last_stage = r.stage;
            ::store::save_config(cfg);
        }
        view.basic.stage = r.stage ? r.stage : cfg.last_stage;
        // Stage-only mice: DPI from the catalogue table.
        if (!r.dpi) {
            view.basic.dpi = stage_dpi();
        }
        const std::optional<uint32_t> dpi = view.basic.dpi;
        view.has_battery = r.battery.has_value();
        view.battery = r.battery.value_or(0);
        view.battery_approx = r.battery_approx;
        view.charge = r.charging ? Charge::Charging : Charge::Discharging;
        if (dpi) {
            stats.set_dpi(*dpi);
        }
        if (r.battery) {
            stats.record_battery(*r.battery, r.charging);
            new_level = ::tray::level::Battery{.pct = *r.battery, .charging = r.charging};
        }
        new_link = T::LinkConnected;
    } else if (const auto* s = std::get_if<::mouse::event::Status>(&ev)) {
        apply_status(s->_0);
        const bool charging = s->_0.charge == ::protocol::Charge::Charging;
        new_link = T::LinkConnected;
        new_level = ::tray::level::Battery{.pct = s->_0.battery, .charging = charging};
    } else if (std::holds_alternative<::mouse::event::Offline>(ev)) {
        status = std::nullopt;
        basic_online = false;
        new_link = T::LinkAsleep;
    } else if (std::holds_alternative<::mouse::event::Absent>(ev)) {
        status = std::nullopt;
        basic_online = false;
        view.access = hid_access();
        new_link = T::LinkNoReceiver;
    }

    view.connected = status.has_value() || basic_online;
    if (view.connected) {
        mark_saved();
    }
    link = new_link;
    view.link = tr(new_link);
    level = new_level;
    refresh_device();
    update_tray();
    window::invalidate();
}

void Controller::update_tray() const {
    std::string tip;
    if (const auto* b = std::get_if<::tray::level::Battery>(&level)) {
        const std::string base = std::string(APP_NAME) + " · " + fill(tr(T::TipBattery), {approx_pct(b->pct, view.battery_approx)});
        tip = b->charging ? base + " · " + std::string(tr(T::TipCharging)) : base;
    } else {
        tip = std::string(APP_NAME) + " · " + std::string(tr(link));
    }
    window::set_tray(level, tip);
}

void Controller::apply_status(Status s) {
    status = s;
    // The sensor decides the DPI table (steps and values).
    if (::protocol::sensor().id != s.sensor) {
        ::protocol::set_sensor(s.sensor);
        view.steps = ::protocol::dpi_steps();
        sync_stages();
    }
    view.battery = s.battery;
    view.battery_approx = false;
    switch (s.charge) {
    case ::protocol::Charge::Discharging:
        view.charge = Charge::Discharging;
        break;
    case ::protocol::Charge::Charging:
        view.charge = Charge::Charging;
        break;
    case ::protocol::Charge::Full:
        view.charge = Charge::Full;
        break;
    }

    // The DPI button on the mouse changes the stage behind our back.
    if (s.active_stage != cfg.dpi.active) {
        cfg.dpi.active = s.active_stage;
        if (!removed) {
            ::store::save_config(cfg);
        }
        sync_stages();
    }

    // `parse_status` keeps the stage below STAGE_COUNT.
    const uint32_t dpi = ::protocol::dpi_of(cfg.dpi.stages[s.active_stage]);
    stats.set_dpi(dpi);
    stats.record_battery(s.battery, s.charge == ::protocol::Charge::Charging);
}

// ---- DPI ----

void Controller::sync_stages() {
    const ::protocol::DpiConfig& d = cfg.dpi;
    view.stages.clear();
    for (size_t i = 0; i < ::protocol::STAGE_COUNT; i++) {
        view.stages.push_back(StageView{.dpi = ::protocol::dpi_of(d.stages[i]), .index = d.stages[i], .enabled = (d.enabled & (1u << i)) != 0});
    }
    view.active = d.active;
}

void Controller::push_dpi() {
    sync_stages();
    send_setting(::mouse::command::SetDpi{cfg.dpi});
    ::store::save_config(cfg);
}

// Single-DPI slider: preview while dragging, send on release.
void Controller::drag_basic_dpi(size_t index, Phase phase) {
    if (index >= view.basic.values.size()) {
        return;
    }
    const uint32_t dpi = view.basic.values[index];
    view.basic.dpi = dpi;
    if (phase == Phase::Done) {
        send_setting(::mouse::command::SetBasicDpi{dpi});
    }
    window::invalidate();
}

// Slider drag: show the value, send only on release.
void Controller::preview_stage(size_t i, size_t index) {
    if (i >= view.stages.size()) {
        return;
    }
    view.stages[i].index = index;
    view.stages[i].dpi = ::protocol::dpi_of(index);
    window::invalidate();
}

void Controller::set_stage(size_t i, size_t index) {
    if (i >= ::protocol::STAGE_COUNT) {
        return;
    }
    cfg.dpi.stages[i] = std::min(index, ::protocol::dpi_steps() - 1);
    push_dpi();
    window::invalidate();
}

// At least one stage stays on, and the active stage can't be switched off.
void Controller::toggle_stage(size_t i) {
    if (i >= ::protocol::STAGE_COUNT || i == cfg.dpi.active) {
        return;
    }
    const auto next = static_cast<uint8_t>(cfg.dpi.enabled ^ (1u << i));
    if (next == 0) {
        return;
    }
    cfg.dpi.enabled = next;
    push_dpi();
}

void Controller::activate_stage(size_t i) {
    if (i >= ::protocol::STAGE_COUNT || (cfg.dpi.enabled & (1u << i)) == 0) {
        return;
    }
    cfg.dpi.active = i;
    push_dpi();
}

// ---- device ----

// DPI of the current stage from the model's table, e.g. stage 2 -> 2400.
std::optional<uint32_t> Controller::stage_dpi() const {
    const Model* model = model_of(device_id(cfg));
    if (model == nullptr || !view.basic.stage || *view.basic.stage == 0) {
        return std::nullopt;
    }
    const size_t at = *view.basic.stage - size_t{1};
    if (at >= model->stage_dpi.size()) {
        return std::nullopt;
    }
    return model->stage_dpi[at];
}

// The chosen mouse's entry among the detected ones (no-driver models
// and "other mouse" only; driver-based mice report their own identity).
const DeviceInfo* Controller::chosen_detected() const {
    const auto find = [&](const Match& want) -> const DeviceInfo* {
        const auto it = std::ranges::find_if(mice, [&](const DeviceInfo& d) { return ::devices::match_device(d) == want; });
        return it == mice.end() ? nullptr : &*it;
    };
    const DeviceId device = device_id(cfg);
    const Model* m = model_of(device);
    if (m != nullptr && m->family != Family::NoDriver) {
        return nullptr;
    }
    if (m != nullptr) {
        return find(::devices::match::Known{m});
    }
    if (const DeviceInfo* d = find(::devices::match::Unknown{})) {
        return d;
    }
    return mice.empty() ? nullptr : &mice.front();
}

// Whether the mouse's HID devices refuse this user (Linux without
// the udev rule); only mice opened over HID can be refused.
Access Controller::hid_access() const {
    if (std::holds_alternative<::mouse::target::Bluetooth>(target) || std::holds_alternative<::mouse::target::Nothing>(target)) {
        return Access::Granted;
    }
    uint16_t vid = 0;
    if (std::holds_alternative<::mouse::target::Lionel>(target)) {
        vid = pick().vid.value_or(::protocol::VENDOR_ID);
    } else {
        const std::optional<uint16_t> v = pick().vid;
        if (!v) {
            return Access::Granted;
        }
        vid = *v;
    }
    return hid::access(vid);
}

// USB devices the driver may open: the chosen model's, or exactly the
// detected mouse the user picked.
Pick Controller::pick() const {
    return pick_for(device_id(cfg), cfg.device_usb);
}

void Controller::retarget(Target t) {
    target = t;
    mouse.send(::mouse::command::Target{std::move(t), pick()});
}

// Mice without a driver but connected over Bluetooth still report a
// battery through Windows: point the mouse service at their address.
void Controller::retarget_bluetooth() {
    const DeviceInfo* d = chosen_detected();
    if (d == nullptr || !d->bt_address) {
        return;
    }
    retarget(::mouse::target::Bluetooth{*d->bt_address});
}

// A driver-based mouse opened: name, DPI range and report rates.
void Controller::on_ident(Ident ident_, Ability ability) {
    name_from(ident_);
    view.caps = narrow_caps(caps_of(device_id(cfg)), ability);
    view.layout = layout_of(device_id(cfg));
    view.basic.values = ability.dpi ? ability.dpi->values() : std::vector<uint32_t>{};
    view.basic.rates = ability.rates;
    view.basic.stages = ability.stages;
    view.has_battery = ability.battery;
    if (!::view::page_visible(view.page, view.caps)) {
        view.page = Page::Overview;
    }
    ident = std::move(ident_);
    sync_profiles();
    refresh_device();
}

// "Other <brand> mouse": the driver names the model.
void Controller::name_from(const Ident& ident_) {
    const Model* m = model_of(device_id(cfg));
    if (m == nullptr) {
        return;
    }
    if (m->entry != Entry::Auto || ident_.name.empty()) {
        return;
    }
    view.device_name = auto_name(*m, ident_.name);
}

void Controller::on_mice(std::vector<DeviceInfo> found) {
    // Mice connected at start are no news.
    std::vector<std::string> keys;
    for (const DeviceInfo& d : found) {
        keys.push_back(mouse_key(d));
    }
    seen = std::move(keys);
    mice = found;
    // The chosen mouse is not there, a remembered one is.
    if (auto_switch(found, std::nullopt)) {
        return;
    }
    retarget_bluetooth();
    refresh_device();
    if (!cfg.device) {
        open_detect(found);
    }
#ifndef NDEBUG
    debug_open();
#endif
}

#ifndef NDEBUG
// Debug builds: `WHISKER_OPEN=detect | detect-pick | detect-list | detect-none
// | detect-search | detect-refetch` opens the "which mouse" dialog at
// start with sample mice, `dpi` the DPI page, `log` the diagnostic log,
// `report` a sample mouse report; for screenshots without clicking.
// `panic | fault | hang` fail on purpose, to try the crash notes.
void Controller::debug_open() {
    constexpr const char* OPEN_VAR = "WHISKER_OPEN";
    // Longer than the watch's limit, so the hang is logged.
    constexpr std::chrono::seconds HANG{8};
    // Rust `static ONCE: Once`.
    static bool once = false;
    const char* env = std::getenv(OPEN_VAR);
    if (env == nullptr) {
        return;
    }
    const std::string_view what = env;
    // Rust `ONCE.call_once(f)`.
    const auto call_once = [&](auto f) {
        if (!std::exchange(once, true)) {
            f();
        }
    };
    if (what == "panic") {
        // Rust `panic!`: the crash handler records the abort.
        ::log_::log("%s=panic", OPEN_VAR);
        util::unreachable();
    } else if (what == "fault") {
        // None, on purpose: address 8 is never mapped.
        *reinterpret_cast<volatile uint8_t*>(uintptr_t{8}) = 1;
    } else if (what == "hang") {
        call_once([&] { std::this_thread::sleep_for(HANG); });
    } else if (what == "log") {
        call_once([&] { on_act(act::ShowLog{}); });
    } else if (what == "report" || what == "report-sent") {
        // A mouse report as after reading, with every button offered;
        // `report-sent` as after sending it.
        call_once([&] {
            const std::string_view features =
                "00:0000, 01:0001, 02:0003, 03:0005, 04:1D4B, 05:0020, 06:1000, 07:1B04, 08:2205, 09:2100, 0A:00C2, 0B:1802, 0C:1803";
            std::string text = "### Mouse report: sample (1234:5678)\n\n- Whisker on a sample system\n  - features (index:id): " + std::string(features);
            ReportView r = report_view(ReportStep::Result);
            r.lines = ::view::report_lines(text);
            r.can_check = true;
            if (what == "report-sent") {
                r.sending = Sending::Done;
                r.sent = "WR-7K3F9Q";
                r.note = std::string(tr(T::Copied));
            }
            Wizard w{};
            w.text = std::move(text);
            wizard = std::move(w);
            view.report = std::move(r);
        });
    }
    if (what == "dpi") {
        on_act(act::Nav{Page::Dpi});
        return;
    }
    const auto sample = [](const Model& m, std::string_view product) {
        DeviceInfo d;
        d.vid = m.vid;
        d.pid = m.pids[0].first;
        d.product = std::string(product);
        return d;
    };
    DeviceInfo unknown;
    unknown.vid = 0x1234;
    unknown.pid = 1;
    unknown.product = "USB Optical Mouse";
    std::vector<DeviceInfo> samples = {sample(::devices::default_model(), "Lionel"), unknown};
    if (const Model* katar = ::devices::by_id("corsair/katar-pro")) {
        samples.insert(samples.begin() + 1, sample(*katar, ""));
    }
    if (what == "detect-none") {
        samples.clear();
    }
    call_once([&] {
        if (what == "detect-search") {
            open_searching();
            return;
        }
        open_detect(samples);
        if (!view.detect) {
            return;
        }
        if (what == "detect-list") {
            show_list(*view.detect);
        } else if (what == "detect-pick") {
            pick_found(*view.detect, 0);
        } else if (what == "detect-refetch") {
            view.detect->refetching = true;
        }
    });
}
#endif

// ---- new mouse ----

// Lists the connected mice off the UI thread; `on_scan` gets them.
// Enumeration opens every HID collection, which takes seconds: it is
// never done on the UI thread, where the window would stop answering.
void Controller::scan() {
    if (scanning || removed) {
        return;
    }
    scanning = true;
    std::thread([] {
        auto found = ::hid_link::list_mice();
        post([found = std::move(found)](Controller& c) { c.on_scan(found); });
    }).detach();
}

// Keeps the mouse list the controller works from: offers a catalogue
// mouse connected since the last scan, drops the banner when its mouse
// is unplugged again, and re-fills an open detect dialog.
void Controller::on_scan(std::vector<DeviceInfo> found) {
    scanning = false;
    std::vector<std::string> keys;
    for (const DeviceInfo& d : found) {
        keys.push_back(mouse_key(d));
    }
    if (offer && !contains(keys, mouse_key(*offer))) {
        close_offer();
    }
    // A dialog waiting for an answer – still looking for mice, or showing
    // the last list while a scan runs – takes it even when the list is
    // the same as the one it opened with.
    const bool waiting = view.detect && (view.detect->refetching || view.detect->step == DetectStep::Searching);
    if (waiting || found != mice) {
        mice = found;
        refresh_detect(found);
    }
    std::optional<std::vector<std::string>> last = std::exchange(seen, std::move(keys));
    if (!last) {
        return;
    }
    if (auto_switch(found, std::span<const std::string>(*last))) {
        return;
    }
    const DeviceInfo* fresh = new_mouse(found, *last, device_id(cfg), cfg.ignored_mice);
    if (fresh != nullptr) {
        offer_mouse(*fresh);
    }
}

// Banner in the window; a system notification while it is hidden
// (a click on it opens the window with the banner).
void Controller::offer_mouse(DeviceInfo d) {
    std::optional<Banner> banner = banner_of(d);
    if (!banner) {
        return;
    }
    if (!visible) {
        const std::string what = banner->name + " (" + banner->badge + ")";
        window::notify(tr(T::NewMouseTitle), fill(tr(T::NewMouseTip), {what}));
    }
    view.banner = std::move(banner);
    offer = std::move(d);
    window::invalidate();
}

void Controller::close_offer() {
    offer = std::nullopt;
    view.banner = std::nullopt;
    window::invalidate();
}

// "Switch": the same as picking the mouse in the detect dialog.
void Controller::switch_to_offer() {
    if (!offer) {
        return;
    }
    DeviceInfo d = std::move(*offer);
    offer = std::nullopt;
    close_offer();
    view.detect = std::nullopt;
    std::string choice = offer_choice(d);
    const std::pair<uint16_t, uint16_t> usb{d.vid, d.pid};
    // No-driver models are found among the detected mice.
    if (std::ranges::find(mice, d) == mice.end()) {
        mice.push_back(std::move(d));
    }
    apply_device(std::move(choice), usb);
}

// "Not now": this mouse is never offered again.
void Controller::ignore_offer() {
    if (!offer) {
        return;
    }
    const DeviceInfo d = std::move(*offer);
    offer = std::nullopt;
    close_offer();
    ignore_mouse(cfg, d);
    ::store::save_config(cfg);
}

// "Change mouse" answers the click at once and starts a fresh scan:
// listing the mice takes longer than the window may wait for an answer,
// so it never runs inside the click handler. A session that has already
// read a list (`seen`) shows it right away and says the newer one is on
// its way; before that the dialog says it is looking for mice.
void Controller::open_detect_scan() {
    if (seen) {
        open_refetching();
    } else {
        open_searching();
    }
    scan();
}

// The dialog with the mice of the last scan, marked as the last list
// while `scan` brings the new one.
void Controller::open_refetching() {
    open_detect(mice);
    if (view.detect) {
        view.detect->refetching = true;
    }
}

// The dialog for the mice that are still being listed on their thread.
void Controller::open_searching() {
    view.detect = searching_state(device_id(cfg));
    view.focus = std::nullopt;
    window::invalidate();
}

// A scan found other mice while the dialog is open; a closed dialog
// needs nothing.
void Controller::refresh_detect(std::span<const DeviceInfo> found) {
    // Demo mice are made up: a real listing must not replace them.
    if (!view.detect || ::platform::demo()) {
        return;
    }
    const std::string reported = ident ? ident->name : std::string();
    merge_detect(*view.detect, found, device_id(cfg), cfg.device_usb, reported);
    window::invalidate();
}

void Controller::open_detect(std::vector<DeviceInfo> found) {
    mice = found;
    const std::string_view reported = ident ? std::string_view(ident->name) : std::string_view();
    view.detect = detect_state(found, device_id(cfg), cfg.device_usb, reported);
    view.focus = std::nullopt;
    window::invalidate();
}

// A click in the detect dialog: model, brand, detected mouse, or a
// step change ("My mouse isn't listed", "Back").
void Controller::detect_pick(Act a) {
    if (!view.detect) {
        return;
    }
    Detect& d = *view.detect;
    d.keys = false;
    if (const auto* sel = std::get_if<act::DetectSel>(&a)) {
        pick_model(d, sel->index);
    } else if (const auto* brand = std::get_if<act::DetectBrand>(&a)) {
        pick_brand(d, brand->index);
    } else if (const auto* found = std::get_if<act::DetectFound>(&a)) {
        pick_found(d, found->index);
    } else if (std::holds_alternative<act::DetectList>(a)) {
        show_list(d);
    } else {
        step_back(d);
    }
    // A step change drops the focused element with its step.
    if (std::holds_alternative<act::DetectList>(a) || std::holds_alternative<act::DetectBack>(a)) {
        view.focus = std::nullopt;
    }
}

// "Use": stays open while step 1 has no pick (Enter).
void Controller::choose_device() {
    std::optional<Choice> choice = view.detect ? detect_choice(*view.detect) : std::nullopt;
    if (!choice) {
        return;
    }
    view.detect = std::nullopt;
    apply_device(std::move(choice->first), choice->second);
}

// Cancel or Esc: nothing changes, except that the first-run question
// counts as answered with "other mouse". A dialog that was still looking
// for mice leaves the question to the list that is on its way.
void Controller::cancel_detect() {
    if (!view.detect) {
        return;
    }
    const DetectStep step = view.detect->step;
    view.detect = std::nullopt;
    if (const auto id = cancel_choice(step, device_id(cfg))) {
        apply_device(std::string(*id), std::nullopt);
    }
}

// Stores the chosen mouse (and which detected device, if picked from
// the detected ones) and points the driver at it.
void Controller::apply_device(std::string choice, std::optional<std::pair<uint16_t, uint16_t>> usb) {
    end_rename();
    switch_device(cfg, undo_, std::move(choice), usb);
    // The mouse has its own profiles; its active one was sent to it
    // when it was last used, so nothing is sent now.
    bind_profiles(cfg);
    view.buttons = cfg.buttons;
    view.macros = cfg.macros;
    hide_toast();
    ::store::save_config(cfg);

    // New driver: forget what the previous one reported.
    retarget(target_of(device_id(cfg)));
    status = std::nullopt;
    ident = std::nullopt;
    device_info = std::nullopt;
    basic_online = false;
    const Caps caps = caps_of(device_id(cfg));
    view.caps = caps;
    view.layout = layout_of(device_id(cfg));
    forget_mouse(view, caps);
    retarget_bluetooth();

    view.device_name = device_name(device_id(cfg));
    stats.set_vendor(stats_vendor(device_id(cfg)));
    if (!::view::page_visible(view.page, view.caps)) {
        view.page = Page::Overview;
    }
    sync_profiles();
    refresh_device();
}

// A remembered mouse was connected, or the chosen one is gone and a
// remembered one is there: it becomes the chosen mouse. Not while the
// user is choosing a mouse or reading one for a report. `true` if it
// switched.
bool Controller::auto_switch(std::span<const DeviceInfo> found, std::optional<std::span<const std::string>> last) {
    if (view.detect || wizard || ::platform::demo()) {
        return false;
    }
    const KnownMouse* known = remembered(found, last, cfg);
    if (known == nullptr) {
        return false;
    }
    const KnownMouse k = *known;
    ::log_::log("remembered mouse %s %s: switching", usb_id(k.usb).c_str(), k.device.c_str());
    close_offer();
    apply_device(k.device, k.usb);
    show_toast(fill(tr(T::SwitchedTo), {view.device_name}), std::nullopt);
    return true;
}

// Rows of the Device page from the catalogue, USB identity and status.
void Controller::refresh_device() {
    // "Other mouse": count only that mouse, not every mouse connected,
    // and show the name it reports.
    if (model_of(device_id(cfg)) == nullptr) {
        const DeviceInfo* info = chosen_detected();
        stats.set_vendor(info != nullptr ? std::optional<uint16_t>(info->vid) : std::nullopt);
        view.device_name = other_name(info);
    }
    view.device = device_view();
    window::invalidate();
}

// What the Mouse tab is built from.
MouseFacts Controller::facts() const {
    const Model* model = model_of(device_id(cfg));
    // With a driver: the opened interface; otherwise the detected entry.
    std::optional<DeviceInfo> info;
    if (model != nullptr && model->family != Family::NoDriver) {
        info = device_info;
    } else if (const DeviceInfo* d = chosen_detected()) {
        info = *d;
    }
    return MouseFacts{.model = model, .info = std::move(info), .ident = ident, .status = status, .name = view.device_name, .connected = view.connected};
}

DeviceView Controller::device_view() const {
    return device_rows(facts());
}

// ---- "help add your mouse" ----

// Lists the connected mice off the UI thread; `on_report_mice` gets them.
void Controller::open_report() {
    close_report();
    wizard = Wizard{};
    view.report = report_view(ReportStep::Finding);
    std::thread([] {
        auto devices = ::hid_link::mouse_devices();
        post([devices = std::move(devices)](Controller& c) { c.on_report_mice(devices); });
    }).detach();
}

// Pick list; the mouse in use preselected.
void Controller::on_report_mice(std::vector<HidDevice> devices) {
    std::optional<std::pair<uint16_t, uint16_t>> current;
    if (device_info) {
        current = std::pair{device_info->vid, device_info->pid};
    }
    if (!wizard || !view.report) {
        return;
    }
    ReportView& r = *view.report;
    if (r.step != ReportStep::Finding) {
        return;
    }
    r.rows.clear();
    r.sel = 0;
    for (size_t i = 0; i < devices.size(); i++) {
        r.rows.push_back(pick_row(devices[i], current));
    }
    const auto it = std::ranges::find_if(devices, [&](const HidDevice& d) { return current == std::pair{d.info.vid, d.info.pid}; });
    r.sel = it == devices.end() ? 0 : static_cast<size_t>(it - devices.begin());
    r.step = ReportStep::Pick;
    wizard->devices = std::move(devices);
    window::invalidate();
}

// Read-only probe of the picked mouse on the mouse thread.
void Controller::read_report() {
    if (!wizard || !view.report) {
        return;
    }
    ReportView& r = *view.report;
    if (r.sel >= wizard->devices.size()) {
        return;
    }
    const DeviceInfo& d = wizard->devices[r.sel].info;
    r.step = ReportStep::Reading;
    Pick probe_pick{.vid = d.vid, .pids = {d.pid}};
    mouse.send(::mouse::command::Probe{probe_targets(d.vid), std::move(probe_pick)});
}

// Probe results; a late answer for an earlier pick is dropped.
void Controller::on_probe(const Pick& probe_pick, std::vector<Probe> probes) {
    if (!view.report || view.report->step != ReportStep::Reading) {
        return;
    }
    const size_t sel = view.report->sel;
    if (!wizard) {
        return;
    }
    Wizard& w = *wizard;
    const bool asked = sel < w.devices.size() && probe_pick.vid == w.devices[sel].info.vid && probe_pick.pids.size() == 1 &&
                       probe_pick.pids[0] == w.devices[sel].info.pid;
    if (!asked) {
        return;
    }
    w.probes = std::move(probes);
    render_report();
    window::invalidate();
}

// Report text (English) and the result step.
void Controller::render_report() {
    const std::string os = ::platform::os_version();
    const size_t sel = view.report ? view.report->sel : 0;
    if (!wizard || sel >= wizard->devices.size()) {
        return;
    }
    const DeviceInfo info = wizard->devices[sel].info;
    bool checkable = can_check(info);
    Wizard& w = *wizard;
    const HidDevice& dev = w.devices[sel];
    const report::Input input{.dev = dev, .probes = w.probes, .checks = w.checks, .os = os};
    std::string text = ::i18n::with_lang(Lang::En, [&] { return report::text(input); });
    std::vector<std::string> lines = ::view::report_lines(text);
    checkable = checkable && w.checks.empty();
    w.text = std::move(text);
    if (!view.report) {
        return;
    }
    ReportView& r = *view.report;
    r.lines = std::move(lines);
    r.top = 0;
    r.step = ReportStep::Result;
    r.can_check = checkable;
    r.check = std::nullopt;
    // A new text (the checks added their results) can be sent again.
    r.sending = Sending::Ready;
}

// Guided checks: the mouse in use, driven by a driver not yet
// verified, with at least one value that can be checked.
bool Controller::can_check(const DeviceInfo& d) const {
    const Model* m = model_of(device_id(cfg));
    if (m == nullptr) {
        return false;
    }
    const bool same = device_info && device_info->vid == d.vid && device_info->pid == d.pid;
    const bool drivable = ::devices::family::has_driver(m->family) && m->support != Support::Full && basic_online && same;
    return drivable && Verify::new_(check_start()).has_value();
}

// What the checks start from: the last reading and abilities.
Start Controller::check_start() const {
    const BasicView& b = view.basic;
    const std::optional<uint8_t> battery = view.has_battery ? std::optional<uint8_t>(view.battery) : std::nullopt;
    return Start{.dpi = b.dpi, .values = b.values, .rate = b.rate, .rates = b.rates, .battery = battery};
}

void Controller::copy_report() {
    if (!wizard) {
        return;
    }
    const std::string text = wizard->text;
    if (window::set_clipboard(text)) {
        report_note(tr(T::Copied));
    }
}

// New-issue page with the report, or copied for pasting when too long.
void Controller::open_issue() {
    const size_t sel = view.report ? view.report->sel : 0;
    if (!wizard || sel >= wizard->devices.size()) {
        return;
    }
    const HidDevice& dev = wizard->devices[sel];
    const std::string text = wizard->text;
    const report::Issue issue = report::issue(NEW_ISSUE_URL, report::title(report::public_(dev.info)), text);
    if (const auto* full = std::get_if<report::issue_::Prefilled>(&issue)) {
        ::platform::open_url(full->url);
        report_note(tr(T::OpenedInBrowser));
        return;
    }
    const auto& paste = util::must(std::get_if<report::issue_::Paste>(&issue));
    window::set_clipboard(text);
    ::platform::open_url(paste.url);
    report_note(tr(T::ReportPasteNote));
}

void Controller::report_note(std::string_view note) {
    if (view.report) {
        view.report->note = std::string(note);
        view.report->note_bad = false;
    }
}

// The diagnostic log in the report view: read first, then copy or send.
void Controller::show_log() {
    view.dialog = std::nullopt;
    close_report();
    std::string text = ::log_::text();
    ReportView r = report_view(ReportStep::Result);
    r.kind = ReportKind::Log;
    r.lines = ::view::report_lines(text);
    // The newest lines are what the notice is about.
    r.top = util::saturating_sub(r.lines.size(), ::view::REPORT_ROWS);
    Wizard w{};
    w.text = std::move(text);
    wizard = std::move(w);
    view.report = std::move(r);
}

// "Send": the text as shown goes to the developers, off the UI thread.
void Controller::send_report() {
    if (!wizard || !view.report) {
        return;
    }
    Wizard& w = *wizard;
    ReportView& r = *view.report;
    if (r.sending != Sending::Ready || send_busy) {
        return;
    }
    send_seq += 1;
    const uint64_t seq = send_seq;
    send_busy = true;
    w.send = seq;
    const ::feedback::Kind kind = r.kind == ReportKind::Mouse ? ::feedback::Kind::Mouse : ::feedback::Kind::Log;
    r.sending = Sending::Busy;
    r.note = std::string(tr(T::Sending));
    r.note_bad = false;

    std::thread([kind, seq, text = w.text] {
        std::expected<std::string, ::feedback::Fail> sent = ::feedback::send(kind, text);
        post([seq, sent = std::move(sent)](Controller& c) { c.on_sent(seq, sent); });
    }).detach();
}

namespace {

// Rust `{e:?}` of a send failure, for the log.
std::string fail_name(const ::feedback::Fail& e) {
    return std::visit(util::overloaded{
                          [](const ::feedback::fail::TooLarge&) { return std::string("TooLarge"); },
                          [](const ::feedback::fail::Network&) { return std::string("Network"); },
                          [](const ::feedback::fail::Refused& f) { return "Refused(" + std::to_string(f._0) + ")"; },
                          [](const ::feedback::fail::BadReply&) { return std::string("BadReply"); },
                      },
                      static_cast<const ::feedback::Fail::variant&>(e));
}

} // namespace

// The service's answer to send number `seq`: the report id to quote
// (also in the log, should the dialog be gone), or a failure.
void Controller::on_sent(uint64_t seq, std::expected<std::string, ::feedback::Fail> sent) {
    send_busy = false;
    if (sent) {
        ::log_::log("report sent: %s", sent->c_str());
    } else {
        ::log_::log("report not sent: %s", fail_name(sent.error()).c_str());
    }

    // The dialog it was sent from was closed (or is another one by
    // now): the answer still reaches the user.
    const bool same = wizard && wizard->send == seq;
    if (!view.report || !same) {
        std::string note = sent ? fill(tr(T::Sent), {*sent}) : std::string(tr(T::SendFailed));
        show_toast(std::move(note), std::nullopt);
        return;
    }
    ReportView& r = *view.report;
    if (sent) {
        r.sending = Sending::Done;
        r.sent = std::move(*sent);
        r.note.clear();
        r.note_bad = false;
    } else {
        r.sending = Sending::Ready;
        r.note = std::string(tr(T::SendFailed));
        r.note_bad = true;
    }
    window::invalidate();
}

void Controller::copy_report_id() {
    if (!view.report || !view.report->sent) {
        return;
    }
    const std::string id = *view.report->sent;
    if (window::set_clipboard(id)) {
        report_note(tr(T::Copied));
    }
}

// First check: its setting is changed now.
void Controller::start_checks() {
    const Start start = check_start();
    std::optional<Verify> v = Verify::new_(start);
    if (!wizard || !v) {
        return;
    }
    MouseKnobs knobs(mouse);
    v->begin(knobs);
    wizard->verify = std::move(v);
    if (view.report) {
        view.report->step = ReportStep::Check;
        view.report->note.clear();
    }
    sync_check();
}

void Controller::answer_check(Answer a) {
    const std::optional<uint32_t> measured = stats.measured_hz();
    if (!wizard || !wizard->verify) {
        return;
    }
    Verify& v = *wizard->verify;
    MouseKnobs knobs(mouse);
    v.answer(a, measured, knobs);
    if (v.current()) {
        sync_check();
        return;
    }
    finish_checks();
}

// Cancel, Esc, close or hide: every changed setting is put back.
void Controller::cancel_checks() {
    if (!wizard || !wizard->verify) {
        return;
    }
    MouseKnobs knobs(mouse);
    wizard->verify->cancel(knobs);
    finish_checks();
}

// Results go into the report.
void Controller::finish_checks() {
    if (!wizard || !wizard->verify) {
        return;
    }
    const Verify v = std::move(*wizard->verify);
    wizard->verify = std::nullopt;
    const auto done = v.lines();
    wizard->checks.assign(done.begin(), done.end());
    const Start& s = v.start();
    restore = Restore{.dpi = s.dpi, .rate = s.rate, .tries = RESTORE_TRIES};
    render_report();
    report_note(tr(T::ChecksDone));
}

// Re-sends what the checks changed until the mouse reports it back.
void Controller::check_restore(std::optional<uint32_t> dpi, std::optional<uint32_t> rate) {
    if (!restore) {
        return;
    }
    Restore& r = *restore;
    std::vector<Command> cmds = restore_cmds(r, dpi, rate);
    r.tries = util::saturating_sub(r.tries, uint8_t{1});
    if (cmds.empty() || r.tries == 0) {
        restore = std::nullopt;
    }
    for (Command& c : cmds) {
        mouse.send(std::move(c));
    }
}

void Controller::close_report() {
    cancel_checks();
    wizard = std::nullopt;
    view.report = std::nullopt;
}

// The open check as shown; the rate check's measured value is live.
void Controller::sync_check() {
    const std::optional<uint32_t> measured = stats.measured_hz();
    if (!wizard || !wizard->verify) {
        return;
    }
    const Verify& v = *wizard->verify;
    const std::optional<Check> c = v.current();
    if (!c) {
        return;
    }
    CheckView check = check_view(v, *c, measured);
    if (view.report) {
        view.report->check = std::move(check);
    }
    window::invalidate();
}

// ---- buttons ----

// Applies a new layout; refused if no button would stay a left click.
void Controller::set_buttons(std::array<Action, ::protocol::BUTTON_COUNT> buttons) {
    const bool pending = undo_.has_value();
    if (store_layout(cfg, undo_, buttons) == Layout::Refused) {
        view.notice = tr(T::NeedLeft);
        return;
    }
    if (pending) {
        hide_toast();
    }
    view.notice.clear();
    view.buttons = buttons;
    send_setting(::mouse::command::SetButtons{cfg.buttons, cfg.macros});
    ::store::save_config(cfg);
    sync_profiles();
}

void Controller::assign(Action action) {
    if (!view.picker) {
        return;
    }
    const Picker p = *view.picker;
    view.picker = std::nullopt;
    auto b = cfg.buttons;
    b[p.button] = action;
    set_buttons(b);
}

// "Reset all buttons": done at once, undoable from the toast.
void Controller::reset_buttons() {
    std::optional<Undo> u = reset_layout(cfg);
    if (!u) {
        return;
    }
    set_buttons(cfg.buttons);
    show_toast(std::string(tr(T::ToastReset)), std::move(u));
}

void Controller::clear_selected_macro() {
    view.recording = false;
    const size_t sel = view.macro_sel;
    std::optional<Undo> u = clear_macro(cfg, sel);
    if (!u) {
        return;
    }
    macros_changed();
    show_toast(fill(tr(T::ToastCleared), {std::to_string(sel + 1)}), std::move(u));
}

// Macros tab: plays the selected macro on button `b`; keeps the
// playback mode if the button already plays it.
void Controller::assign_macro(size_t b) {
    view.dialog = std::nullopt;
    const size_t sel = view.macro_sel;
    const auto before = cfg.buttons;
    if (b >= before.size()) {
        return;
    }
    const Action current = before[b];
    ::protocol::MacroMode mode = ::protocol::macro_mode::Times{1};
    if (const auto* m = std::get_if<::protocol::action::Macro>(&current); m != nullptr && m->index == sel) {
        mode = m->mode;
    }
    auto next = before;
    next[b] = ::protocol::action::Macro{.index = sel, .mode = mode};
    set_buttons(next);

    // Refused (e.g. the last left click): the notice is on the Buttons tab.
    if (cfg.buttons != next) {
        view.page = Page::Buttons;
        return;
    }
    const std::string name = fill(tr(T::ActMacro), {std::to_string(sel + 1)});
    std::string text = name + " → " + std::string(::view::button_name(b));
    show_toast(std::move(text), undo::Buttons{before});
}

// Reverts the last destructive action while its toast shows.
bool Controller::undo() {
    const Cover cover = modal() ? Cover::Modal : Cover::Free;
    const std::optional<Resend> resend = ctrl_z(cfg, undo_, cover);
    if (!resend) {
        return false;
    }
    switch (*resend) {
    case Resend::Buttons:
        set_buttons(cfg.buttons);
        break;
    case Resend::Macros:
        macros_changed();
        break;
    case Resend::Layout:
        layout_changed();
        break;
    }
    hide_toast();
    return true;
}

// A later edit makes the pending undo stale: drop it with its toast.
void Controller::drop_undo() {
    if (undo_) {
        hide_toast();
    }
}

void Controller::show_toast(std::string text, std::optional<Undo> u) {
    view.toast = Toast{.text = std::move(text), .undo = u.has_value()};
    undo_ = std::move(u);
    window::set_timer(TIMER_TOAST, TOAST_MS);
    window::invalidate();
}

void Controller::hide_toast() {
    window::kill_timer(TIMER_TOAST);
    view.toast = std::nullopt;
    undo_ = std::nullopt;
    window::invalidate();
}

// Puts the command installing the udev rule on the clipboard.
void Controller::copy_command() {
    const auto dir = ::store::data_dir();
    const std::optional<std::string> cmd = dir ? hid::grant_command(*dir) : std::nullopt;
    if (!cmd) {
        return;
    }
    if (window::set_clipboard(*cmd)) {
        show_toast(std::string(tr(T::Copied)), std::nullopt);
    }
}

// Puts the Mouse tab's facts on the clipboard for a bug report.
void Controller::copy_diagnostics() {
    // English for public issues, whatever the UI language.
    const std::string text = ::i18n::with_lang(Lang::En, [&] {
        const DeviceView d = device_view();
        return support_text(d.rows, d.status, ::platform::os_version());
    });
    if (window::set_clipboard(text)) {
        show_toast(std::string(tr(T::Copied)), std::nullopt);
    }
}

// ---- sync chip ----

// A setting goes to the mouse: "Waiting for mouse…" until it answers.
void Controller::send_setting(Command cmd) {
    mouse.send(std::move(cmd));
    view.sync = ::view::sync::Waiting{};
    saved_at = std::nullopt;
}

// The mouse answered after a change: "Saved to mouse", then fade.
void Controller::mark_saved() {
    if (!std::holds_alternative<::view::sync::Waiting>(view.sync)) {
        return;
    }
    saved_at = std::chrono::steady_clock::now();
    view.sync = ::view::sync::Saved{OPAQUE};
    window::set_timer(TIMER_FADE, FADE_TICK_MS);
}

// Recording dot breathes while recording; the timer stops with it.
void Controller::pulse() {
    if (!view.recording) {
        window::kill_timer(TIMER_PULSE);
        return;
    }
    view.pulse = pulse_alpha(std::chrono::duration_cast<Duration>(std::chrono::steady_clock::now() - rec_start));
    window::invalidate();
}

void Controller::fade_sync() {
    std::optional<uint8_t> alpha;
    if (saved_at) {
        alpha = fade_alpha(std::chrono::duration_cast<Duration>(std::chrono::steady_clock::now() - *saved_at));
    }
    const bool saved = std::holds_alternative<::view::sync::Saved>(view.sync);
    if (alpha && saved) {
        view.sync = ::view::sync::Saved{*alpha};
    } else {
        window::kill_timer(TIMER_FADE);
        if (saved) {
            view.sync = ::view::sync::Hidden{};
        }
    }
    window::invalidate();
}

void Controller::edit_picker(Act a) {
    if (!view.picker) {
        return;
    }
    Picker& p = *view.picker;
    if (const auto* t = std::get_if<act::PickTab>(&a)) {
        p.tab = t->tab;
        p.capturing = false;
        p.chosen = std::nullopt;
    } else if (const auto* action = std::get_if<act::PickAction>(&a)) {
        p.chosen = action->action;
    } else if (const auto* m = std::get_if<act::PickMod>(&a)) {
        p.mods ^= m->bit;
    } else if (std::holds_alternative<act::PickCapture>(a)) {
        p.capturing = true;
        p.held = 0;
    } else if (const auto* interval = std::get_if<act::PickInterval>(&a)) {
        p.interval = interval->value;
    } else if (const auto* loops = std::get_if<act::PickLoops>(&a)) {
        p.loops = loops->value;
    } else if (const auto* macro = std::get_if<act::PickMacro>(&a)) {
        p.macro_index = macro->index;
    } else if (const auto* mode = std::get_if<act::PickMode>(&a)) {
        p.mode = mode->mode;
    }
}

// Keyboard: shortcut capture in the picker, macro recording, then
// navigation (Tab, Enter, Esc, Ctrl+1..6, Ctrl+, Ctrl+Z).
bool Controller::on_key(KeyEvent k) {
    if (view.picker && view.picker->capturing) {
        Picker& p = *view.picker;
        // Modifiers alone don't end the capture; the next real key does.
        // Modifiers pressed with it win; with none, the chips stay as set.
        const std::optional<uint8_t> bits = ::keys::macro_mod_of(k.vk, k.extended);
        if (bits && k.down) {
            p.held |= shortcut_mod(*bits);
        } else if (!bits && k.down) {
            if (const auto usage = ::keys::hid_of(k.vk)) {
                const Mods m = window::modifiers();
                const auto bit = [](bool on, uint8_t b) { return on ? b : uint8_t{0}; };
                const auto live = static_cast<uint8_t>(bit(m.ctrl, ::protocol::MOD_CTRL) | bit(m.shift, ::protocol::MOD_SHIFT) |
                                                       bit(m.alt, ::protocol::MOD_ALT) | bit(m.win, ::protocol::MOD_WIN));
                if ((p.held | live) != 0) {
                    p.mods = static_cast<uint8_t>(p.held | live);
                }
                p.key = usage;
                p.capturing = false;
            }
        }
        window::invalidate();
        return true;
    }

    if (view.recording) {
        constexpr uint16_t VK_F4 = 0x73;
        if (k.vk == VK_F4 && window::modifiers().alt) {
            stop_recording();
            return false;
        }
        if (!k.repeat) {
            record_key(k);
        }
        return true;
    }

    if (!k.down) {
        return false;
    }
    const bool used = on_key_down(k.vk, window::modifiers());
    if (used) {
        window::invalidate();
    }
    return used;
}

bool Controller::on_key_down(uint16_t vk, Mods m) {
    constexpr uint16_t VK_F10 = 0x79;
    constexpr uint16_t VK_DIGIT_1 = 0x31;
    constexpr uint16_t VK_DIGIT_9 = 0x39;
    const bool bare = !(m.ctrl || m.alt || m.shift || m.win);
    // A profile name being typed takes every key.
    if (rename_key(vk, m)) {
        return true;
    }
    // The attached edition's page: its input field takes the keys.
    if (view.page == Page::Overlay && !modal()) {
        const ::edition::Key key{.vk = vk, .ctrl = m.ctrl, .shift = m.shift, .alt = m.alt};
        if (::edition::with([key](::edition::Edition& e) { return e.key(key); }) == ::edition::Used::Yes) {
            return true;
        }
    }
    // F10 switches between the graphical and the text mode.
    if (vk == VK_F10 && bare && !modal()) {
        on_act(act::ToggleTui{});
        return true;
    }
    // Text mode: the digits are the menu.
    if (view.tui && bare && !modal() && vk >= VK_DIGIT_1 && vk <= VK_DIGIT_9) {
        if (const std::optional<Page> page = ::view::page_of_key(view, static_cast<size_t>(vk - VK_DIGIT_1) + 1)) {
            on_act(act::Nav{*page});
            return true;
        }
    }
    // The report's pick list and text take the arrow keys.
    if (view.report) {
        if (vk == VK_UP || vk == VK_DOWN || vk == VK_PRIOR || vk == VK_NEXT) {
            return report_key(*view.report, vk);
        }
    }
    // The detect dialog's lists take the arrow keys and Tab.
    if (view.detect && !view.ask_setup) {
        const bool arrows = vk == VK_UP || vk == VK_DOWN || vk == VK_LEFT || vk == VK_RIGHT || vk == VK_TAB;
        if (arrows && detect_key(*view.detect, vk)) {
            return true;
        }
    }
    const Cover cover = modal() ? Cover::Modal : Cover::Free;
    const Key k = key_action(vk, m, view.focus, acts, view.caps, cover);
    return std::visit(util::overloaded{
                          [&](const key::Close&) { return close_top(); },
                          [&](const key::Focus& f) {
                              view.focus = next_focus(acts, view.focus, f.step);
                              return true;
                          },
                          [&](const key::Press& p) {
                              on_act(p.act);
                              return true;
                          },
                          [&](const key::Default&) { return press_default(); },
                          [&](const key::Nudge& n) { return nudge(n.step); },
                          [&](const key::Undo&) { return undo(); },
                          [&](const key::Page& p) {
                              on_act(act::Nav{p.page});
                              return true;
                          },
                          [](const key::Ignore&) { return false; },
                      },
                      k);
}

// A dialog or picker covers the page.
bool Controller::modal() const {
    return view.ask_setup || view.detect || view.picker || view.dialog || view.report;
}

// Esc: closes the topmost dialog without side effects.
bool Controller::close_top() {
    if (view.ask_setup) {
        return false;
    }
    // An open list closes before anything under it.
    if (std::exchange(view.lang_menu, false)) {
        return true;
    }
    const bool checking = wizard && wizard->verify;
    bool closed = false;
    if (checking) {
        // Esc during the checks ends them; the report and its results stay.
        cancel_checks();
        closed = true;
    } else if (view.report) {
        // On top of the detect dialog when opened from it.
        close_report();
        closed = true;
    } else if (view.detect) {
        // Step 2 goes back to the detected mice first.
        if (!step_back(*view.detect)) {
            cancel_detect();
        }
        closed = true;
    } else if (view.picker) {
        view.picker = std::nullopt;
        closed = true;
    } else if (view.dialog) {
        view.dialog = std::nullopt;
        closed = true;
    }
    // Whatever closed, its focused element went with it.
    const bool had_focus = view.focus.has_value();
    view.focus = std::nullopt;
    return had_focus || closed;
}

// Enter with nothing focused: the open dialog's main button.
bool Controller::press_default() {
    const std::optional<ReportStep> step = view.report.transform([](const ReportView& r) { return r.step; });
    Act a = act::ReportRead{};
    if (step == ReportStep::Pick) {
        a = act::ReportRead{};
    } else if (step) {
        return false;
    } else if (view.detect && !view.ask_setup) {
        a = act::DetectUse{};
    } else if (view.picker && view.picker->built()) {
        a = act::PickApply{};
    } else {
        return false;
    }
    on_act(a);
    return true;
}

// Left / Right on a focused slider: one step.
bool Controller::nudge(Step step) {
    const auto delta = [&](size_t i, size_t n) {
        return step == Step::Next ? std::min(i + 1, util::saturating_sub(n, size_t{1})) : util::saturating_sub(i, size_t{1});
    };
    const std::optional<Act> f = focused(view.focus, acts);
    if (!f) {
        return false;
    }
    if (const auto* slider = std::get_if<act::Slider>(&*f)) {
        const size_t i = slider->index;
        if (i >= view.stages.size()) {
            return false;
        }
        set_stage(i, delta(view.stages[i].index, view.steps));
        return true;
    }
    if (std::holds_alternative<act::BasicDpi>(*f)) {
        const std::vector<uint32_t>& vals = view.basic.values;
        size_t cur = 0;
        if (view.basic.dpi) {
            const auto it = std::ranges::find_if(vals, [&](uint32_t x) { return x >= *view.basic.dpi; });
            cur = it == vals.end() ? 0 : static_cast<size_t>(it - vals.begin());
        }
        drag_basic_dpi(delta(cur, vals.size()), Phase::Done);
        return true;
    }
    return false;
}

void Controller::record_key(KeyEvent k) {
    const ::protocol::Edge edge = k.down ? ::protocol::Edge::Down : ::protocol::Edge::Up;
    std::optional<::protocol::Ev> ev;
    if (const auto bit = ::keys::macro_mod_of(k.vk, k.extended)) {
        ev = ::protocol::ev::Mods{*bit, edge};
    } else if (const auto usage = ::keys::hid_of(k.vk)) {
        ev = ::protocol::ev::Key{*usage, edge};
    } else {
        return;
    }

    const Instant now = std::chrono::steady_clock::now();
    uint16_t gap = 0;
    if (const auto* fixed = std::get_if<::view::delay_mode::Fixed>(&view.delay_mode)) {
        gap = fixed->ms;
    } else if (last_step) {
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - *last_step).count();
        gap = static_cast<uint16_t>(std::min<long long>(ms, ::protocol::DELAY_MAX_MS));
    }
    last_step = now;

    std::vector<MacroEvent>& m = cfg.macros[view.macro_sel];
    if (m.size() >= ::protocol::MACRO_MAX_EVENTS) {
        stop_recording();
        return;
    }
    // The delay belongs to the step before the gap.
    if (!m.empty()) {
        m.back().delay_ms = gap;
    }
    m.push_back(MacroEvent{.ev = *ev, .delay_ms = 0});
    view.macros = cfg.macros;
    window::invalidate();
}

void Controller::stop_recording() {
    if (!view.recording) {
        return;
    }
    view.recording = false;
    const size_t sel = view.macro_sel;
    const auto* fixed = std::get_if<::view::delay_mode::Fixed>(&view.delay_mode);
    if (fixed != nullptr && !cfg.macros[sel].empty()) {
        cfg.macros[sel].back().delay_ms = fixed->ms;
    }
    // Keys still down (focus lost, Alt+Tab…) get a release so the mouse never holds them.
    cfg.macros[sel] = ::protocol::balance(std::exchange(cfg.macros[sel], {}));
    macros_changed();
}

// Saves macros and re-sends the buttons when a macro is in use.
void Controller::macros_changed() {
    drop_undo();
    view.macros = cfg.macros;
    ::store::save_config(cfg);
    sync_profiles();
    const bool in_use = std::ranges::any_of(cfg.buttons, [](const Action& a) { return std::holds_alternative<::protocol::action::Macro>(a); });
    if (in_use) {
        send_setting(::mouse::command::SetButtons{cfg.buttons, cfg.macros});
    }
}

// ---- lighting ----

void Controller::edit_lighting(Act a) {
    ::protocol::Lighting& l = cfg.lighting;
    const auto& effects = ::protocol::effect::ALL;
    const auto& palette = ::view::PALETTE;
    if (const auto* e = std::get_if<act::Effect>(&a)) {
        l.effect = effects[std::min(e->index, effects.size() - 1)];
    } else if (const auto* b = std::get_if<act::Brightness>(&a)) {
        l.brightness = b->value;
    } else if (const auto* sp = std::get_if<act::Speed>(&a)) {
        l.speed = sp->value;
    } else if (const auto* d = std::get_if<act::Direction>(&a)) {
        l.direction = d->direction;
    } else if (const auto* s = std::get_if<act::Steady>(&a)) {
        l.steady = palette[std::min(s->index, palette.size() - 1)];
    } else if (const auto* br = std::get_if<act::Breath>(&a)) {
        // Toggle; keep at least one color and at most the firmware limit.
        const uint32_t c = palette[std::min(br->index, palette.size() - 1)];
        const auto it = std::ranges::find(l.breathing, c);
        if (it != l.breathing.end() && l.breathing.size() > 1) {
            l.breathing.erase(it);
        } else if (it == l.breathing.end() && l.breathing.size() < ::protocol::BREATHING_MAX) {
            l.breathing.push_back(c);
        } else {
            return;
        }
    } else {
        return;
    }
    view.lighting = cfg.lighting;
    send_setting(::mouse::command::SetLighting{cfg.lighting});
    ::store::save_config(cfg);
}

void Controller::push_power() {
    view.power = cfg.power;
    send_setting(::mouse::command::SetPower{cfg.power});
    ::store::save_config(cfg);
}

// Next palette color for a stage's indicator LED.
void Controller::cycle_dpi_color(size_t i) {
    if (i >= cfg.dpi_colors.size()) {
        return;
    }
    const uint32_t cur = cfg.dpi_colors[i];
    const auto& palette = ::view::PALETTE;
    const auto it = std::ranges::find(palette, cur);
    const size_t next = it == palette.end() ? 0 : (static_cast<size_t>(it - palette.begin()) + 1) % palette.size();
    cfg.dpi_colors[i] = palette[next];
    view.dpi_colors = cfg.dpi_colors;
    send_setting(::mouse::command::SetDpiColors{cfg.dpi_colors});
    ::store::save_config(cfg);
}

// ---- polling ----

void Controller::set_polling(size_t i) {
    const auto& all = ::protocol::polling_rate::ALL;
    if (i >= all.size()) {
        return;
    }
    const PollingRate rate = all[i];
    cfg.polling = rate;
    view.polling = i;
    send_setting(::mouse::command::SetPolling{rate});
    ::store::save_config(cfg);
}

// ---- settings / install ----

void Controller::set_autostart(bool on) {
    autostart::set(on ? ::platform::Autostart::On : ::platform::Autostart::Off);
    view.autostart = autostart::is_enabled();
}

// Install into the user profile, or just run from here.
void Controller::answer_setup(bool install_now, bool auto_) {
    cfg.setup_asked = true;
    ::store::save_config(cfg);
    view.ask_setup = false;

    // Autostart needs the installed copy, so "just run" ignores it.
    if (!install_now) {
        return;
    }

    const ::platform::Autostart mode = auto_ ? ::platform::Autostart::On : ::platform::Autostart::Off;
    const auto r = install::install(mode);
    if (r) {
        stats.save();
        window::quit();
        return;
    }
    view.error = fill(tr(T::InstallFailed), {r.error()});
    view.page = Page::General;
}

void Controller::set_theme(size_t pick_) {
    if (pick_ == 0) {
        cfg.theme = ::theme::choice::System{};
    } else {
        cfg.theme = ::theme::choice::Fixed{std::min(pick_ - 1, ::theme::THEMES.size() - 1)};
    }
    view.theme_pick = pick_;
    apply_look(cfg);
    ::store::save_config(cfg);
}

void Controller::set_lang(size_t pick_) {
    cfg.lang = pick_ >= 1 && pick_ - 1 < ::i18n::LANG_ALL.size() ? std::optional<Lang>(::i18n::LANG_ALL[pick_ - 1]) : std::nullopt;
    view.lang_pick = pick_;
    apply_look(cfg);
    ::store::save_config(cfg);

    // Texts built from translations must be rebuilt.
    const DeviceId device = device_id(cfg);
    const bool other = device && model_of(device) == nullptr;
    view.device_name = other ? other_name(chosen_detected()) : device_name(device);
    if (ident) {
        const Ident i = *ident;
        name_from(i);
    }
    const MouseFacts f = facts();
    relabel(view, link, f);
    update_tray();
    sync_profiles();
    refresh_stats();
}

void Controller::uninstall() {
    if (install::uninstall(::platform::Origin::InApp)) {
        removed = true;
        window::quit();
    }
}

// ---- statistics ----

void Controller::set_period(size_t i) {
    view.period = i;
    period = i == 0 ? Period::Today : i == 1 ? Period::Week : Period::All;
    refresh_stats();
}

void Controller::refresh_stats() {
    const ::stats::Counters today = stats.totals(Period::Today);
    view.today_clicks = group(today.clicks());
    view.today_distance = distance(today.distance_m);
    view.measured = stats.measured_hz();
    // Keep the last value: the card must not blink when the mouse rests.
    view.last_rate = view.measured ? view.measured : view.last_rate;
    sync_check();

    const ::stats::Counters t = stats.totals(period);
    view.tiles = {
        {tr(T::TileClicks), group(t.clicks())},
        {tr(T::TileLeft), group(t.left)},
        {tr(T::TileRight), group(t.right)},
        {tr(T::TileMiddleSide), group(t.middle + t.side)},
        {tr(T::TileWheel), group(t.wheel)},
        {tr(T::TileDistance), distance(t.distance_m)},
    };

    const std::vector<::stats::BatterySample> history = stats.battery_history();
    std::tie(view.chart, view.chart_ticks, view.chart_since) = chart(history, ::stats::unix_now(), period);
    view.battery_note = battery_note(::stats::hours_left(history));
    window::invalidate();
}

} // namespace app

#ifdef WHISKER_TESTS
#include "test.hpp"

namespace app {
namespace {

::gfx::Color th_good() {
    return ::theme::current().good;
}

TEST_CASE("coarse_battery_is_approximate") {
    // M705 reports 50 % as one of four steps: no warning colour.
    View v = initial_view(AppConfig{}, false);
    v.connected = true;
    v.has_battery = true;
    v.battery = 50;
    v.battery_approx = true;
    CHECK_EQ(::view::battery_text(v), "≈ 50 %");
    CHECK(::view::battery_color(v) == th_good());

    // An exact 50 % still warns; low stays red either way.
    v.battery_approx = false;
    CHECK_EQ(::view::battery_text(v), "50 %");
    CHECK(::view::battery_color(v) != th_good());
    v.battery = 5;
    v.battery_approx = true;
    CHECK(::view::battery_color(v) != th_good());
}

TEST_CASE("coarse_battery_has_no_life_estimate") {
    // Four battery steps give no usable runtime estimate.
    View v = initial_view(AppConfig{}, false);
    v.connected = true;
    v.has_battery = true;
    v.battery = 50;
    v.charge = Charge::Discharging;
    v.battery_note = battery_note(std::nullopt);
    CHECK_EQ(::view::battery_hint(v), tr(T::EtaPending));

    v.battery_approx = true;
    CHECK_EQ(::view::battery_hint(v), "");
    v.battery_note = battery_note(100.0);
    CHECK_EQ(::view::battery_hint(v), "");
}

TEST_CASE("switching_to_driverless_mouse_drops_old_battery") {
    // Lionel was connected at 56 %, then "other mouse" is chosen.
    View v = initial_view(AppConfig{}, false);
    v.connected = true;
    v.has_battery = true;
    v.battery = 56;
    v.access = Access::Denied;
    forget_mouse(v, CAPS_NONE);
    CHECK(!v.connected);
    // The permission hint belonged to the old mouse.
    CHECK_EQ(v.access, Access::Granted);
    CHECK(!v.has_battery);
    CHECK_EQ(v.battery, 0);
}

TEST_CASE("late_events_of_previous_driver_are_ignored") {
    const Event lionel_status = ::mouse::event::Offline{};
    CHECK(!belongs_to(lionel_status, ::mouse::target::Nothing{}));
    const Event basic = ::mouse::event::Basic{::drivers::Reading{}};
    CHECK(!belongs_to(basic, ::mouse::target::Lionel{}));
    CHECK(belongs_to(basic, ::mouse::target::Bluetooth{"B66B18D71E00"}));
    CHECK(belongs_to(::mouse::event::Offline{}, ::mouse::target::Lionel{}));
}

DeviceInfo lionel() {
    const Model& m = ::devices::default_model();
    DeviceInfo d;
    d.vid = m.vid;
    d.pid = m.pids[0].first;
    d.product = "Lionel";
    return d;
}

TEST_CASE("detect_cancel_keeps_mouse_or_settles_first_run") {
    // Later: Cancel leaves the chosen mouse alone.
    CHECK(cancel_choice(DetectStep::Found, "whiteshark/lionel") == std::nullopt);
    // First run: Cancel means "other mouse", so the question isn't repeated.
    CHECK(cancel_choice(DetectStep::Found, std::nullopt) == ::store::GENERIC_DEVICE);
    // Still looking for mice: nothing was asked, the list still has to.
    CHECK(cancel_choice(DetectStep::Searching, std::nullopt) == std::nullopt);
}

// A catalogue model's device as the OS would list it.
DeviceInfo device_of(std::string_view id) {
    const Model& m = util::must(::devices::by_id(id));
    DeviceInfo d;
    d.vid = m.vid;
    d.pid = m.pids[0].first;
    return d;
}

TEST_CASE("detect_preselects_the_current_mouse") {
    const std::vector<DeviceInfo> mice = {lionel(), device_of("corsair/katar-pro")};
    Detect d = detect_state(mice, "corsair/katar-pro", std::nullopt, "");
    const auto [b, k] = util::must(locate("corsair/katar-pro"));
    CHECK_EQ(d.brand, b);
    CHECK_EQ(d.model, k);
    CHECK(d.chip == size_t{1});
    CHECK((d.found[1].current && !d.found[0].current));
    CHECK_EQ(d.models[d.model].choice, "corsair/katar-pro");

    // Old id in the config: same place.
    d = detect_state(mice, "whiteshark-lionel", std::nullopt, "");
    CHECK_EQ(d.brand, 0u);
    CHECK_EQ(d.model, 0u);
    CHECK(d.chip == size_t{0});

    // First run: the first detected mouse Whisker can drive.
    DeviceInfo unknown;
    unknown.vid = 0x1234;
    unknown.pid = 1;
    const std::vector<DeviceInfo> first = {unknown, device_of("corsair/katar-pro")};
    d = detect_state(first, std::nullopt, std::nullopt, "");
    CHECK_EQ(d.brand, b);
    CHECK_EQ(d.model, k);
    CHECK(d.chip == size_t{1});
    // A current mouse that is not connected is still selected.
    d = detect_state({}, "roccat/auto", std::nullopt, "");
    CHECK_EQ(d.models[d.model].choice, "roccat/auto");
    CHECK(d.chip == std::nullopt);
}

TEST_CASE("detect_lists_scroll_with_the_selection") {
    Detect d = detect_state({}, "steelseries/auto", std::nullopt, "");
    CHECK_EQ(d.step, DetectStep::List);
    // SteelSeries lists more models than fit.
    CHECK(d.models.size() > ::view::LIST_ROWS);
    CHECK((d.model >= d.model_top && d.model < d.model_top + ::view::LIST_ROWS));
    detect_wheel(d, Pane::Models, 100);
    CHECK_EQ(d.model_top, 0u);
    for (size_t i = 0; i < d.models.size(); i++) {
        detect_key(d, VK_DOWN);
    }
    CHECK_EQ(d.model, d.models.size() - 1);
    CHECK_EQ(d.model_top, d.models.size() - ::view::LIST_ROWS);

    // Left: the brand list takes Up/Down; a new brand starts at its top.
    detect_key(d, VK_LEFT);
    detect_key(d, VK_UP);
    CHECK_EQ(d.pane, Pane::Brands);
    CHECK_EQ(d.model, 0u);
    CHECK_EQ(d.model_top, 0u);
}

TEST_CASE("detect_use_keeps_the_picked_device") {
    const std::vector<DeviceInfo> mice = {device_of("corsair/katar-pro")};
    Detect d = detect_state(mice, std::nullopt, std::nullopt, "");
    const std::pair<uint16_t, uint16_t> usb{mice[0].vid, mice[0].pid};
    CHECK((detect_choice(d) == Choice{"corsair/katar-pro", usb}));

    // Another model of the brand: no longer that device.
    show_list(d);
    const auto other = std::ranges::find_if(d.models, [](const DetectRow& m) { return m.choice == "corsair/auto"; });
    CHECK(other != d.models.end());
    pick_model(d, static_cast<size_t>(other - d.models.begin()));
    CHECK((detect_choice(d) == Choice{"corsair/auto", std::nullopt}));
}

TEST_CASE("detect_starts_on_the_detected_mice") {
    const std::vector<DeviceInfo> one = {lionel()};
    Detect d = detect_state(one, std::nullopt, std::nullopt, "");
    CHECK_EQ(d.step, DetectStep::Found);

    // Nothing detected: the lists, with no step to go back to.
    d = detect_state({}, "corsair/katar-pro", std::nullopt, "");
    CHECK_EQ(d.step, DetectStep::List);
    CHECK(!step_back(d));
    CHECK_EQ(d.step, DetectStep::List);
}

TEST_CASE("detect_back_restores_the_detected_pick") {
    const std::vector<DeviceInfo> mice = {lionel(), device_of("corsair/katar-pro")};
    const std::pair<uint16_t, uint16_t> usb{mice[1].vid, mice[1].pid};
    Detect d = detect_state(mice, std::nullopt, std::nullopt, "");
    pick_found(d, 1);
    show_list(d);
    CHECK_EQ(d.step, DetectStep::List);

    // Browsing another brand leaves the detected mouse; Back returns to it.
    pick_brand(d, 0);
    CHECK(d.chip == std::nullopt);
    CHECK(step_back(d));
    CHECK_EQ(d.step, DetectStep::Found);
    CHECK(d.chip == size_t{1});
    CHECK((detect_choice(d) == Choice{"corsair/katar-pro", usb}));
}

TEST_CASE("detect_names_the_identified_mouse") {
    constexpr uint16_t UNIFYING = 0xC52B;
    constexpr std::string_view M705 = "Logitech Marathon Mouse/Performance Plus M705";
    const Model& logi = util::must(::devices::by_id("logitech/auto"));
    DeviceInfo receiver;
    receiver.vid = logi.vid;
    receiver.pid = UNIFYING;
    receiver.product = "USB Receiver";
    const std::vector<DeviceInfo> mice = {receiver};

    // The driver named the mouse behind the receiver: its name and support.
    Detect d = detect_state(mice, "logitech/auto", std::nullopt, M705);
    const Found& f = d.found[0];
    CHECK_EQ(f.title, M705);
    CHECK_EQ(f.kind, Badge::Good);
    CHECK(f.via == T::ViaReceiver);
    // Step 2 agrees with step 1.
    CHECK_EQ(d.models[d.model].kind, Badge::Good);

    // Not identified yet: what the receiver reports.
    d = detect_state(mice, "logitech/auto", std::nullopt, "");
    CHECK_EQ(d.found[0].title, "Logitech USB Receiver");
    CHECK_EQ(d.found[0].kind, Badge::Warn);
    CHECK(d.found[0].via == std::nullopt);
}

TEST_CASE("detect_use_needs_a_detected_pick") {
    // The current mouse is not connected: nothing picked on step 1 yet.
    const std::vector<DeviceInfo> mice = {lionel(), device_of("corsair/katar-pro")};
    Detect d = detect_state(mice, "roccat/auto", std::nullopt, "");
    CHECK_EQ(d.step, DetectStep::Found);
    CHECK(d.chip == std::nullopt);
    CHECK(detect_choice(d) == std::nullopt);

    // Up / Down move among the detected mice; Tab is left to the focus.
    CHECK(detect_key(d, VK_DOWN));
    CHECK(d.chip == size_t{0});
    CHECK((detect_key(d, VK_DOWN) && detect_key(d, VK_DOWN)));
    CHECK(d.chip == size_t{1});
    CHECK(!detect_key(d, VK_TAB));
    // No list outline on step 1.
    CHECK(!d.keys);
}

TEST_CASE("scan_keeps_the_detected_mouse_picked") {
    const std::vector<DeviceInfo> mice = {lionel(), device_of("corsair/katar-pro")};
    Detect d = detect_state(mice, "whiteshark/lionel", std::nullopt, "");
    pick_found(d, 1);
    const size_t brand = d.brand, model = d.model;
    const std::pair<uint16_t, uint16_t> katar{mice[1].vid, mice[1].pid};

    // A scan reports the same mice, in another order.
    const std::vector<DeviceInfo> swapped = {mice[1], mice[0]};
    merge_detect(d, swapped, "whiteshark/lionel", std::nullopt, "");
    CHECK((d.step == DetectStep::Found && d.chip == size_t{0} && d.brand == brand && d.model == model));
    CHECK(detect_choice(d) == (Choice{"corsair/katar-pro", katar}));
}

TEST_CASE("scan_preselects_again_when_the_picked_mouse_is_gone") {
    const std::vector<DeviceInfo> mice = {lionel(), device_of("corsair/katar-pro")};
    Detect d = detect_state(mice, std::nullopt, std::nullopt, "");
    pick_found(d, 1);

    merge_detect(d, std::span(&mice[0], 1), std::nullopt, std::nullopt, "");
    // The mouse left is picked, as on opening.
    CHECK((d.step == DetectStep::Found && d.chip == size_t{0}));
    CHECK(detect_choice(d) == (Choice{::devices::default_model().id, std::pair{mice[0].vid, mice[0].pid}}));
}

TEST_CASE("scan_keeps_the_browsing_of_the_lists") {
    const std::vector<DeviceInfo> one = {lionel()};
    Detect d = detect_state(one, std::nullopt, std::nullopt, "");
    show_list(d);
    pick_brand(d, util::must(locate("steelseries/auto")).first);
    const size_t last = d.models.size() - 1;
    pick_model(d, last);
    CHECK(detect_key(d, VK_LEFT));
    const auto browsed = std::tuple{d.step, d.pane, d.brand, d.model, d.model_top};
    CHECK_EQ(d.model_top, last + 1 - ::view::LIST_ROWS);

    const std::vector<DeviceInfo> two = {lionel(), device_of("corsair/katar-pro")};
    merge_detect(d, two, std::nullopt, std::nullopt, "");
    // One mouse more changes nothing of the browsing.
    CHECK((std::tuple{d.step, d.pane, d.brand, d.model, d.model_top} == browsed));
    // The detected pick is remembered for Back.
    CHECK((d.chip == std::nullopt && d.kept == size_t{0}));
    CHECK_EQ(d.found.size(), size_t{2});
}

TEST_CASE("a_dialog_that_opened_with_nothing_takes_the_new_mice") {
    // A scan found no mouse: the dialog opened with the lists empty.
    Detect d = detect_state({}, std::nullopt, std::nullopt, "");
    CHECK((d.step == DetectStep::List && d.chip == std::nullopt));

    const std::vector<DeviceInfo> one = {lionel()};
    merge_detect(d, one, std::nullopt, std::nullopt, "");
    CHECK((d.step == DetectStep::Found && d.chip == size_t{0}));
}

TEST_CASE("searching_dialog_waits_for_the_first_list") {
    Detect d = searching_state("whiteshark/lionel");
    CHECK((d.step == DetectStep::Searching && d.chip == std::nullopt && d.found.empty() && !d.refetching));
    // Nothing to use, nothing to move, no step to go back to.
    CHECK(detect_choice(d) == std::nullopt);
    CHECK((!detect_key(d, VK_DOWN) && !d.keys));
    CHECK(!step_back(d));
}

TEST_CASE("the_first_list_replaces_the_searching_dialog") {
    const DeviceInfo mouse = lionel();
    Detect d = searching_state(std::nullopt);
    merge_detect(d, std::span(&mouse, 1), std::nullopt, std::nullopt, "");
    CHECK((d.step == DetectStep::Found && d.chip == size_t{0}));
    CHECK(detect_choice(d) == (Choice{::devices::default_model().id, std::pair{mouse.vid, mouse.pid}}));
}

TEST_CASE("the_answer_clears_the_refetching_note") {
    const std::vector<DeviceInfo> mice = {lionel(), device_of("corsair/katar-pro")};
    Detect d = detect_state(mice, std::nullopt, std::nullopt, "");
    show_list(d);
    pick_brand(d, util::must(locate("steelseries/auto")).first);
    const size_t browsed = d.brand;
    d.refetching = true;

    // The very same list lands: the note goes, the browsing stays.
    merge_detect(d, mice, std::nullopt, std::nullopt, "");
    CHECK((d.step == DetectStep::List && d.brand == browsed && !d.refetching));
}

TEST_CASE("a_search_that_found_nothing_leaves_the_catalog_open") {
    Detect d = searching_state(std::nullopt);
    merge_detect(d, {}, std::nullopt, std::nullopt, "");
    // Search over: nothing detected, the lists are open.
    CHECK((d.step == DetectStep::List && d.chip == std::nullopt));
}

TEST_CASE("chosen_device_is_what_the_driver_may_open") {
    // Picked from the detected mice: exactly that product.
    const Pick pick = pick_for("corsair/auto", std::pair<uint16_t, uint16_t>{uint16_t{0x1B1C}, uint16_t{0x1B80}});
    CHECK(pick == (Pick{.vid = uint16_t{0x1B1C}, .pids = {0x1B80}}));
    CHECK((pick.allows(0x1B1C, 0x1B80) && !pick.allows(0x1B1C, 0x1B81)));
    // Picked from the list: the model's products, or the whole vendor.
    const Model& katar = util::must(::devices::by_id("corsair/katar-pro"));
    std::vector<uint16_t> pids;
    for (const auto& [p, _] : katar.pids) {
        pids.push_back(p);
    }
    CHECK(pick_for("corsair/katar-pro", std::nullopt).pids == pids);
    CHECK(pick_for("corsair/auto", std::nullopt) == (Pick{.vid = uint16_t{0x1B1C}, .pids = {}}));
    // Other mouse: no driver, nothing to limit.
    CHECK(pick_for(::store::GENERIC_DEVICE, std::nullopt) == Pick{});
}

TEST_CASE("undo_restores_reset_buttons") {
    AppConfig cfg;
    // Already default: nothing to undo.
    CHECK(reset_layout(cfg) == std::nullopt);

    cfg.buttons[2] = ::protocol::action::Disable{};
    const auto custom = cfg.buttons;
    const Undo u = util::must(reset_layout(cfg));
    CHECK(cfg.buttons == ::protocol::DEFAULT_ACTIONS);
    CHECK_EQ(apply_undo(cfg, u), Resend::Buttons);
    CHECK(cfg.buttons == custom);
}

TEST_CASE("undo_restores_cleared_macro") {
    AppConfig cfg;
    // Empty macro: Clear is disabled.
    CHECK(clear_macro(cfg, 1) == std::nullopt);

    namespace ev = ::protocol::ev;
    const std::vector<MacroEvent> steps = {
        MacroEvent{.ev = ev::Key{0x04, ::protocol::Edge::Down}, .delay_ms = 20},
        MacroEvent{.ev = ev::Key{0x04, ::protocol::Edge::Up}, .delay_ms = 0},
    };
    cfg.macros[1] = steps;
    const Undo u = util::must(clear_macro(cfg, 1));
    CHECK(cfg.macros[1].empty());
    CHECK_EQ(apply_undo(cfg, u), Resend::Macros);
    CHECK(cfg.macros[1] == steps);
}

TEST_CASE("caps_follow_what_the_mouse_reports") {
    // Logitech M705: battery only, fixed DPI and report rate.
    const Caps basic = util::must(::devices::by_id("logitech/auto")).caps;
    const Ability m705{.dpi = std::nullopt, .rates = {}, .battery = true, .stages = std::nullopt};
    const Caps caps = narrow_caps(basic, m705);
    CHECK_EQ(caps.dpi, DpiUi::None);
    CHECK(!caps.polling);
    CHECK(::view::nav_pages(caps) == (std::vector<Page>{Page::Overview, Page::Stats}));

    // A mouse that reports both keeps its pages.
    const Ability g502{.dpi = ::drivers::dpi_range::Steps{.min_ = 100, .max_ = 25600, .step = 50},
                       .rates = {125, 1000},
                       .battery = false,
                       .stages = std::nullopt};
    CHECK(narrow_caps(basic, g502) == basic);

    // Lionel-style stage mice are not narrowed.
    const Caps stages = ::devices::default_model().caps;
    CHECK(narrow_caps(stages, Ability{}) == stages);
}

TEST_CASE("nav_shows_only_supported_pages") {
    const std::vector<Page> all = ::view::nav_pages(::devices::default_model().caps);
    CHECK(all == (std::vector<Page>{Page::Overview, Page::Dpi, Page::Polling, Page::Lighting, Page::Buttons, Page::Profiles, Page::Stats}));
    CHECK(::view::nav_pages(CAPS_NONE) == (std::vector<Page>{Page::Overview, Page::Stats}));

    // Tabs follow their sidebar page; Settings is always there.
    CHECK(!::view::page_visible(Page::Macros, CAPS_NONE));
    // Profiles hold button layouts: nothing for a mouse without them.
    CHECK(!::view::page_visible(Page::Profiles, CAPS_NONE));
    CHECK(::view::page_visible(Page::Mouse, CAPS_NONE));
    CHECK_EQ(::view::nav(Page::Appearance), Page::General);
}

TEST_CASE("ctrl_digits_switch_visible_pages") {
    const Mods ctrl{.ctrl = true};
    const Caps caps = ::devices::default_model().caps;
    CHECK(page_shortcut(VK_1, ctrl, caps) == Page::Overview);
    CHECK(page_shortcut(VK_1 + 5, ctrl, caps) == Page::Profiles);
    CHECK(page_shortcut(VK_1 + 6, ctrl, caps) == Page::Stats);
    CHECK(page_shortcut(VK_COMMA, ctrl, caps) == Page::General);
    // Without Ctrl a digit is just a digit.
    CHECK(page_shortcut(VK_1, Mods{}, caps) == std::nullopt);

    // Statistics only: Ctrl+2 is the second visible page.
    CHECK(page_shortcut(VK_1 + 1, ctrl, CAPS_NONE) == Page::Stats);
    CHECK(page_shortcut(VK_1 + 2, ctrl, CAPS_NONE) == std::nullopt);
    CHECK(page_shortcut(VK_Z, ctrl, caps) == std::nullopt);
}

TEST_CASE("tab_focus_wraps") {
    const std::vector<Act> acts = {act::Nav{Page::Overview}, act::About{}, act::Undo{}};
    const auto at = [&](size_t i) { return std::optional<Focus>(Focus{.index = i, .act = acts[i]}); };
    CHECK(next_focus(acts, std::nullopt, Step::Next) == at(0));
    CHECK(next_focus(acts, std::nullopt, Step::Prev) == at(2));
    CHECK(next_focus(acts, at(2), Step::Next) == at(0));
    CHECK(next_focus(acts, at(0), Step::Prev) == at(2));
    CHECK(next_focus({}, std::nullopt, Step::Next) == std::nullopt);
}

TEST_CASE("tab_visits_every_hit_once_despite_repeated_acts") {
    // Settings › General in drawing order: About (logo) and Mouse (name)
    // repeat further down as the About item and the Mouse tab.
    std::vector<Act> acts = {act::About{}, act::Nav{Page::Mouse}};
    for (const Page p : ::view::nav_pages(::devices::default_model().caps)) {
        acts.push_back(act::Nav{p});
    }
    acts.insert(acts.end(), {act::About{}, act::Nav{Page::General}});
    acts.insert(acts.end(), {act::Nav{Page::General}, act::Nav{Page::Appearance}, act::Nav{Page::Mouse}, act::Install{}, act::Autostart{}});

    std::vector<size_t> seen;
    std::optional<Focus> f;
    for (size_t i = 0; i < acts.size(); i++) {
        f = next_focus(acts, f, Step::Next);
        seen.push_back(util::must(f).index);
    }
    std::vector<size_t> all;
    for (size_t i = 0; i < acts.size(); i++) {
        all.push_back(i);
    }
    CHECK(seen == all);
    CHECK(std::ranges::any_of(seen, [&](size_t i) { return acts[i] == Act{act::Autostart{}}; }));

    // Shift+Tab walks back over the same positions.
    const Focus back = util::must(next_focus(acts, f, Step::Prev));
    CHECK_EQ(back.index, acts.size() - 2);
}

TEST_CASE("recording_dot_pulses_once_a_second") {
    CHECK_EQ(pulse_alpha(Duration::zero()), OPAQUE);
    CHECK(pulse_alpha(PULSE_PERIOD / 2) < 100);
    CHECK_EQ(pulse_alpha(PULSE_PERIOD), OPAQUE);
}

TEST_CASE("saved_chip_fades_out") {
    CHECK(fade_alpha(Duration::zero()) == OPAQUE);
    const uint8_t mid = util::must(fade_alpha(SAVED_HOLD + SAVED_FADE / 2));
    CHECK((mid > 100 && mid < 150));
    CHECK(fade_alpha(SAVED_HOLD + SAVED_FADE) == std::nullopt);
}

// A catalogue mouse as the OS would list it.
DeviceInfo listed(std::string_view id, std::string_view serial) {
    const Model& m = util::must(::devices::by_id(id));
    // Vendor-wide entries take any product id.
    DeviceInfo d;
    d.vid = m.vid;
    d.pid = m.pids.empty() ? uint16_t{0x0001} : m.pids.front().first;
    d.serial = std::string(serial);
    return d;
}

// `assert_eq!(new_mouse(..), Some(&d))`.
bool offers(const DeviceInfo* found, const DeviceInfo& d) {
    return found != nullptr && *found == d;
}

constexpr std::string_view LIONEL = "whiteshark/lionel";
constexpr std::string_view ETERNICO = "eternico/aet-ms480b";

TEST_CASE("banner_offers_a_new_known_mouse") {
    const DeviceInfo lionel = listed(LIONEL, ""), eternico = listed(ETERNICO, "");
    const std::vector<std::string> seen = {mouse_key(lionel)};
    const std::vector<DeviceInfo> mice = {lionel, eternico};
    CHECK(offers(new_mouse(mice, seen, LIONEL, {}), eternico));
    const Banner b = util::must(banner_of(eternico));
    CHECK_EQ(b.name, util::must(::devices::by_id(ETERNICO)).full_name());

    // Statistics-only models are not worth a banner.
    const std::vector<DeviceInfo> basic = {listed("eternico/aet-mvs490b", "")};
    CHECK(new_mouse(basic, {}, LIONEL, {}) == nullptr);

    // Already there at the last scan: no news.
    std::vector<std::string> all;
    for (const DeviceInfo& d : mice) {
        all.push_back(mouse_key(d));
    }
    CHECK(new_mouse(mice, all, LIONEL, {}) == nullptr);
    // Before the first-run choice the detect dialog asks instead.
    CHECK(new_mouse(mice, {}, std::nullopt, {}) == nullptr);
}

// A config that chose `current` and remembers `others` too, `current` last used.
AppConfig remembering(const DeviceInfo& current, std::span<const DeviceInfo* const> others) {
    AppConfig cfg;
    std::optional<Undo> undo;
    for (const DeviceInfo* d : others) {
        switch_device(cfg, undo, offer_choice(*d), std::pair{d->vid, d->pid});
    }
    switch_device(cfg, undo, offer_choice(current), std::pair{current.vid, current.pid});
    return cfg;
}

// `remembered(..).map(|k| k.device.as_str())`.
std::optional<std::string_view> device_of_k(const KnownMouse* k) {
    if (k == nullptr) {
        return std::nullopt;
    }
    return std::string_view(k->device);
}

TEST_CASE("a_remembered_mouse_is_switched_to_when_it_is_connected") {
    const DeviceInfo lionel = listed(LIONEL, ""), eternico = listed(ETERNICO, "");
    const DeviceInfo* others[] = {&eternico};
    const AppConfig cfg = remembering(lionel, others);
    const std::vector<DeviceInfo> both = {lionel, eternico};
    std::vector<std::string> seen = {mouse_key(lionel)};
    // The remembered mouse was just plugged in.
    const KnownMouse& k = util::must(remembered(both, std::span<const std::string>(seen), cfg));
    CHECK((k.device == ETERNICO && k.usb == (std::pair{eternico.vid, eternico.pid})));

    // Both were there at the last scan, or at start: the choice stays.
    seen = {mouse_key(lionel), mouse_key(eternico)};
    CHECK(remembered(both, std::span<const std::string>(seen), cfg) == nullptr);
    CHECK(remembered(both, std::nullopt, cfg) == nullptr);
}

TEST_CASE("a_missing_mouse_gives_way_to_a_remembered_one") {
    const DeviceInfo lionel = listed(LIONEL, ""), eternico = listed(ETERNICO, "");
    const DeviceInfo* others[] = {&eternico};
    const AppConfig cfg = remembering(lionel, others);
    const std::vector<DeviceInfo> only = {eternico};
    const std::vector<std::string> seen = {mouse_key(eternico)};
    // At start and after the chosen one was unplugged.
    CHECK(device_of_k(remembered(only, std::nullopt, cfg)) == ETERNICO);
    CHECK(device_of_k(remembered(only, std::span<const std::string>(seen), cfg)) == ETERNICO);
    // Nothing remembered is connected: nothing to switch to.
    CHECK(remembered({}, std::span<const std::string>(seen), cfg) == nullptr);
}

TEST_CASE("only_chosen_mice_are_switched_to") {
    const DeviceInfo lionel = listed(LIONEL, ""), eternico = listed(ETERNICO, "");
    // Never chosen: the banner asks instead.
    const AppConfig never = remembering(lionel, {});
    const std::vector<DeviceInfo> both = {lionel, eternico};
    CHECK(remembered(both, std::span<const std::string>(), never) == nullptr);

    // "Not now" forgets a mouse; choosing it again ends the "Not now".
    const DeviceInfo* others[] = {&eternico};
    AppConfig cfg = remembering(lionel, others);
    ignore_mouse(cfg, eternico);
    CHECK(remembered(std::span(&eternico, 1), std::nullopt, cfg) == nullptr);
    std::optional<Undo> none;
    switch_device(cfg, none, std::string(ETERNICO), std::pair{eternico.vid, eternico.pid});
    CHECK(cfg.ignored_mice.empty());

    // Before the first choice the detect dialog asks.
    AppConfig fresh;
    fresh.remember_mouse(ETERNICO, std::pair{eternico.vid, eternico.pid});
    CHECK(remembered(std::span(&eternico, 1), std::nullopt, fresh) == nullptr);
}

TEST_CASE("a_choice_from_the_lists_counts_by_its_model") {
    const DeviceInfo lionel = listed(LIONEL, ""), eternico = listed(ETERNICO, "");
    const DeviceInfo* others[] = {&eternico};
    AppConfig cfg = remembering(lionel, others);
    // Chosen from the catalogue, without USB ids.
    std::optional<Undo> none;
    switch_device(cfg, none, std::string(LIONEL), std::nullopt);
    const std::vector<std::string> seen = {mouse_key(lionel), mouse_key(eternico)};
    const std::vector<DeviceInfo> both = {lionel, eternico};
    CHECK(remembered(both, std::span<const std::string>(seen), cfg) == nullptr);
    CHECK(device_of_k(remembered(std::span(&eternico, 1), std::span<const std::string>(seen), cfg)) == ETERNICO);
}

TEST_CASE("banner_skips_the_current_and_unknown_mice") {
    DeviceInfo cable = listed(LIONEL, "");
    cable.pid = util::must(::devices::by_id(LIONEL)).pids[1].first;
    CHECK(new_mouse(std::span(&cable, 1), {}, LIONEL, {}) == nullptr);

    DeviceInfo unknown;
    unknown.vid = 0x1234;
    unknown.pid = 0x5678;
    unknown.product = "Office mouse";
    CHECK(new_mouse(std::span(&unknown, 1), {}, LIONEL, {}) == nullptr);
    CHECK(new_mouse(std::span(&unknown, 1), {}, ::store::GENERIC_DEVICE, {}) == nullptr);

    // A receiver the chosen model pairs through is that mouse.
    DeviceInfo bolt;
    bolt.vid = 0x046D;
    bolt.pid = 0xC548;
    CHECK(new_mouse(std::span(&bolt, 1), {}, "logitech/mx-master-3", {}) == nullptr);
    CHECK(offers(new_mouse(std::span(&bolt, 1), {}, LIONEL, {}), bolt));
}

TEST_CASE("not_now_is_remembered_per_mouse") {
    AppConfig cfg;
    cfg.device = std::string(LIONEL);
    const DeviceInfo first = listed(ETERNICO, "A1-B2");
    ignore_mouse(cfg, first);
    ignore_mouse(cfg, first);
    CHECK(cfg.ignored_mice == std::vector<std::string>{"1D57:FA60:A1B2"});
    CHECK(new_mouse(std::span(&first, 1), {}, LIONEL, cfg.ignored_mice) == nullptr);

    // Another one of the same model, with its own serial, still asks.
    const DeviceInfo second = listed(ETERNICO, "C3");
    CHECK(offers(new_mouse(std::span(&second, 1), {}, LIONEL, cfg.ignored_mice), second));
}

TEST_CASE("switch_retargets_to_the_offered_mouse") {
    AppConfig cfg;
    cfg.device = std::string(LIONEL);
    std::optional<Undo> u = undo::Buttons{::protocol::DEFAULT_ACTIONS};
    const DeviceInfo offered = listed("razer/auto", "");
    switch_device(cfg, u, offer_choice(offered), std::nullopt);
    CHECK(cfg.device == std::string("razer/auto"));
    CHECK(u == std::nullopt);
    CHECK(target_of(device_id(cfg)) == Target{::mouse::target::Razer{}});
}

TEST_CASE("battery_chart_follows_period") {
    const uint64_t now = 100 * DAY_SECS;
    const std::vector<::stats::BatterySample> samples = {
        {.t = now - 3 * DAY_SECS, .pct = 80, .charging = false},
        {.t = now, .pct = 60, .charging = false},
    };

    // Today: only the last 24 h, hour labels ending with "now".
    auto [pts, ticks, since] = chart(samples, now, Period::Today);
    CHECK(pts == (Points{{1.0f, 60.0f}}));
    CHECK_EQ(ticks.back().second, tr(T::ChartNow));
    CHECK(since == std::nullopt);

    // 7 days, 3 days of history: the axis starts at the first sample,
    // a label per day of it, and "collecting since" that day.
    std::tie(pts, ticks, since) = chart(samples, now, Period::Week);
    CHECK_EQ(pts.size(), 2u);
    CHECK_EQ(pts[0].first, 0.0f);
    CHECK_EQ(ticks.size(), 4u);
    CHECK(since == day_label(3));

    // All: spans back to the oldest sample.
    std::tie(pts, ticks, since) = chart(samples, now, Period::All);
    CHECK_EQ(pts[0].first, 0.0f);
    CHECK_EQ(ticks.size(), 4u);
    CHECK(since == std::nullopt);
}

TEST_CASE("lost_restore_is_sent_again") {
    const Restore r{.dpi = 1600, .rate = 1000, .tries = RESTORE_TRIES};
    // The mouse still runs at the test values: both go out again.
    const std::vector<Command> cmds = restore_cmds(r, 550, 125);
    CHECK_EQ(cmds.size(), 2u);
    const auto* dpi = cmds.size() == 2 ? std::get_if<::mouse::command::SetBasicDpi>(&cmds[0]) : nullptr;
    const auto* rate = cmds.size() == 2 ? std::get_if<::mouse::command::SetBasicRate>(&cmds[1]) : nullptr;
    CHECK((dpi != nullptr && dpi->_0 == 1600));
    CHECK((rate != nullptr && rate->_0 == 1000));
    // Back to normal, or not reported: nothing to send.
    CHECK(restore_cmds(r, 1600, 1000).empty());
    CHECK(restore_cmds(r, std::nullopt, std::nullopt).empty());
}

TEST_CASE("verified_m705_is_not_experimental") {
    const Model* logitech = &util::must(::devices::by_id("logitech/auto"));
    const auto ident = [](std::string_view name) {
        Ident i;
        i.name = std::string(name);
        return std::optional<Ident>(i);
    };
    const auto facts = [&](std::optional<Ident> id) {
        return MouseFacts{.model = logitech, .info = std::nullopt, .ident = std::move(id), .status = std::nullopt, .name = {}, .connected = true};
    };

    const DeviceView m705 = device_rows(facts(ident("Logitech Marathon Mouse/Performance Plus M705")));
    CHECK(!m705.experimental);
    const std::pair<T, std::string> full{T::DevSupport, std::string(tr(T::BadgeFull))};
    CHECK(std::ranges::find(m705.rows, full) != m705.rows.end());

    CHECK(device_rows(facts(ident("G502 HERO"))).experimental);
    // Not yet identified: still experimental.
    CHECK(device_rows(facts(std::nullopt)).experimental);
}

TEST_CASE("receiver_firmware_is_not_the_mouses") {
    constexpr uint16_t UNIFYING = 0xC52B;
    const Model* logitech = &util::must(::devices::by_id("logitech/auto"));
    DeviceInfo info;
    info.vid = logitech->vid;
    info.pid = UNIFYING;
    info.version = 0x1203;
    const auto facts = [&](std::string_view fw) {
        Ident i;
        i.firmware = std::string(fw);
        return MouseFacts{.model = logitech, .info = info, .ident = i, .status = std::nullopt, .name = {}, .connected = true};
    };

    // Only the receiver's bcdDevice known: labelled, not on Overview.
    DeviceView d = device_rows(facts(""));
    CHECK_EQ(d.firmware, "");
    const std::pair<T, std::string> labelled{T::DevFirmware, fill(tr(T::ReceiverFw), {"12.03"})};
    CHECK(std::ranges::find(d.rows, labelled) != d.rows.end());

    // The mouse reported its own.
    d = device_rows(facts("RQM 17.01 build 0019"));
    CHECK_EQ(d.firmware, "RQM 17.01 build 0019");
}

TEST_CASE("language_switch_relabels_mouse_rows") {
    const Model& lionel = ::devices::default_model();
    const MouseFacts facts{.model = &lionel, .info = std::nullopt, .ident = std::nullopt, .status = std::nullopt, .name = lionel.full_name(), .connected = false};
    View v = initial_view(AppConfig{}, false);
    v.device = device_rows(facts);

    // Settings › Mouse after switching to Slovak at runtime.
    ::i18n::with_lang(Lang::Sk, [&] { relabel(v, T::LinkConnected, facts); });
    std::optional<std::string> support;
    for (const auto& [k, s] : v.device.rows) {
        if (k == T::DevSupport) {
            support = s;
            break;
        }
    }
    const std::string slovak = ::i18n::with_lang(Lang::Sk, [] { return std::string(tr(T::BadgeFull)); });
    CHECK_NE(slovak, tr(T::BadgeFull));
    CHECK(support == slovak);
}

TEST_CASE("support_text_hides_serial_and_bluetooth_address") {
    const std::vector<std::pair<T, std::string>> rows = {
        {T::DevModel, "Lionel"},
        {T::DevConnection, "Bluetooth LE · B6:6B:18:D7:1E:00"},
        {T::DevSerial, "SN12345678"},
    };
    const std::string text = support_text(rows, "01 10", "Windows 11 26300");
    CHECK(!text.contains("SN12345678"));
    CHECK(text.contains("Bluetooth LE · XX:XX:XX:XX:1E:00"));
    CHECK(!text.contains("B6:6B"));
    CHECK((text.contains("Lionel") && text.contains("01 10")));
    CHECK(text.contains("OS: Windows 11 26300"));
}

TEST_CASE("enter_ignores_focus_from_another_page") {
    // Tab to "Reset all buttons", Ctrl+1, Enter: must not reset.
    const Mods ctrl{.ctrl = true};
    const Caps caps = ::devices::default_model().caps;
    const std::optional<Focus> focus = Focus{.index = 1, .act = act::ResetButtons{}};
    const std::vector<Act> buttons_acts = {act::Nav{Page::Overview}, act::ResetButtons{}};
    CHECK(key_action(VK_1, ctrl, focus, buttons_acts, caps, Cover::Free) == Key{key::Page{Page::Overview}});

    const std::vector<Act> overview_acts = {act::Nav{Page::Overview}, act::Activate{0}};
    const Key enter = key_action(VK_RETURN, Mods{}, focus, overview_acts, caps, Cover::Free);
    CHECK(enter != Key{key::Press{act::ResetButtons{}}});
}

TEST_CASE("later_button_edit_drops_undo") {
    AppConfig cfg;
    cfg.buttons[2] = ::protocol::action::Disable{};
    std::optional<Undo> u = reset_layout(cfg);

    auto edited = cfg.buttons;
    edited[3] = ::protocol::action::Disable{};
    CHECK_EQ(store_layout(cfg, u, edited), Layout::Stored);
    CHECK(ctrl_z(cfg, u, Cover::Free) == std::nullopt);
    CHECK(cfg.buttons == edited);
}

TEST_CASE("mouse_switch_drops_undo") {
    AppConfig cfg;
    cfg.buttons[2] = ::protocol::action::Disable{};
    std::optional<Undo> u = reset_layout(cfg);
    switch_device(cfg, u, std::string(::store::GENERIC_DEVICE), std::nullopt);
    CHECK(ctrl_z(cfg, u, Cover::Free) == std::nullopt);
    CHECK(cfg.buttons == ::protocol::DEFAULT_ACTIONS);
}

TEST_CASE("ctrl_z_waits_while_a_dialog_is_open") {
    AppConfig cfg;
    cfg.buttons[2] = ::protocol::action::Disable{};
    std::optional<Undo> u = reset_layout(cfg);
    CHECK(ctrl_z(cfg, u, Cover::Modal) == std::nullopt);
    // Kept for after the dialog.
    CHECK(u.has_value());
    CHECK(ctrl_z(cfg, u, Cover::Free) == Resend::Buttons);
}

TEST_CASE("groups_thousands") {
    CHECK_EQ(group(0), "0");
    CHECK_EQ(group(1234567), "1 234 567");
}

TEST_CASE("formats_distance") {
    CHECK_EQ(distance(85.4), "85 m");
    CHECK_EQ(distance(1530.0), "1,53 km");
}

} // namespace
} // namespace app
#endif
