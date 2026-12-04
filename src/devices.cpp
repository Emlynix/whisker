// Catalogue of supported mice, brand -> model, and matching of connected
// ones to it. Brands and models come from `data/mice.toml` (embedded);
// each brand with a vendor-wide driver ends in "Other <brand> mouse".
// See devices.hpp for the data file format.
#include "devices.hpp"

#include <algorithm>
#include <array>
#include <deque>
#include <tuple>

#include "devices/data.hpp"
#include "devices/internal.hpp"
#include "mouse.hpp"
#include "protocol.hpp"
#include "store.hpp"
#include "util.hpp"

namespace devices {

namespace {

using drivers::DpiRange;
using drivers::Pick;
using hid_link::DeviceInfo;
using i18n::T;

constexpr Caps CAPS_ALL = {.dpi = DpiUi::Stages, .polling = true, .extras = true, .lighting = true, .buttons = true, .battery = true};
// Listen-only mice: battery and DPI stage, nothing to set.
constexpr Caps CAPS_STATUS = {.dpi = DpiUi::None, .polling = false, .extras = false, .lighting = false, .buttons = false, .battery = true};
// Driver-based mice: DPI, report rate, battery.
constexpr Caps CAPS_BASIC = {.dpi = DpiUi::Single, .polling = true, .extras = false, .lighting = false, .buttons = false, .battery = true};

// Config ids of the flat catalogue before brands -> brand/model ids.
constexpr std::array<std::pair<std::string_view, std::string_view>, 13> OLD_IDS = {{
    {"whiteshark-lionel", "whiteshark/lionel"},
    {"logitech-hidpp", "logitech/auto"},
    {"razer", "razer/auto"},
    {"eternico-ms480b", "eternico/aet-ms480b"},
    {"eternico-mvs490b", "eternico/aet-mvs490b"},
    {"steelseries", "steelseries/auto"},
    {"sinowealth", "sinowealth/auto"},
    {"glorious", "glorious/auto"},
    {"atk", "atk/auto"},
    {"vxe-vgn-lamzu", "vxe-vgn-lamzu/auto"},
    {"asus", "asus/auto"},
    {"corsair", "corsair/auto"},
    {"roccat", "roccat/auto"},
}};

// The catalogue file, embedded at build time; order = picker order.
constexpr unsigned char MICE_BYTES[] = {
#embed "data/mice.toml"
};
const std::string_view MICE(reinterpret_cast<const char*>(MICE_BYTES), sizeof MICE_BYTES);

// "Other <brand> mouse (auto-detect)": the vendor-wide driver entry.
constexpr Support AUTO_SUPPORT = Support::Experimental;

bool is_alnum(char32_t c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

char ascii_lower(char c) {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}

// Pages a family's driver can fill.
Caps caps_of(Family f) {
    switch (f) {
    case Family::TelinkM022:
        return CAPS_ALL;
    case Family::Eternico:
        return CAPS_STATUS;
    case Family::NoDriver:
        return CAPS_NONE;
    default:
        return CAPS_BASIC;
    }
}

// Rust `a.eq_ignore_ascii_case(b)`.
bool eq_ignore_case(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (size_t i = 0; i < a.size(); i++) {
        if (ascii_lower(a[i]) != ascii_lower(b[i])) {
            return false;
        }
    }
    return true;
}

// Whether `text` holds one of `words` as a whole word, any case
// ("Marathon M705", ["M705"] -> true; "M7050" -> false).
bool names_any(std::span<const std::string_view> words, std::string_view text) {
    // Rust `text.split(|c| !c.is_ascii_alphanumeric())`, per character.
    std::vector<std::string_view> parts;
    size_t start = 0;
    for (size_t i = 0; i < text.size();) {
        const size_t at = i;
        const char32_t c = utf8::next(text, i);
        if (!is_alnum(c)) {
            parts.push_back(text.substr(start, at - start));
            start = i;
        }
    }
    parts.push_back(text.substr(start));

    return std::ranges::any_of(words, [&](std::string_view v) { return std::ranges::any_of(parts, [&](std::string_view w) { return eq_ignore_case(w, v); }); });
}

// Owner of the `stage_dpi` lists (Rust `Vec::leak`): filled once, never freed.
std::deque<std::vector<uint32_t>>& stage_lists() {
    static std::deque<std::vector<uint32_t>> all;
    return all;
}

// Records -> brands; each brand with `auto` ends in its Auto entry.
std::vector<Brand> from_data(data::Data d) {
    const std::vector<data::BrandRec>& recs = d.brands;
    std::vector<Brand> brands;
    for (const data::BrandRec& r : recs) {
        brands.push_back(Brand{r.id, r.name, r.label, r.in_names, r.verified, r.receivers, {}});
    }

    for (data::MouseRec& m : d.mice) {
        const auto it = std::ranges::find_if(recs, [&](const data::BrandRec& r) { return r.id == m.brand; });
        if (it == recs.end()) {
            continue;
        }
        const size_t i = static_cast<size_t>(it - recs.begin());
        const Family family = m.family.value_or(recs[i].family);
        // A model checked on hardware through the auto entry is full here too.
        const Support support = names_any(recs[i].verified, m.model) ? Support::Full : m.support;
        const std::vector<uint32_t>& stages = stage_lists().emplace_back(std::move(m.stage_dpi));
        brands[i].models.push_back(Model{
            .id = std::string(m.brand) + "/" + slug(m.model),
            .brand = recs[i].id,
            .name = m.model,
            .entry = Entry::Named,
            .vid = m.vid,
            .pids = std::move(m.pids),
            .family = family,
            .support = support,
            .caps = caps_of(family),
            .stage_dpi = stages,
            .dpi = std::move(m.dpi),
            .rates = std::move(m.rates),
            .buttons = m.buttons,
            .layout = m.layout,
        });
    }

    for (size_t i = 0; i < brands.size(); i++) {
        const data::BrandRec& r = recs[i];
        if (!r.auto_) {
            continue;
        }
        brands[i].models.push_back(Model{
            .id = std::string(r.id) + "/auto",
            .brand = r.id,
            .name = "",
            .entry = Entry::Auto,
            .vid = *r.auto_,
            .pids = {},
            .family = r.family,
            .support = AUTO_SUPPORT,
            .caps = caps_of(r.family),
            .stage_dpi = {},
            .dpi = std::nullopt,
            .rates = {},
            .buttons = std::nullopt,
            .layout = std::nullopt,
        });
    }
    return brands;
}

// "Other brand › Other mouse": any mouse, statistics only.
Brand other_brand() {
    Model other{
        .id = std::string(store::GENERIC_DEVICE),
        .brand = "other",
        .name = "",
        .entry = Entry::Other,
        .vid = 0,
        .pids = {},
        .family = Family::NoDriver,
        .support = Support::StatsOnly,
        .caps = CAPS_NONE,
        .stage_dpi = {},
        .dpi = std::nullopt,
        .rates = {},
        .buttons = std::nullopt,
        .layout = std::nullopt,
    };
    Brand b{"other", "", T::OtherBrand, false, {}, {}, {}};
    b.models.push_back(std::move(other));
    return b;
}

// The data file's brands, then "Other brand". A broken file (the tests
// parse it) leaves only "Other mouse" instead of failing at startup.
std::vector<Brand> build() {
    auto parsed = data::parse(MICE);
    std::vector<Brand> brands = parsed ? from_data(std::move(*parsed)) : std::vector<Brand>{};
    brands.push_back(other_brand());
    return brands;
}

// Receiver ids many of the brand's mice share; empty unless this
// entry has the brand's auto vendor id.
std::span<const uint16_t> shared(const Model& self) {
    const Brand& brand = brand_of(self);
    const bool auto_vid = std::ranges::any_of(brand.models, [&](const Model& m) { return m.entry == Entry::Auto && m.vid == self.vid; });
    if (auto_vid) {
        return brand.receivers;
    }
    return {};
}

bool contains(std::span<const uint16_t> s, uint16_t v) {
    return std::ranges::find(s, v) != s.end();
}

} // namespace

#ifndef NDEBUG
// Debug builds: a layout as written in the data file, e.g.
// "left 4, top 2, sniper" (to look at the drawing of any mouse).
std::optional<Layout> parse_layout(std::string_view text) {
    const auto l = data::layout(text);
    if (!l) {
        return std::nullopt;
    }
    return *l;
}
#endif

// ---- Family ---------------------------------------------------------------------

namespace family {

bool has_driver(Family self) {
    return self != Family::TelinkM022 && self != Family::NoDriver;
}

mouse::Target target(Family self) {
    switch (self) {
    case Family::TelinkM022:
        return mouse::target::Lionel{};
    case Family::Hidpp:
        return mouse::target::Hidpp{};
    case Family::Razer:
        return mouse::target::Razer{};
    case Family::Eternico:
        return mouse::target::Eternico{};
    case Family::Sinowealth:
        return mouse::target::Sinowealth{};
    case Family::SteelSeries:
        return mouse::target::SteelSeries{};
    case Family::OemHid:
        return mouse::target::OemHid{};
    case Family::Roccat:
        return mouse::target::Roccat{};
    case Family::Corsair:
        return mouse::target::Corsair{};
    case Family::Asus:
        return mouse::target::Asus{};
    case Family::NoDriver:
        return mouse::target::Nothing{};
    }
    util::unreachable();
}

} // namespace family

// ---- Brand ------------------------------------------------------------------------

std::string Brand::title() const {
    if (label) {
        return std::string(i18n::tr(*label));
    }
    return std::string(name);
}

Support Brand::best() const {
    if (models.empty()) {
        return Support::StatsOnly;
    }
    return std::ranges::min(models, {}, [](const Model& m) { return m.support; }).support;
}

// ---- catalogue ----------------------------------------------------------------------

std::string_view migrate_id(std::string_view id) {
    for (const auto& [old, new_] : OLD_IDS) {
        if (old == id) {
            return new_;
        }
    }
    return id;
}

// "Katar Pro XT" -> "katar-pro-xt".
std::string slug(std::string_view name) {
    std::string out;
    for (size_t i = 0; i < name.size();) {
        const char32_t c = utf8::next(name, i);
        if (is_alnum(c)) {
            out.push_back(ascii_lower(static_cast<char>(c)));
        } else if (!out.empty() && !out.ends_with('-')) {
            out.push_back('-');
        }
    }
    while (out.ends_with('-')) {
        out.pop_back();
    }
    return out;
}

std::span<const Brand> brands() {
    static const std::vector<Brand> CATALOGUE = build();
    return CATALOGUE;
}

std::vector<Family> families_for(uint16_t vid) {
    std::vector<Family> out;
    for (const Model& m : models()) {
        if (m.vid == vid && std::ranges::find(out, m.family) == out.end()) {
            out.push_back(m.family);
        }
    }
    return out;
}

#ifdef WHISKER_TESTS
const Model* listed_as(uint16_t vid, std::optional<uint16_t> pid, std::string_view name) {
    const auto pid_ok = [&](const Model& m) {
        if (!pid) {
            return m.pids.empty();
        }
        return std::ranges::any_of(m.pids, [&](const auto& q) { return q.first == *pid; });
    };
    for (const Model& m : models()) {
        if (m.entry == Entry::Named && m.vid == vid && pid_ok(m) && name.ends_with(m.name)) {
            return &m;
        }
    }
    return nullptr;
}

std::expected<size_t, std::string> check_data(std::string_view src) {
    const auto d = data::parse(src);
    if (!d) {
        return std::unexpected(d.error().to_string());
    }
    return d->mice.size();
}
#endif

const Model& default_model() {
    return brands()[0].models[0];
}

const Brand& brand_of(const Model& m) {
    for (const Brand& b : brands()) {
        if (b.id == m.brand) {
            return b;
        }
    }
    return brands()[0];
}

Support support_of(const Model& m, std::string_view reported) {
    if (m.entry != Entry::Auto) {
        return m.support;
    }
    return names_any(brand_of(m).verified, reported) ? Support::Full : m.support;
}

const Model* by_id(std::string_view id) {
    id = migrate_id(id);
    for (const Model& m : models()) {
        if (m.id == id && m.entry != Entry::Other) {
            return &m;
        }
    }
    return nullptr;
}

const Model* entry(std::string_view id) {
    id = migrate_id(id);
    for (const Model& m : models()) {
        if (m.id == id) {
            return &m;
        }
    }
    return nullptr;
}

Match match_device(const DeviceInfo& d) {
    std::vector<const Model*> named;
    const Model* auto_ = nullptr;
    for (const Model& m : models()) {
        if (m.entry == Entry::Named && m.vid == d.vid && std::ranges::any_of(m.pids, [&](const auto& p) { return p.first == d.pid; })) {
            named.push_back(&m);
        }
        if (auto_ == nullptr && m.entry == Entry::Auto && m.vid == d.vid) {
            auto_ = &m;
        }
    }

    if (named.size() == 1) {
        return match::Known{named[0]};
    }
    if (auto_ != nullptr) {
        return match::Known{auto_};
    }
    if (!named.empty()) {
        return match::Known{named[0]};
    }
    for (const Model& m : models()) {
        if (m.entry == Entry::Named && m.vid == d.vid) {
            return match::Guess{&m};
        }
    }
    return match::Unknown{};
}

// ---- Model --------------------------------------------------------------------------

std::string Model::full_name() const {
    const Brand& owner = brand_of(*this);
    if (owner.in_names && !name.empty()) {
        return std::string(name);
    }
    return std::string(util::trim(owner.title() + " " + std::string(name)));
}

std::string Model::title() const {
    switch (entry) {
    case Entry::Named:
        return std::string(name);
    case Entry::Auto: {
        const std::string owner = brand_of(*this).title();
        return i18n::fill(i18n::tr(T::OtherBrandMouse), {std::string_view(owner)});
    }
    case Entry::Other:
        return std::string(i18n::tr(T::OtherMouse));
    }
    util::unreachable();
}

bool Model::on_receiver(const DeviceInfo& d) const {
    return d.vid == vid && contains(shared(*this), d.pid);
}

std::optional<Link> Model::link_of(uint16_t pid) const {
    if (contains(shared(*this), pid)) {
        return Link::Receiver;
    }
    for (const auto& [p, l] : pids) {
        if (p == pid) {
            return l;
        }
    }
    return std::nullopt;
}

Pick Model::pick(std::optional<std::pair<uint16_t, uint16_t>> usb) const {
    std::vector<uint16_t> out;
    if (usb && usb->first == vid) {
        out.push_back(usb->second);
    } else if (entry == Entry::Auto) {
        // Any product of the vendor.
    } else {
        for (const auto& [p, l] : pids) {
            out.push_back(p);
        }
        const auto s = shared(*this);
        out.insert(out.end(), s.begin(), s.end());
    }
    return Pick{vid, std::move(out)};
}

std::optional<std::string_view> sensor_name(uint8_t code) {
    for (const auto& s : protocol::SENSORS) {
        if (s.id == code) {
            return s.name;
        }
    }
    return std::nullopt;
}

std::string bcd_version(uint16_t v) {
    return util::format("%x.%02x", static_cast<unsigned>(v >> 8), static_cast<unsigned>(v & 0xFF));
}

} // namespace devices

#ifdef WHISKER_TESTS
#include <cstdio>

#include "drivers/asus.hpp"
#include "drivers/corsair.hpp"
#include "drivers/eternico.hpp"
#include "drivers/hidpp.hpp"
#include "drivers/oemhid.hpp"
#include "drivers/razer.hpp"
#include "drivers/roccat.hpp"
#include "drivers/sinowealth.hpp"
#include "drivers/steelseries.hpp"
#include "test.hpp"

namespace devices {
namespace {

DeviceInfo dev(uint16_t vid, uint16_t pid) {
    DeviceInfo d;
    d.vid = vid;
    d.pid = pid;
    return d;
}

// Rust `{:?}` of the enums the tests and the snapshot print.
std::string_view debug(Family f) {
    constexpr std::array<std::string_view, 11> NAMES = {"TelinkM022", "Hidpp", "Razer", "Eternico", "Sinowealth", "SteelSeries",
                                                        "OemHid", "Roccat", "Corsair", "Asus", "NoDriver"};
    return NAMES[static_cast<size_t>(f)];
}
std::string_view debug(Support s) {
    constexpr std::array<std::string_view, 4> NAMES = {"Full", "Experimental", "Partial", "StatsOnly"};
    return NAMES[static_cast<size_t>(s)];
}
std::string_view debug(Entry e) {
    constexpr std::array<std::string_view, 3> NAMES = {"Named", "Auto", "Other"};
    return NAMES[static_cast<size_t>(e)];
}
std::string_view debug(Link l) {
    return l == Link::Receiver ? "Receiver" : "Cable";
}
std::string_view debug(DpiUi d) {
    constexpr std::array<std::string_view, 3> NAMES = {"None", "Stages", "Single"};
    return NAMES[static_cast<size_t>(d)];
}
// Only the labels the catalogue can hold (`LABELS` in data.cpp, `OtherBrand`).
std::string debug(std::optional<T> t) {
    if (!t) {
        return "None";
    }
    if (*t == T::BrandOem) {
        return "Some(BrandOem)";
    }
    if (*t == T::OtherBrand) {
        return "Some(OtherBrand)";
    }
    return "Some(?)";
}
std::string debug(bool b) {
    return b ? "true" : "false";
}
// Rust `{:?}` of a `&str`: quoted, `"` `\` and controls escaped.
std::string debug(std::string_view s) {
    std::string out = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (c == '\n') {
            out += "\\n";
        } else if (c == '\t') {
            out += "\\t";
        } else if (c == '\r') {
            out += "\\r";
        } else if (static_cast<uint8_t>(c) < 0x20 || c == 0x7F) {
            out += util::format("\\u{%x}", static_cast<unsigned>(static_cast<uint8_t>(c)));
        } else {
            out += c;
        }
    }
    return out + "\"";
}
std::string debug(const Caps& c) {
    return "Caps { dpi: " + std::string(debug(c.dpi)) + ", polling: " + debug(c.polling) + ", extras: " + debug(c.extras) +
           ", lighting: " + debug(c.lighting) + ", buttons: " + debug(c.buttons) + ", battery: " + debug(c.battery) + " }";
}
std::string debug(const Match& m) {
    if (std::holds_alternative<match::Guess>(m)) {
        return "Guess(" + std::get<match::Guess>(m)._0->id + ")";
    }
    if (std::holds_alternative<match::Unknown>(m)) {
        return "Unknown";
    }
    return "Known(" + std::get<match::Known>(m)._0->id + ")";
}

std::string known_id(uint16_t vid, uint16_t pid) {
    const Match m = match_device(dev(vid, pid));
    if (const auto* k = std::get_if<match::Known>(&m)) {
        return k->_0->id;
    }
    return debug(m);
}

constexpr uint16_t LOGITECH = 0x046D;
constexpr uint16_t RAZER = 0x1532;
constexpr uint16_t BOLT = 0xC548;

uint16_t eternico_vid() {
    return drivers::eternico::VID;
}

TEST(matches_models_brands_and_unknown) {
    const auto known = [](uint16_t vid, uint16_t pid) { return known_id(vid, pid); };
    CHECK_EQ(known(0x248A, 0x5B2F), "whiteshark/lionel");
    // Unlisted product of a vendor with a driver: its auto entry.
    CHECK_EQ(known(0x248A, 0x1234), "whiteshark/auto");
    CHECK_EQ(known(0x046D, 0xC539), "logitech/auto");
    CHECK_EQ(known(0x1B1C, 0x1B81), "corsair/dark-core-rgb-pro");
    // One product id, several firmwares: the driver tells them apart.
    CHECK_EQ(known(0x258A, 0x0027), "sinowealth/auto");
    // Eternico has no vendor-wide driver: a guess.
    CHECK(std::holds_alternative<match::Guess>(match_device(dev(eternico_vid(), 0x0001))));
    CHECK(match_device(dev(0x0458, 0x0007)) == Match(match::Unknown{}));
}

TEST(razer_models_by_product_id) {
    CHECK_EQ(known_id(RAZER, 0x0084), "razer/deathadder-v2");
    // Cable and dongle of one model.
    CHECK_EQ(known_id(RAZER, 0x007A), "razer/viper-ultimate");
    CHECK_EQ(known_id(RAZER, 0x007B), "razer/viper-ultimate");
    const Model& viper = util::must(by_id("razer/viper-ultimate"));
    CHECK(viper.link_of(0x007A) == std::optional(Link::Cable));
    CHECK(viper.link_of(0x007B) == std::optional(Link::Receiver));
    CHECK_EQ(viper.full_name(), "Razer Viper Ultimate");
    // Unlisted product: the brand's auto entry.
    CHECK_EQ(known_id(RAZER, 0xFFF0), "razer/auto");
}

TEST(logitech_cable_ids_name_the_model) {
    CHECK_EQ(known_id(LOGITECH, 0xC08B), "logitech/g502-se-hero");
    CHECK_EQ(known_id(LOGITECH, 0xC08A), "logitech/mx-vertical");
}

// Many mice pair with one receiver: the receiver never names a model.
TEST(shared_receivers_pick_the_brand_entry) {
    const auto b = std::ranges::find_if(brands(), [](const Brand& x) { return x.id == "logitech"; });
    CHECK(b != brands().end());
    if (b == brands().end()) {
        return;
    }
    const Brand& brand = *b;
    CHECK(contains(brand.receivers, BOLT));
    for (uint16_t pid : brand.receivers) {
        if (known_id(LOGITECH, pid) != "logitech/auto") {
            ::test::fail(__FILE__, __LINE__, util::format("%04X", pid).c_str());
        }
    }

    // A named model opens through its cable id or any shared receiver.
    const Model& master = util::must(by_id("logitech/mx-master-3"));
    const Pick pick = master.pick(std::nullopt);
    CHECK(pick.allows(LOGITECH, BOLT) && pick.allows(LOGITECH, 0xB023));
    CHECK(!pick.allows(LOGITECH, 0xC08B));
    CHECK(master.link_of(BOLT) == std::optional(Link::Receiver));
    CHECK(master.on_receiver(dev(LOGITECH, BOLT)));
    CHECK(!master.on_receiver(dev(LOGITECH, 0xB023)));
    CHECK(!master.on_receiver(dev(RAZER, BOLT)));

    // The auto entry still takes any product of the vendor.
    CHECK(util::must(by_id("logitech/auto")).pick(std::nullopt).allows(LOGITECH, 0xC08B));
    CHECK(util::must(by_id("logitech/auto")).link_of(BOLT) == std::optional(Link::Receiver));
}

TEST(verified_words_upgrade_named_models) {
    CHECK(util::must(by_id("logitech/marathon-m705")).support == Support::Full);
    CHECK(util::must(by_id("logitech/m510")).support == Support::Full);
    CHECK(util::must(by_id("logitech/mx-master-3")).support == Support::Experimental);
    CHECK(util::must(by_id("razer/deathadder-v2")).support == Support::Experimental);
}

TEST(razer_and_logitech_list_their_models) {
    const auto named = [](std::string_view brand) {
        size_t n = 0;
        for (const Model& m : models()) {
            n += m.brand == brand && m.entry == Entry::Named ? 1 : 0;
        }
        return n;
    };
    CHECK(named("razer") >= 50);
    CHECK(named("logitech") >= 30);
}

TEST(catalogue_is_brand_then_model) {
    std::vector<std::string> names;
    for (const Brand& b : brands()) {
        names.push_back(b.title());
    }
    CHECK_EQ(names.size(), size_t{13});
    CHECK_EQ(names[0], "White Shark");
    CHECK(brands().back().models[0].entry == Entry::Other);

    // Ids are unique and stable.
    std::vector<std::string_view> ids;
    for (const Model& m : models()) {
        ids.push_back(m.id);
    }
    const size_t n = ids.size();
    std::ranges::sort(ids);
    const auto [first, last] = std::ranges::unique(ids);
    ids.erase(first, last);
    CHECK_EQ(ids.size(), n);

    // Brands with a vendor-wide driver end in their auto entry.
    for (const Brand& b : brands()) {
        if (b.id == "eternico" || b.id == "other") {
            continue;
        }
        if (b.models.back().entry != Entry::Auto) {
            ::test::fail(__FILE__, __LINE__, std::string(b.id).c_str());
        }
    }
    // Driver tables fill the brands: cable and receiver ids merge.
    const Model& dark_core = util::must(by_id("corsair/dark-core-rgb-pro"));
    CHECK_EQ(dark_core.pids.size(), size_t{2});
    CHECK_EQ(util::must(by_id("asus/chakram-x")).full_name(), "ASUS ROG Chakram X");
    CHECK_EQ(util::must(by_id("glorious/model-o-eternal")).vid, uint16_t{0x3794});
    CHECK(std::ranges::any_of(models(), [](const Model& m) { return m.brand == "sinowealth" && m.full_name() == "Marvo Scorpion G961"; }));

    // Support per model; the brand dot shows the best one.
    CHECK(util::must(by_id("eternico/aet-ms480b")).support == Support::Partial);
    CHECK(util::must(by_id("eternico/aet-mvs490b")).support == Support::StatsOnly);
    CHECK(brands()[0].best() == Support::Full);
}

TEST(verified_models_of_auto_entries) {
    const Model& logitech = util::must(by_id("logitech/auto"));
    CHECK(support_of(logitech, "Logitech Marathon Mouse/Performance Plus M705") == Support::Full);
    CHECK(support_of(logitech, "G502 HERO") == Support::Experimental);
    // Whole words only: "M7050" is another mouse.
    CHECK(support_of(logitech, "Wireless Mouse M7050") == Support::Experimental);
    CHECK(support_of(logitech, "") == Support::Experimental);
}

TEST(old_ids_still_resolve) {
    CHECK_EQ(migrate_id("razer"), "razer/auto");
    CHECK_EQ(migrate_id("corsair/katar-pro"), "corsair/katar-pro");
    for (const auto& [old, new_] : OLD_IDS) {
        const Model* m = by_id(old);
        if (m == nullptr || m->id != new_) {
            ::test::fail(__FILE__, __LINE__, std::string(old).c_str());
        }
    }
    CHECK(by_id(store::GENERIC_DEVICE) == nullptr);
}

TEST(embedded_data_parses) {
    const auto d = data::parse(MICE);
    if (!d) {
        ::test::fail(__FILE__, __LINE__, ("data/mice.toml " + d.error().to_string()).c_str());
    }
}

// Vendor ids each driver opens; `None` = the family is not tied to
// one vendor table here.
std::optional<std::vector<uint16_t>> driver_vids(Family f) {
    using namespace drivers;
    switch (f) {
    case Family::TelinkM022:
        return std::vector<uint16_t>{protocol::VENDOR_ID};
    case Family::Hidpp:
        return std::vector<uint16_t>{hidpp::VID};
    case Family::Razer:
        return std::vector<uint16_t>{razer::VID};
    case Family::Eternico:
        return std::vector<uint16_t>{eternico::VID};
    case Family::Sinowealth:
        return std::vector<uint16_t>(sinowealth::VIDS.begin(), sinowealth::VIDS.end());
    case Family::SteelSeries:
        return std::vector<uint16_t>{steelseries::VID};
    case Family::OemHid:
        return std::vector<uint16_t>(oemhid::VIDS.begin(), oemhid::VIDS.end());
    case Family::Roccat:
        return std::vector<uint16_t>{roccat::VID};
    case Family::Corsair:
        return std::vector<uint16_t>{corsair::VID};
    case Family::Asus:
        return std::vector<uint16_t>{asus::VID};
    case Family::NoDriver:
        return std::nullopt;
    }
    util::unreachable();
}

TEST(every_model_has_its_driver) {
    for (const Model& m : models()) {
        const auto vids = driver_vids(m.family);
        const bool ok = vids ? contains(*vids, m.vid) : m.support == Support::StatsOnly;
        if (!ok) {
            ::test::fail(__FILE__, __LINE__, util::format("%s %04X", m.id.c_str(), m.vid).c_str());
        }
    }

    // Vendor-wide drivers without a model table: their auto entry.
    for (Family f : {Family::Hidpp, Family::Razer}) {
        const uint16_t vid = util::must(driver_vids(f))[0];
        if (!std::ranges::any_of(models(), [&](const Model& m) { return m.entry == Entry::Auto && m.vid == vid && m.family == f; })) {
            ::test::fail(__FILE__, __LINE__, std::string(debug(f)).c_str());
        }
    }
}

// Families that tell models on one product id apart by firmware.
constexpr std::array<Family, 1> SHARED_PID_FAMILIES = {Family::Sinowealth};

TEST(product_ids_are_unique) {
    struct Seen {
        uint16_t vid;
        uint16_t pid;
        const Model* m;
    };
    std::vector<Seen> seen;
    for (const Model& m : models()) {
        if (m.entry != Entry::Named) {
            continue;
        }
        for (const auto& [pid, link] : m.pids) {
            const auto clash = std::ranges::find_if(seen, [&](const Seen& s) { return s.vid == m.vid && s.pid == pid; });
            if (clash != seen.end()) {
                const bool shared = std::ranges::find(SHARED_PID_FAMILIES, m.family) != SHARED_PID_FAMILIES.end() && clash->m->family == m.family;
                if (!shared) {
                    ::test::fail(__FILE__, __LINE__, util::format("%04X:%04X in %s and %s", m.vid, pid, clash->m->id.c_str(), m.id.c_str()).c_str());
                }
            }
            seen.push_back(Seen{m.vid, pid, &m});
        }
    }
}

TEST(families_by_vendor) {
    CHECK((families_for(0x05AC) == std::vector<Family>{Family::NoDriver}));
    CHECK((families_for(0x1D57) == std::vector<Family>{Family::Eternico}));
    CHECK((families_for(0x258A) == std::vector<Family>{Family::Sinowealth}));
    CHECK(families_for(0x0458).empty());
}

TEST(every_model_says_where_its_buttons_are) {
    // The one named entry that is no mouse.
    constexpr std::string_view RECEIVER = "corsair/slipstream-receiver";
    for (const Model& m : models()) {
        if (m.entry != Entry::Named || m.id == RECEIVER) {
            continue;
        }
        if (!m.layout) {
            ::test::fail(__FILE__, __LINE__, (m.id + " has no layout").c_str());
        }
        if (!m.buttons) {
            ::test::fail(__FILE__, __LINE__, (m.id + " has no button count").c_str());
        }
    }
    // Entries that are not one model get the usual drawing.
    CHECK(std::ranges::all_of(models(), [](const Model& m) { return m.entry == Entry::Named || !m.layout; }));

    CHECK(util::must(by_id("whiteshark/lionel")).layout == std::optional(layout::GENERIC));
    const Layout g502 = util::must(util::must(by_id("logitech/g502")).layout);
    CHECK((std::tuple{g502.left, g502.top, g502.edge, g502.tilt, g502.sniper} == std::tuple<uint8_t, uint8_t, uint8_t, bool, bool>{2, 1, 2, true, true}));
    const Layout naga = util::must(util::must(by_id("razer/naga-left-handed-edition-2020")).layout);
    CHECK((std::pair{naga.grid, naga.hand} == std::pair{uint8_t{8}, Hand::Left}));
    Layout pebble = layout::PLAIN;
    pebble.hand = Hand::Ambi;
    CHECK(util::must(by_id("logitech/pebble-m350")).layout == std::optional(pebble));
}

TEST(data_fills_the_new_fields) {
    const Model& chakram = util::must(by_id("asus/chakram-x"));
    CHECK(chakram.dpi == std::optional<DpiRange>(drivers::dpi_range::Steps{100, 36000, 100}));
    CHECK_EQ(chakram.rates.size(), size_t{4});
    CHECK(chakram.buttons == std::optional<uint8_t>(uint8_t{14}));
    const auto stages = util::must(by_id("eternico/aet-ms480b")).stage_dpi;
    CHECK((std::vector<uint32_t>(stages.begin(), stages.end()) == std::vector<uint32_t>{1200, 2400, 3200, 6400}));
}

// Pinned text form of the whole catalogue.
constexpr unsigned char SNAPSHOT_BYTES[] = {
#embed "src/devices/snapshot.txt"
};
const std::string_view SNAPSHOT(reinterpret_cast<const char*>(SNAPSHOT_BYTES), sizeof SNAPSHOT_BYTES);
constexpr const char* SNAPSHOT_PATH = "src/devices/snapshot.txt";

// One line per brand and per model, every catalogue field.
std::string dump() {
    std::string out;
    for (const Brand& b : brands()) {
        std::string receivers;
        for (uint16_t p : b.receivers) {
            receivers += (receivers.empty() ? "" : ",") + util::format("%04X", p);
        }
        out += "brand " + std::string(b.id) + " name=" + debug(b.name) + " label=" + debug(b.label) + " in_names=" + debug(b.in_names) +
               " receivers=[" + receivers + "]\n";
        for (const Model& m : b.models) {
            std::string pids;
            for (const auto& [p, l] : m.pids) {
                pids += (pids.empty() ? "" : ",") + util::format("%04X", p) + (l ? ":" + std::string(debug(*l)) : "");
            }
            std::string stages = "[";
            for (uint32_t s : m.stage_dpi) {
                stages += (stages.size() > 1 ? ", " : "") + std::to_string(s);
            }
            stages += "]";
            out += "  " + m.id + " brand=" + std::string(m.brand) + " name=" + debug(m.name) + " entry=" + std::string(debug(m.entry)) +
                   " vid=" + util::format("%04X", m.vid) + " pids=[" + pids + "] family=" + std::string(debug(m.family)) +
                   " support=" + std::string(debug(m.support)) + " caps=" + debug(m.caps) + " stage_dpi=" + stages + "\n";
        }
    }
    return out;
}

// Rust `s.replace("\r\n", "\n")`.
std::string unix_lines(std::string_view s) {
    std::string out;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '\r' && i + 1 < s.size() && s[i + 1] == '\n') {
            continue;
        }
        out += s[i];
    }
    return out;
}

TEST(catalogue_matches_snapshot) {
    CHECK_EQ(dump(), unix_lines(SNAPSHOT));
}

// Rewrites the snapshot: `tests --ignored write_snapshot`.
TEST_IGNORED(write_snapshot) {
    const std::string text = dump();
    FILE* f = std::fopen(SNAPSHOT_PATH, "wb");
    CHECK(f != nullptr);
    if (f == nullptr) {
        return;
    }
    CHECK_EQ(std::fwrite(text.data(), 1, text.size(), f), text.size());
    std::fclose(f);
}

TEST(versions_and_sensors) {
    CHECK_EQ(bcd_version(0x0177), "1.77");
    CHECK(sensor_name(0x25) == std::optional<std::string_view>("PixArt PAW3325"));
    CHECK(sensor_name(0x00) == std::nullopt);
}

// Linux udev rule shipped with the app: hidraw access per vendor.
constexpr unsigned char UDEV_BYTES[] = {
#embed "bundle/linux/70-whisker.rules"
};
const std::string_view UDEV_RULES(reinterpret_cast<const char*>(UDEV_BYTES), sizeof UDEV_BYTES);

// `0003:046D:*` style match of one vendor in the rules file.
bool has_rule(uint16_t vid) {
    const std::string needle = util::format(":%04X:", vid);
    for (std::string_view l : util::split(UDEV_RULES, '\n')) {
        if (util::trim(l).starts_with('#')) {
            continue;
        }
        if (l.find(needle) != std::string_view::npos) {
            return true;
        }
    }
    return false;
}

TEST(udev_rule_covers_every_driver_vendor) {
    // Every vendor a driver opens over hidraw needs a rule.
    for (const Model& m : models()) {
        if (m.family != Family::NoDriver && !has_rule(m.vid)) {
            ::test::fail(__FILE__, __LINE__, util::format("%s %04X missing in 70-whisker.rules", m.id.c_str(), m.vid).c_str());
        }
    }
    // Vendors only counted for statistics stay closed (Apple keyboards).
    const auto driven = [](uint16_t vid) { return std::ranges::any_of(models(), [&](const Model& m) { return m.vid == vid && m.family != Family::NoDriver; }); };
    for (const Model& m : models()) {
        if (m.family == Family::NoDriver && !driven(m.vid) && has_rule(m.vid)) {
            ::test::fail(__FILE__, __LINE__, util::format("%s %04X must not be in 70-whisker.rules", m.id.c_str(), m.vid).c_str());
        }
    }
}

} // namespace
} // namespace devices
#endif
