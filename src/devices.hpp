// Catalogue of supported mice, brand -> model, and matching of connected
// ones to it. Brands and models come from `data/mice.toml` (embedded);
// each brand with a vendor-wide driver ends in "Other <brand> mouse".
//
//     White Shark  -> Lionel, Other White Shark mouse (auto-detect)
//     Corsair      -> Katar Pro, …, Other Corsair mouse (auto-detect)
//     Eternico     -> AET-MS480B (partial), AET-MVS490B (stats only)
//     Other brand  -> Other mouse (stats only, in code)
//
// # Data file format
//
// `#` starts a comment. `[[brand]]` and `[[mouse]]` start blocks of
// `key = value` lines. Values: `"text"` (no escapes), numbers (`26000`,
// `0x5B2F`), bare words, comma lists. Unknown keys or words are errors.
// File order is picker order; a mouse goes under its brand's block.
//
// - brand: `id`, `name` or `label` (`oem`), `in_names` (`true`: the
//   brand is part of the model names), `family`, `auto` (vendor id of
//   "Other <brand> mouse (auto-detect)"; none = no such entry),
//   `verified` (model words checked on hardware through that entry,
//   e.g. `"M705"`: such a mouse gets full support, a named model whose
//   name holds the word too), `receivers` (product ids of `auto` that
//   many models share, e.g. Unifying `0xC52B`: they pick the auto entry,
//   never a model, and named models may open through them).
// - mouse: `brand`, `model`, `vid`, `support` (`full`, `experimental`,
//   `partial`, `stats-only`) are required; `pids` (each with an optional
//   `receiver` / `cable`; none = only by vendor id), `family` (default:
//   the brand's), `dpi`, `rates`, `stage_dpi`, `buttons` are optional.
//   `layout` says where the buttons are, beside the two main ones and
//   the wheel: a comma list of `left N` / `right N` (side buttons),
//   `top N` (behind the wheel), `edge N` (at the edge of the left
//   button), `grid N` (thumb grid), `tilt` (wheel), `thumbwheel`,
//   `sniper` (thumb paddle), or `plain` for none of these; `hand` is
//   `right` (default), `ambi`, `left` or `vertical`.
// - family: `telink-m022`, `hidpp`, `razer`, `eternico`, `sinowealth`,
//   `steelseries`, `oemhid`, `roccat`, `corsair`, `asus`, `none`.
//
// A ready-to-paste block (id = "<brand>/<slug of model>"):
//
//   [[mouse]]
//   brand = corsair
//   model = "M65 RGB Ultra"
//   vid = 0x1B1C
//   pids = 0x1B9E cable, 0x1BB4 receiver
//   support = experimental
//   dpi = 100..26000 step 50
//   rates = 125, 250, 500, 1000
//   stage_dpi = 400, 800, 1600, 3200
//   buttons = 8
//   layout = left 2, top 2, sniper
//
// Ownership: the catalogue is built once and never freed (Rust
// `&'static`); every `const Model*` / `const Brand&` / `string_view`
// handed out stays valid for the whole run.
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "drivers/drivers.hpp"
#include "hid_link.hpp"
#include "i18n.hpp"

namespace mouse {
struct Target;
}

namespace devices {

// Protocol family; one driver per family.
enum class Family {
    // Telink-based OEM mice, status signature "M022" (White Shark Lionel…).
    TelinkM022,
    // Logitech HID++ 2.0.
    Hidpp,
    Razer,
    // Eternico receiver: listen-only status (battery, DPI stage).
    Eternico,
    // Sinowealth OEM gaming mice (Glorious, Marvo, Genesis…).
    Sinowealth,
    SteelSeries,
    // One Chinese OEM protocol behind ATK, VXE, VGN, Lamzu web apps.
    OemHid,
    // Roccat Kone family, checksummed settings blocks.
    Roccat,
    // Corsair wireless mice, Bragi protocol.
    Corsair,
    // ASUS ROG mice, 64-byte vendor reports.
    Asus,
    // Recognized, but no configuration protocol is known.
    NoDriver,
};

// `impl Family`.
namespace family {
// Families whose driver reports identity and status itself.
bool has_driver(Family self);
// Needs "mouse.hpp" at the call site (`mouse::Target` is only declared here).
mouse::Target target(Family self);
} // namespace family

// How far Whisker supports a model; ordered best first.
enum class Support {
    // Verified on real hardware.
    Full,
    // Driver written from protocol documentation, not yet verified.
    Experimental,
    // Some values only, read-only (e.g. battery and DPI stage).
    Partial,
    // Recognized; statistics only.
    StatsOnly,
};

enum class DpiUi {
    None,
    // Lionel-style stages with indicator colors.
    Stages,
    // One DPI value in the range the mouse reports.
    Single,
};

// Feature switches: the UI only shows pages the model supports.
struct Caps {
    DpiUi dpi = DpiUi::None;
    bool polling = false;
    // Debounce, lift-off distance, sleep timer.
    bool extras = false;
    bool lighting = false;
    bool buttons = false;
    bool battery = false;

    bool operator==(const Caps&) const = default;
};

// Mouse without a driver: statistics only.
inline constexpr Caps CAPS_NONE = {
    .dpi = DpiUi::None, .polling = false, .extras = false, .lighting = false, .buttons = false, .battery = false};

// Kind of catalogue entry.
enum class Entry {
    // A named model with its own product ids.
    Named,
    // "Other <brand> mouse (auto-detect)": any product of the vendor id,
    // the driver identifies the model itself.
    Auto,
    // "Other mouse": any brand, statistics only (`store::GENERIC_DEVICE`).
    Other,
};

enum class Link {
    Receiver,
    Cable,
};

// The hand a shell is made for.
enum class Hand {
    Right,
    // Symmetric shape.
    Ambi,
    Left,
    Vertical,
};

// Where a mouse has its buttons, beside the two main ones and the wheel:
// what the drawing on the Buttons page is built from.
//
//        .--+--.
//   edge/   |w|  \        w     wheel (`tilt`: it also tilts)
//      |    |t|   |       t     `top` buttons behind the wheel
//  left|----------|right  left  thumb buttons, or a `grid` of them,
//      |          |             a `sniper` paddle, a `thumb_wheel`
//       \________/
struct Layout {
    uint8_t left = 0;
    uint8_t right = 0;
    uint8_t top = 0;
    // Buttons at the outer edge of the left main button (G502).
    uint8_t edge = 0;
    // Buttons of a thumb grid (Naga: 12).
    uint8_t grid = 0;
    bool tilt = false;
    bool thumb_wheel = false;
    bool sniper = false;
    Hand hand = Hand::Right;

    bool operator==(const Layout&) const = default;
};

// `impl Layout`.
namespace layout {
// A mouse with nothing beside the main buttons and the wheel.
inline constexpr Layout PLAIN = {};
// The usual mouse, drawn for a model without a layout: two thumb
// buttons and a DPI button.
inline constexpr Layout GENERIC = {.left = 2, .top = 1};
} // namespace layout

#ifndef NDEBUG
// Debug builds: a layout as written in the data file, e.g.
// "left 4, top 2, sniper" (to look at the drawing of any mouse).
std::optional<Layout> parse_layout(std::string_view text);
#endif

// (Private `shared` lives in devices.cpp as a free function.)
struct Model {
    // Stable id stored in the config: "<brand>/<model>", e.g.
    // "whiteshark/lionel", "corsair/auto"; "generic" for any other mouse.
    std::string id;
    // Brand id, e.g. "corsair".
    std::string_view brand;
    // Model name without the brand, e.g. "Katar Pro"; empty for Auto/Other.
    std::string_view name;
    Entry entry = Entry::Named;
    uint16_t vid = 0;
    // Product ids, with the connection where known; empty = any.
    std::vector<std::pair<uint16_t, std::optional<Link>>> pids;
    Family family = Family::NoDriver;
    Support support = Support::StatsOnly;
    Caps caps;
    // DPI of each stage for mice that only report the stage number.
    std::span<const uint32_t> stage_dpi;
    // DPI range from the data file (the driver still reports its own).
    std::optional<drivers::DpiRange> dpi;
    // Report rates in Hz from the data file; empty = unknown.
    std::vector<uint32_t> rates;
    // Programmable buttons, as the manufacturer counts them.
    std::optional<uint8_t> buttons;
    // Where the buttons are; none for an entry that is not one model.
    std::optional<Layout> layout;

    // `impl PartialEq for Model`: same id.
    bool operator==(const Model& o) const {
        return id == o.id;
    }

    // "Brand Model", e.g. "Corsair Katar Pro"; the brand alone for Auto.
    std::string full_name() const;

    // Row title in the model list: the name, "Other Corsair mouse
    // (auto-detect)" or "Other mouse".
    std::string title() const;

    // `d` is a shared receiver this model may be paired to, e.g.
    // MX Master 3 and a Bolt receiver (046D:C548).
    bool on_receiver(const hid_link::DeviceInfo& d) const;

    std::optional<Link> link_of(uint16_t pid) const;

    // The USB devices its driver may open; `usb` = the detected mouse
    // the user picked, when it is of this vendor. A named model may
    // also sit behind a shared receiver.
    drivers::Pick pick(std::optional<std::pair<uint16_t, uint16_t>> usb) const;
};

// A brand and its models; the Auto entry ("other <brand> mouse") last.
struct Brand {
    std::string_view id;
    // Trade name; empty when `label` names the group instead.
    std::string_view name;
    // Translated name of a group that is not a trade name.
    std::optional<i18n::T> label;
    // The brand is part of the model names ("Dream Machines DM5 Blink").
    bool in_names = false;
    // Models verified through the auto-detect entry ("M705").
    std::vector<std::string_view> verified;
    // Receiver ids of the auto vendor shared by many models.
    std::vector<uint16_t> receivers;
    std::vector<Model> models;

    std::string title() const;

    // Best support level among the brand's models.
    Support best() const;
};

// Current id for a stored one (old flat ids are renamed). Returns `id`
// itself or a static string.
std::string_view migrate_id(std::string_view id);

// Brand -> model catalogue, parsed once from `data/mice.toml`.
std::span<const Brand> brands();

// Distinct families of the catalogue entries with this vendor id, in
// catalogue order; e.g. 0x05AC -> [NoDriver] (the add-a-mouse wizard).
std::vector<Family> families_for(uint16_t vid);

#ifdef WHISKER_TESTS
// The named entry a driver table row is listed as: same vendor and
// product id (`None`: listed without one) and a name the driver's ends
// with ("ROG Chakram X" -> "Chakram X"). Driver tests pin their tables.
const Model* listed_as(uint16_t vid, std::optional<uint16_t> pid, std::string_view name);

// Parse error of a data-file snippet, e.g. the report wizard's block.
std::expected<size_t, std::string> check_data(std::string_view src);
#endif

// Every catalogue entry, brand by brand (a view of `const Model&`).
inline auto models() {
    return brands() | std::views::transform([](const Brand& b) -> const std::vector<Model>& { return b.models; }) | std::views::join;
}

// The model before any choice: White Shark Lionel.
const Model& default_model();

const Brand& brand_of(const Model& m);

// Support of the opened mouse: an auto-detect entry is experimental
// unless the name it reports holds a model the brand lists as verified
// ("Logitech Marathon Mouse/Performance Plus M705" -> M705).
Support support_of(const Model& m, std::string_view reported);

// A stored model id, old ids too; `None` for "other mouse" and unknown ids.
const Model* by_id(std::string_view id);

// Any entry by id, "other mouse" included (the detect dialog).
const Model* entry(std::string_view id);

namespace match {
// A listed product, or any product of a vendor with an Auto entry.
struct Known {
    const Model* _0 = nullptr;
    bool operator==(const Known& o) const {
        return *_0 == *o._0;
    }
};
// Same vendor id as a listed model: probably the same family.
struct Guess {
    const Model* _0 = nullptr;
    bool operator==(const Guess& o) const {
        return *_0 == *o._0;
    }
};
struct Unknown {
    bool operator==(const Unknown&) const = default;
};
} // namespace match

// How a connected mouse relates to the catalogue.
struct Match : std::variant<match::Known, match::Guess, match::Unknown> {
    using variant::variant;
    bool operator==(const Match&) const = default;
};

// Named model by product id. Several models on one id (told apart by
// firmware) or an unlisted product fall back to the brand's Auto entry.
Match match_device(const hid_link::DeviceInfo& d);

// PixArt sensor reported in the status reply (vendor app table).
std::optional<std::string_view> sensor_name(uint8_t code);

// `bcdDevice` as a version, e.g. 0x0177 -> "1.77".
std::string bcd_version(uint16_t v);

} // namespace devices
