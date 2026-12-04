// SteelSeries mice (experimental, untested on hardware). Protocol from
// rivalcfg (github.com/flozz/rivalcfg, WTFPL): plain output reports,
// report id 0, on one USB interface per model.
//
//   output report:  00 | command… | args… | zero padding to the report size
//   e.g. Rival 3 DPI 200 as the only preset:  00 | 0B 00 | 01 01 04
//                                                  cmd    count preset code
//   Aerox-style 2.4 GHz dongles: command[0] |= 0x40, each write is answered
//   by a 64-byte reply that is read and dropped.
//
// The mice are write-only: nothing reads DPI or report rate back, only
// battery (some models) and firmware (some models). Settings are saved to
// flash after each change, as `rivalcfg` does.
#include "drivers/steelseries.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <initializer_list>
#include <string>
#include <string_view>
#include <thread>
#include <variant>

#include "util.hpp"

namespace drivers::steelseries {

namespace {

using hid_link::raw::Channel;
using hid_link::raw::Interface;
using std::chrono::milliseconds;

constexpr uint8_t REPORT_ID = 0x00;
// Set in command[0] for Aerox-style 2.4 GHz dongles.
constexpr uint8_t WIRELESS_FLAG = 0x40;
// Large enough for any input report of these mice, including the
// 64-byte dongle readback (ReadFile needs at least the report size).
constexpr size_t READ_LEN = 1025;
// rivalcfg reads replies with a 200 ms timeout.
constexpr milliseconds REPLY_WAIT{200};
constexpr milliseconds WRITE_WAIT{200};
// Pause after each command; faster sequences can hang some models.
constexpr milliseconds COMMAND_DELAY{50};
constexpr milliseconds DRAIN_WAIT{5};
constexpr size_t DRAIN_MAX = 8;
constexpr uint16_t VENDOR_PAGE = 0xFF00;
// We always write a single DPI preset and select it.
constexpr uint8_t ONE_PRESET = 1;
// Preset slots of the `xxyy` layout (unused slots are zero).
constexpr size_t XXYY_SLOTS = 5;
// Legacy mice hold two presets toggled by the DPI button.
constexpr std::array<uint8_t, 2> LEGACY_STAGES = {1, 2};
constexpr uint8_t FULL = 100;
constexpr std::string_view PROTOCOL = "SteelSeries (experimental)";

// Rust `&'static [T]` written inline in the model table: a short list
// stored by value (at most N items).
template <class T, size_t N>
struct Small {
    std::array<T, N> v{};
    size_t n = 0;

    constexpr Small() = default;
    constexpr Small(std::initializer_list<T> l) {
        if (l.size() > N) {
            util::unreachable();
        }
        for (T x : l) {
            v[n++] = x;
        }
    }

    constexpr std::span<const T> span() const {
        return std::span<const T>(v.data(), n);
    }
};

using Bytes = Small<uint8_t, 2>;
using Pids = Small<uint16_t, 4>;

// How DPI maps to the byte(s) sent.
namespace scale {
// Sensor lookup table: `codes[i]` is the code for `min + i * step`.
struct Table {
    uint32_t min_;
    uint32_t step;
    std::span<const uint8_t> codes;
};
// Linear: code = `base + (dpi - min) / step`.
struct Linear {
    uint32_t min_;
    uint32_t max_;
    uint32_t step;
    uint16_t base;
};
} // namespace scale
using Scale = std::variant<scale::Table, scale::Linear>;

// Layout of the X/Y codes of an X/Y preset command.
enum class XyLayout {
    // `x1 y1 x2 y2 …`
    Xyxy,
    // `x1 … x5 y1 … y5`
    Xxyy,
};

// DPI command family.
namespace dpi_ {
// `cmd, count, preset, code` (code is `width` bytes, little endian).
struct Preset {
    Bytes cmd;
    uint8_t first;
    size_t width;
    Scale scale;
};
// `cmd, count, preset, x/y codes` (1 byte each).
struct PresetXy {
    Bytes cmd;
    uint8_t first;
    XyLayout layout;
    Scale scale;
};
// One command per stage: `cmd, stage, code, suffix`.
struct Stages {
    Bytes cmd;
    Bytes suffix;
    Scale scale;
};
} // namespace dpi_
using Dpi = std::variant<dpi_::Preset, dpi_::PresetXy, dpi_::Stages>;

// Battery query and reply format.
enum class Battery {
    None,
    // `92` → `_ BB`: bit 7 charging, level = ((BB & 0x7F) - 1) * 5.
    Aerox,
    // `AA 01` → `LL _ CC`: level %, CC != 0 charging.
    Rival,
};

// How the mouse is attached.
enum class Link {
    Cable,
    // 2.4 GHz dongle using the cable command set.
    Radio,
    // Aerox-style 2.4 GHz dongle: wireless flag and readback.
    RadioFlag,
};

// Report rate table row (Hz, code).
struct Rate {
    uint32_t hz;
    uint8_t code;
};
using Rates = std::array<Rate, 4>;

// Firmware command and reply length.
struct Firmware {
    Bytes cmd;
    size_t len;
};

} // namespace

struct Model {
    std::string_view name;
    Pids pids;
    // USB interface number (Windows path `mi_XX`).
    uint8_t iface = 0;
    Link link = Link::Cable;
    Dpi dpi;
    Bytes rate_cmd;
    const Rates* rates = nullptr;
    Bytes save;
    Battery battery = Battery::None;
    // Command and reply length.
    std::optional<Firmware> firmware;
};

namespace {

// TrueMove Core codes, 200..=8500 step 100. The PMW3326 table is the
// first 71 entries (200..=7200).
constexpr std::array<uint8_t, 84> CORE_CODES = {
    0x04, 0x06, 0x08, 0x0B, 0x0D, 0x0F, 0x12, 0x14, 0x16, 0x19, 0x1B, 0x1D, 0x20, 0x22, 0x24, 0x27, //
    0x29, 0x2B, 0x2E, 0x30, 0x32, 0x34, 0x37, 0x39, 0x3B, 0x3E, 0x40, 0x42, 0x45, 0x47, 0x49, 0x4C, //
    0x4E, 0x50, 0x53, 0x55, 0x57, 0x5A, 0x5C, 0x5E, 0x61, 0x63, 0x65, 0x68, 0x6A, 0x6C, 0x6F, 0x71, //
    0x73, 0x76, 0x78, 0x7A, 0x7D, 0x7F, 0x81, 0x84, 0x86, 0x88, 0x8B, 0x8D, 0x8F, 0x92, 0x94, 0x96, //
    0x99, 0x9B, 0x9D, 0xA0, 0xA2, 0xA4, 0xA7, 0xA9, 0xAB, 0xAD, 0xB0, 0xB2, 0xB4, 0xB7, 0xB9, 0xBC, //
    0xBE, 0xC0, 0xC3, 0xC5,
};
constexpr size_t PMW3326_LEN = 71;

// TrueMove Air codes, 100..=18000 step 100.
constexpr std::array<uint8_t, 180> AIR_CODES = {
    0x00, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x10, 0x11, 0x12, //
    0x13, 0x14, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x1B, 0x1D, 0x1E, 0x1F, 0x20, 0x21, 0x23, 0x25, 0x26, //
    0x27, 0x28, 0x29, 0x2A, 0x2C, 0x2D, 0x2E, 0x2F, 0x30, 0x32, 0x33, 0x34, 0x35, 0x36, 0x38, 0x39, //
    0x3A, 0x3B, 0x3C, 0x3E, 0x3F, 0x40, 0x41, 0x42, 0x44, 0x45, 0x46, 0x47, 0x48, 0x4A, 0x4B, 0x4C, //
    0x4D, 0x4E, 0x50, 0x51, 0x52, 0x53, 0x54, 0x56, 0x57, 0x58, 0x59, 0x5A, 0x5C, 0x5D, 0x5E, 0x5F, //
    0x60, 0x62, 0x63, 0x64, 0x65, 0x66, 0x68, 0x69, 0x6A, 0x6B, 0x6C, 0x6E, 0x6F, 0x70, 0x71, 0x72, //
    0x74, 0x75, 0x76, 0x77, 0x78, 0x7A, 0x7B, 0x7C, 0x7D, 0x7E, 0x80, 0x81, 0x82, 0x83, 0x84, 0x86, //
    0x87, 0x88, 0x89, 0x8A, 0x8C, 0x8D, 0x8E, 0x8F, 0x90, 0x92, 0x93, 0x94, 0x95, 0x96, 0x98, 0x99, //
    0x9A, 0x9B, 0x9C, 0x9E, 0x9F, 0xA0, 0xA1, 0xA2, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8, 0xAA, 0xAB, 0xAC, //
    0xAD, 0xAE, 0xB0, 0xB1, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xBB, 0xBC, 0xBD, //
    0xBF, 0xC0, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7, 0xC9, 0xCA, 0xCB, 0xCC, 0xCD, 0xCF, 0xD0, 0xD1, //
    0xD2, 0xD3, 0xD5, 0xD6,
};

constexpr scale::Table CORE = {200, 100, CORE_CODES};
constexpr scale::Table PMW3326 = {200, 100, std::span<const uint8_t>(CORE_CODES).first(PMW3326_LEN)};
constexpr scale::Table AIR = {100, 100, AIR_CODES};
// Prime / Sensei Ten: 50..=18000 step 50 → 0x0001..=0x0168.
constexpr scale::Linear FINE = {50, 18000, 50, 1};
// Rival 310/600/650/700: 100..=12000 step 100 → 0x00..=0x77.
constexpr scale::Linear LEGACY = {100, 12000, 100, 0};

// Report rate codes (Hz, code).
constexpr Rates RATES_A = {{{125, 0x04}, {250, 0x03}, {500, 0x02}, {1000, 0x01}}};
constexpr Rates RATES_B = {{{125, 0x03}, {250, 0x02}, {500, 0x01}, {1000, 0x00}}};

const std::optional<Firmware> FW_10 = Firmware{{0x10, 0x00}, 2};
const std::optional<Firmware> FW_90 = Firmware{{0x90, 0x00}, 2};

// Aerox 3 Wireless / 5 / 5 Wireless / 9 Wireless, Prime Wireless, Rival 5.
const Dpi AIR_2D = dpi_::Preset{{0x2D}, 0, 1, AIR};

// Aerox 3W / 5W / 9W and Prime Wireless share one command set (cable).
Model aerox_w(std::string_view name, Pids pids, Link link) {
    return Model{
        .name = name,
        .pids = pids,
        .iface = 3,
        .link = link,
        .dpi = AIR_2D,
        .rate_cmd = {0x2B},
        .rates = &RATES_B,
        .save = {0x11, 0x00},
        .battery = Battery::Aerox,
        .firmware = std::nullopt,
    };
}

// Two-stage legacy mice (Rival 310/600/700/710, Sensei 310).
Model legacy(std::string_view name, Pids pids, Bytes dpi, Bytes rate, Bytes save) {
    return Model{
        .name = name,
        .pids = pids,
        .iface = 0,
        .link = Link::Cable,
        .dpi = dpi_::Stages{dpi, {0x00, 0x42}, LEGACY},
        .rate_cmd = rate,
        .rates = &RATES_A,
        .save = save,
        .battery = Battery::None,
        .firmware = std::nullopt,
    };
}

// Rust `Model { field: v, ..base }`.
Model with_fw(Model m, std::optional<Firmware> fw) {
    m.firmware = fw;
    return m;
}

// Rival 650 Wireless: legacy layout with its own stage command and battery.
Model rival650(Model m, Link link) {
    m.dpi = dpi_::Stages{{0x15}, {}, LEGACY};
    m.battery = Battery::Rival;
    m.link = link;
    return m;
}

// Supported models; one entry per command set and link.
const std::array<Model, 25> MODELS = {
    Model{
        .name = "Rival 3",
        .pids = {0x1824, 0x184C},
        .iface = 3,
        .link = Link::Cable,
        .dpi = dpi_::Preset{{0x0B, 0x00}, 1, 1, CORE},
        .rate_cmd = {0x04, 0x00},
        .rates = &RATES_A,
        .save = {0x09, 0x00},
        .battery = Battery::None,
        .firmware = FW_10,
    },
    Model{
        .name = "Rival 3 Gen 2",
        .pids = {0x1870},
        .iface = 3,
        .link = Link::Cable,
        .dpi = dpi_::PresetXy{{0x34}, 0, XyLayout::Xyxy, CORE},
        .rate_cmd = {0x2B},
        .rates = &RATES_A,
        .save = {0x11, 0x00},
        .battery = Battery::None,
        .firmware = std::nullopt,
    },
    Model{
        .name = "Rival 3 Wireless",
        .pids = {0x1830},
        .iface = 3,
        .link = Link::Radio,
        .dpi = dpi_::Preset{{0x20}, 1, 2, AIR},
        .rate_cmd = {0x17},
        .rates = &RATES_B,
        .save = {0x09},
        .battery = Battery::Rival,
        .firmware = FW_90,
    },
    Model{
        .name = "Rival 3 Wireless Gen 2",
        .pids = {0x1872},
        .iface = 3,
        .link = Link::Radio,
        .dpi = dpi_::PresetXy{{0x2C}, 1, XyLayout::Xxyy, AIR},
        .rate_cmd = {0x17},
        .rates = &RATES_B,
        .save = {0x09},
        .battery = Battery::Rival,
        .firmware = std::nullopt,
    },
    Model{
        .name = "Rival 5",
        .pids = {0x183C, 0x183E},
        .iface = 0,
        .link = Link::Cable,
        .dpi = AIR_2D,
        .rate_cmd = {0x2B},
        .rates = &RATES_A,
        .save = {0x11, 0x00},
        .battery = Battery::None,
        .firmware = std::nullopt,
    },
    Model{
        .name = "Aerox 3",
        .pids = {0x1836},
        .iface = 3,
        .link = Link::Cable,
        .dpi = dpi_::Preset{{0x2D}, 1, 1, CORE},
        .rate_cmd = {0x2B},
        .rates = &RATES_A,
        .save = {0x11, 0x00},
        .battery = Battery::None,
        .firmware = std::nullopt,
    },
    aerox_w("Aerox 3 Wireless", {0x183A, 0x187A}, Link::Cable),
    aerox_w("Aerox 3 Wireless", {0x1838, 0x1878}, Link::RadioFlag),
    Model{
        .name = "Aerox 5",
        .pids = {0x1850},
        .iface = 3,
        .link = Link::Cable,
        .dpi = AIR_2D,
        .rate_cmd = {0x2B},
        .rates = &RATES_A,
        .save = {0x11, 0x00},
        .battery = Battery::None,
        .firmware = std::nullopt,
    },
    aerox_w("Aerox 5 Wireless", {0x1854, 0x185E, 0x1862}, Link::Cable),
    aerox_w("Aerox 5 Wireless", {0x1852, 0x185C, 0x1860}, Link::RadioFlag),
    aerox_w("Aerox 9 Wireless", {0x185A, 0x1876}, Link::Cable),
    aerox_w("Aerox 9 Wireless", {0x1858, 0x1874}, Link::RadioFlag),
    aerox_w("Prime Wireless", {0x1842, 0x184A}, Link::Cable),
    aerox_w("Prime Wireless", {0x1840, 0x1848}, Link::RadioFlag),
    Model{
        .name = "Prime / Prime+",
        .pids = {0x182E, 0x182A, 0x1856, 0x182C},
        .iface = 0,
        .link = Link::Cable,
        .dpi = dpi_::Preset{{0x61}, 0, 2, FINE},
        .rate_cmd = {0x5D},
        .rates = &RATES_A,
        .save = {0x59},
        .battery = Battery::None,
        .firmware = std::nullopt,
    },
    Model{
        .name = "Prime Mini",
        .pids = {0x184D},
        .iface = 3,
        .link = Link::Cable,
        .dpi = dpi_::Preset{{0x2D}, 0, 2, FINE},
        .rate_cmd = {0x2B},
        .rates = &RATES_A,
        .save = {0x11, 0x00},
        .battery = Battery::None,
        .firmware = std::nullopt,
    },
    Model{
        .name = "Sensei Ten",
        .pids = {0x1832, 0x1834},
        .iface = 0,
        .link = Link::Cable,
        .dpi = dpi_::Preset{{0x55, 0x00}, 1, 2, FINE},
        .rate_cmd = {0x54, 0x00},
        .rates = &RATES_A,
        .save = {0x59, 0x00},
        .battery = Battery::None,
        .firmware = FW_90,
    },
    Model{
        .name = "Rival 110",
        .pids = {0x1729, 0x1816},
        .iface = 0,
        .link = Link::Cable,
        .dpi = dpi_::Stages{{0x03}, {}, PMW3326},
        .rate_cmd = {0x04, 0x00},
        .rates = &RATES_A,
        .save = {0x09, 0x00},
        .battery = Battery::None,
        .firmware = std::nullopt,
    },
    with_fw(legacy("Rival 310", {0x1720, 0x171E, 0x1736}, {0x53, 0x00}, {0x54, 0x00}, {0x59, 0x00}), FW_90),
    with_fw(legacy("Sensei 310", {0x1722}, {0x53, 0x00}, {0x54, 0x00}, {0x59, 0x00}), FW_90),
    legacy("Rival 600", {0x1724, 0x172E}, {0x03, 0x00}, {0x04, 0x00}, {0x09, 0x00}),
    with_fw(legacy("Rival 700 / 710", {0x1700, 0x1730}, {0x03, 0x00}, {0x04, 0x00}, {0x09, 0x00}), FW_10),
    rival650(legacy("Rival 650 Wireless", {0x172B}, {}, {0x17}, {0x09}), Link::Cable),
    rival650(legacy("Rival 650 Wireless", {0x1726}, {}, {0x17}, {0x09}), Link::Radio),
};

const Model* model(uint16_t pid) {
    for (const Model& m : MODELS) {
        if (std::ranges::find(m.pids.span(), pid) != m.pids.span().end()) {
            return &m;
        }
    }
    return nullptr;
}

// Code for the nearest supported DPI. Tables round ties down, linear
// scales up (as rivalcfg does). E.g. AIR 18000 → 0xD6, FINE 100 → 2.
uint16_t code(const Scale& self, uint32_t dpi) {
    if (const auto* t = std::get_if<scale::Table>(&self)) {
        const uint32_t max = t->min_ + t->step * (static_cast<uint32_t>(t->codes.size()) - 1);
        const uint32_t off = std::clamp(dpi, t->min_, max) - t->min_;
        uint32_t i = off / t->step;
        if ((off % t->step) * 2 > t->step) {
            i += 1;
        }
        // Rust indexes (and would panic); the clamp keeps `i` in range.
        if (i >= t->codes.size()) {
            util::unreachable();
        }
        return t->codes[i];
    }
    const auto& l = std::get<scale::Linear>(self);
    const uint32_t off = std::clamp(dpi, l.min_, l.max_) - l.min_;
    uint32_t i = off / l.step;
    if ((off % l.step) * 2 >= l.step) {
        i += 1;
    }
    return static_cast<uint16_t>(l.base + static_cast<uint16_t>(i));
}

DpiRange range(const Scale& self) {
    if (const auto* t = std::get_if<scale::Table>(&self)) {
        return dpi_range::Steps{t->min_, t->min_ + t->step * (static_cast<uint32_t>(t->codes.size()) - 1), t->step};
    }
    const auto& l = std::get<scale::Linear>(self);
    return dpi_range::Steps{l.min_, l.max_, l.step};
}

const Scale& scale_of(const Dpi& self) {
    return std::visit([](const auto& d) -> const Scale& { return d.scale; }, self);
}

void append(std::vector<uint8_t>& f, std::span<const uint8_t> s) {
    f.insert(f.end(), s.begin(), s.end());
}

// Command bytes (no report id) that make `dpi` the only active value.
// E.g. Rival 3, 200 → `[0B 00 01 01 04]`; Rival 310, 1000 →
// `[53 00 01 09 00 42]` and `[53 00 02 09 00 42]`.
std::vector<std::vector<uint8_t>> dpi_frames(const Dpi& dpi, uint32_t value) {
    const uint16_t c16 = code(scale_of(dpi), value);

    if (const auto* p = std::get_if<dpi_::Preset>(&dpi)) {
        std::vector<uint8_t> f;
        append(f, p->cmd.span());
        f.push_back(ONE_PRESET);
        f.push_back(p->first);
        const std::array<uint8_t, 2> le = {static_cast<uint8_t>(c16), static_cast<uint8_t>(c16 >> 8)};
        append(f, std::span(le).first(std::min(p->width, le.size())));
        return {f};
    }

    if (const auto* p = std::get_if<dpi_::PresetXy>(&dpi)) {
        const auto c = static_cast<uint8_t>(c16);
        std::vector<uint8_t> f;
        append(f, p->cmd.span());
        f.push_back(ONE_PRESET);
        f.push_back(p->first);
        if (p->layout == XyLayout::Xyxy) {
            f.push_back(c);
            f.push_back(c);
        } else {
            std::array<uint8_t, XXYY_SLOTS> axis{};
            axis[0] = c;
            append(f, axis);
            append(f, axis);
        }
        return {f};
    }

    const auto& s = std::get<dpi_::Stages>(dpi);
    std::vector<std::vector<uint8_t>> out;
    for (uint8_t stage : LEGACY_STAGES) {
        std::vector<uint8_t> f;
        append(f, s.cmd.span());
        f.push_back(stage);
        f.push_back(static_cast<uint8_t>(c16));
        append(f, s.suffix.span());
        out.push_back(std::move(f));
    }
    return out;
}

uint32_t abs_diff(uint32_t a, uint32_t b) {
    return a > b ? a - b : b - a;
}

// Report rate command for the nearest supported rate.
// E.g. Rival 3, 1000 Hz → `[04 00 01]`.
std::optional<std::vector<uint8_t>> rate_frame(const Model& m, uint32_t hz) {
    const Rates& rates = util::must(m.rates);
    // `min_by_key`: the first of equal distances wins.
    const auto best = std::ranges::min_element(rates, [&](const Rate& a, const Rate& b) { return abs_diff(a.hz, hz) < abs_diff(b.hz, hz); });
    if (best == rates.end()) {
        return std::nullopt;
    }
    std::vector<uint8_t> f;
    append(f, m.rate_cmd.span());
    f.push_back(best->code);
    return f;
}

// Applies the link's command marking. E.g. dongle: `2D …` → `6D …`.
std::vector<uint8_t> mark(Link link, std::vector<uint8_t> f) {
    if (link != Link::RadioFlag) {
        return f;
    }
    if (!f.empty()) {
        f.front() |= WIRELESS_FLAG;
    }
    return f;
}

// Output report `[00, data…, 0…]` of exactly `len` bytes (the size
// WriteFile requires). `None` if the data does not fit.
std::optional<std::vector<uint8_t>> report(std::span<const uint8_t> data, size_t len) {
    if (data.size() + 1 > len) {
        return std::nullopt;
    }
    std::vector<uint8_t> r(len, 0);
    r[0] = REPORT_ID;
    std::ranges::copy(data, r.begin() + 1);
    return r;
}

// Input report payload: Windows puts the report id first; drop it when
// it is 0 (no numbered reports), as hidapi does.
std::span<const uint8_t> payload(std::span<const uint8_t> r) {
    if (!r.empty() && r.front() == REPORT_ID) {
        return r.subspan(1);
    }
    return r;
}

struct Charge {
    uint8_t level;
    bool charging;
    bool operator==(const Charge&) const = default;
};

// Battery % and charging from a reply payload; `None` when out of range
// (mouse off). E.g. Aerox `[92 85]` → 20 %, charging.
std::optional<Charge> parse_battery(Battery kind, std::span<const uint8_t> p) {
    constexpr uint8_t CHARGING = 0x80;
    constexpr uint8_t AEROX_STEP = 5;

    Charge c{};
    switch (kind) {
    case Battery::None:
        return std::nullopt;
    case Battery::Aerox: {
        if (p.size() < 2) {
            return std::nullopt;
        }
        const uint8_t b = p[1];
        const auto raw = static_cast<uint8_t>(b & ~CHARGING);
        if (raw < 1) {
            return std::nullopt;
        }
        const auto level = util::checked_mul(static_cast<uint8_t>(raw - 1), AEROX_STEP);
        if (!level) {
            return std::nullopt;
        }
        c = {*level, (b & CHARGING) != 0};
        break;
    }
    case Battery::Rival:
        if (p.size() < 3) {
            return std::nullopt;
        }
        c = {p[0], p[2] != 0};
        break;
    }
    if (c.level > FULL) {
        return std::nullopt;
    }
    return c;
}

struct Query {
    Bytes cmd;
    size_t len;
};

std::optional<Query> battery_cmd(Battery kind) {
    switch (kind) {
    case Battery::None:
        return std::nullopt;
    case Battery::Aerox:
        return Query{{0x92}, 2};
    case Battery::Rival:
        return Query{{0xAA, 0x01}, 3};
    }
    return std::nullopt;
}

// Rust `u8::from_str_radix(s, 16)`: an optional `+`, then hex digits only.
std::optional<uint8_t> hex_u8(std::string_view s) {
    if (s.size() > 1 && s.front() == '+') {
        s.remove_prefix(1);
    }
    uint8_t v = 0;
    const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), v, 16);
    if (s.empty() || ec != std::errc{} || end != s.data() + s.size()) {
        return std::nullopt;
    }
    return v;
}

// USB interface number from a Windows HID path (`…&mi_03#…`); paths of
// single-interface devices have none, which means interface 0.
uint8_t iface_number(std::string_view path) {
    constexpr std::string_view TAG = "mi_";
    const std::string p = util::ascii_lower(path);
    const size_t at = p.find(TAG);
    if (at == std::string::npos) {
        return 0;
    }
    const size_t from = at + TAG.size();
    const std::string_view digits = from + 2 <= p.size() ? std::string_view(p).substr(from, 2) : std::string_view();
    return hex_u8(digits).value_or(0);
}

} // namespace

std::optional<std::pair<SteelSeries, hid_link::DeviceInfo>> SteelSeries::open(const Pick& pick) {
    struct Cand {
        Interface iface;
        const Model* model;
    };
    std::vector<Cand> cands;
    for (Interface& i : pick.interfaces(VID)) {
        if (i.output_len <= 1) {
            continue;
        }
        const Model* m = model(i.info.pid);
        if (m == nullptr || iface_number(i.path) != m->iface) {
            continue;
        }
        cands.push_back({std::move(i), m});
    }
    // Vendor page first (`sort_by_key(usage_page < VENDOR_PAGE)`, stable).
    std::ranges::stable_sort(cands, [](const Cand& a, const Cand& b) { return (a.iface.usage_page < VENDOR_PAGE) < (b.iface.usage_page < VENDOR_PAGE); });

    for (Cand& c : cands) {
        auto ch = Channel::open(c.iface.path);
        if (!ch) {
            continue;
        }
        return std::pair{SteelSeries(std::move(*ch), *c.model, c.iface.output_len), std::move(c.iface.info)};
    }
    return std::nullopt;
}

void SteelSeries::drain() const {
    for (size_t k = 0; k < DRAIN_MAX; k++) {
        if (!ch_.read(READ_LEN, DRAIN_WAIT)) {
            return;
        }
    }
}

bool SteelSeries::send(std::vector<uint8_t> data) const {
    data = mark(model_->link, std::move(data));
    const auto r = report(data, out_len_);
    if (!r) {
        return false;
    }
    if (!ch_.write(*r, WRITE_WAIT)) {
        return false;
    }
    std::this_thread::sleep_for(COMMAND_DELAY);
    if (model_->link == Link::RadioFlag) {
        (void)ch_.read(READ_LEN, REPLY_WAIT);
    }
    return true;
}

std::optional<std::vector<uint8_t>> SteelSeries::query(std::span<const uint8_t> cmd, size_t len) const {
    drain();
    const std::vector<uint8_t> data = mark(model_->link, std::vector<uint8_t>(cmd.begin(), cmd.end()));
    const auto r = report(data, out_len_);
    if (!r) {
        return std::nullopt;
    }
    if (!ch_.write(*r, WRITE_WAIT)) {
        return std::nullopt;
    }
    const auto reply = ch_.read(READ_LEN, REPLY_WAIT);
    if (!reply) {
        return std::nullopt;
    }
    const std::span<const uint8_t> p = payload(*reply);
    if (p.size() < len) {
        return std::nullopt;
    }
    return std::vector<uint8_t>(p.begin(), p.begin() + static_cast<std::ptrdiff_t>(len));
}

bool SteelSeries::save() const {
    const auto s = model_->save.span();
    return send(std::vector<uint8_t>(s.begin(), s.end()));
}

Ident SteelSeries::ident() {
    Ident id;
    id.name = "SteelSeries " + std::string(model_->name);
    id.protocol = std::string(PROTOCOL);
    if (!model_->firmware) {
        return id;
    }
    const Firmware& fw = *model_->firmware;
    if (const auto v = query(fw.cmd.span(), fw.len)) {
        std::string parts;
        for (size_t k = 0; k < v->size(); k++) {
            if (k > 0) {
                parts += '.';
            }
            parts += std::to_string((*v)[k]);
        }
        id.firmware = "v" + parts;
    }
    return id;
}

Ability SteelSeries::ability() {
    Ability a;
    a.dpi = range(scale_of(model_->dpi));
    for (const Rate& r : util::must(model_->rates)) {
        a.rates.push_back(r.hz);
    }
    a.battery = model_->battery != Battery::None;
    a.stages = std::nullopt;
    return a;
}

std::optional<Reading> SteelSeries::read() {
    const bool radio = model_->link != Link::Cable;
    const auto q = battery_cmd(model_->battery);
    if (!q) {
        return Reading{};
    }
    const auto p = query(q->cmd.span(), q->len);
    const auto c = p ? parse_battery(model_->battery, *p) : std::nullopt;
    if (!c) {
        return radio ? std::nullopt : std::optional<Reading>(Reading{});
    }
    Reading r;
    r.battery = c->level;
    r.charging = c->charging;
    return r;
}

bool SteelSeries::set_dpi(uint32_t dpi) {
    for (std::vector<uint8_t>& f : dpi_frames(model_->dpi, dpi)) {
        if (!send(std::move(f))) {
            return false;
        }
    }
    return save();
}

bool SteelSeries::set_rate(uint32_t hz) {
    auto f = rate_frame(*model_, hz);
    if (!f) {
        return false;
    }
    return send(std::move(*f)) && save();
}

} // namespace drivers::steelseries

#ifdef WHISKER_TESTS
#include "devices.hpp"
#include "test.hpp"

namespace {

using namespace drivers::steelseries;
using Frames = std::vector<std::vector<uint8_t>>;
using Vec = std::vector<uint8_t>;

const Model& m(uint16_t pid) {
    return util::must(model(pid));
}

// Frames as sent (after link marking), for comparison with rivalcfg
// test vectors (their leading `02 00` = report type + id dropped).
Frames dpi(uint16_t pid, uint32_t v) {
    Frames out;
    for (Vec& f : dpi_frames(m(pid).dpi, v)) {
        out.push_back(mark(m(pid).link, std::move(f)));
    }
    return out;
}

Vec rate(uint16_t pid, uint32_t hz) {
    return mark(m(pid).link, util::must(rate_frame(m(pid), hz)));
}

Vec vec(std::span<const uint8_t> s) {
    return {s.begin(), s.end()};
}

} // namespace

TEST_CASE("pids_are_unique") {
    std::vector<uint16_t> all;
    for (const Model& x : MODELS) {
        all.insert(all.end(), x.pids.span().begin(), x.pids.span().end());
    }
    const size_t n = all.size();
    std::ranges::sort(all);
    all.erase(std::unique(all.begin(), all.end()), all.end());
    CHECK_EQ(all.size(), n);
}

// Every row is in data/mice.toml with the same DPI and rates.
TEST_CASE("catalogue_agrees") {
    for (const Model& x : MODELS) {
        std::vector<uint32_t> rates;
        for (const Rate& r : *x.rates) {
            rates.push_back(r.hz);
        }
        for (uint16_t pid : x.pids.span()) {
            const devices::Model* c = devices::listed_as(VID, pid, x.name);
            CHECK(c != nullptr);
            if (c == nullptr) {
                std::printf("    %.*s %04X not listed\n", static_cast<int>(x.name.size()), x.name.data(), pid);
                continue;
            }
            CHECK_EQ(c->family, devices::Family::SteelSeries);
            CHECK(c->dpi == std::optional<drivers::DpiRange>(range(scale_of(x.dpi))));
            CHECK(c->rates == rates);
        }
    }
}

TEST_CASE("rival3_core_table") {
    CHECK((dpi(0x1824, 200) == Frames{{0x0B, 0x00, 0x01, 0x01, 0x04}}));
    CHECK((rate(0x1824, 125) == Vec{0x04, 0x00, 0x04}));
    CHECK((rate(0x1824, 1000) == Vec{0x04, 0x00, 0x01}));
}

TEST_CASE("aerox3_core_table") {
    CHECK((dpi(0x1836, 200) == Frames{{0x2D, 0x01, 0x01, 0x04}}));
    CHECK((rate(0x1836, 250) == Vec{0x2B, 0x03}));
}

TEST_CASE("air_wired") {
    // prime_wireless_wired / rival5 vectors.
    CHECK((dpi(0x1842, 100) == Frames{{0x2D, 0x01, 0x00, 0x00}}));
    CHECK((dpi(0x1842, 300) == Frames{{0x2D, 0x01, 0x00, 0x03}}));
    CHECK((dpi(0x1842, 18000) == Frames{{0x2D, 0x01, 0x00, 0xD6}}));
    CHECK((rate(0x1842, 1000) == Vec{0x2B, 0x00}));
    CHECK((dpi(0x183C, 200) == Frames{{0x2D, 0x01, 0x00, 0x02}}));
    CHECK((rate(0x183C, 125) == Vec{0x2B, 0x04}));
}

TEST_CASE("air_dongle_flag") {
    // aerox5_wireless_wireless / aerox3_wireless_wireless vectors.
    CHECK((dpi(0x1852, 18000) == Frames{{0x6D, 0x01, 0x00, 0xD6}}));
    CHECK((dpi(0x1838, 200) == Frames{{0x6D, 0x01, 0x00, 0x02}}));
    CHECK((rate(0x1852, 125) == Vec{0x6B, 0x03}));
    CHECK((mark(Link::RadioFlag, vec(m(0x1852).save.span())) == Vec{0x51, 0x00}));
    CHECK((mark(Link::RadioFlag, vec(util::must(battery_cmd(Battery::Aerox)).cmd.span())) == Vec{0xD2}));
}

TEST_CASE("prime_fine_linear") {
    CHECK((dpi(0x182E, 100) == Frames{{0x61, 0x01, 0x00, 0x02, 0x00}}));
    CHECK((dpi(0x182C, 18000) == Frames{{0x61, 0x01, 0x00, 0x68, 0x01}}));
    CHECK((rate(0x182C, 500) == Vec{0x5D, 0x02}));
}

TEST_CASE("sensei_ten") {
    CHECK((dpi(0x1832, 200) == Frames{{0x55, 0x00, 0x01, 0x01, 0x04, 0x00}}));
    CHECK((rate(0x1832, 125) == Vec{0x54, 0x00, 0x04}));
}

TEST_CASE("rival3_gen2_xyxy") {
    CHECK((dpi(0x1870, 200) == Frames{{0x34, 0x01, 0x00, 0x04, 0x04}}));
}

TEST_CASE("rival3_wireless") {
    CHECK((dpi(0x1830, 100) == Frames{{0x20, 0x01, 0x01, 0x00, 0x00}}));
    CHECK((dpi(0x1830, 18000) == Frames{{0x20, 0x01, 0x01, 0xD6, 0x00}}));
    CHECK((rate(0x1830, 125) == Vec{0x17, 0x03}));
    const Vec x = {0x2C, 0x01, 0x01, 0x02, 0, 0, 0, 0, 0x02, 0, 0, 0, 0};
    CHECK((dpi(0x1872, 200) == Frames{x}));
}

TEST_CASE("legacy_two_stages") {
    const Frames r310 = {{0x53, 0x00, 0x01, 0x09, 0x00, 0x42}, {0x53, 0x00, 0x02, 0x09, 0x00, 0x42}};
    CHECK(dpi(0x1720, 1000) == r310);
    CHECK((dpi(0x1722, 12000)[0] == Vec{0x53, 0x00, 0x01, 0x77, 0x00, 0x42}));
    CHECK((dpi(0x1724, 100)[1] == Vec{0x03, 0x00, 0x02, 0x00, 0x00, 0x42}));
    CHECK((dpi(0x1730, 200)[0] == Vec{0x03, 0x00, 0x01, 0x01, 0x00, 0x42}));
    CHECK((rate(0x1720, 250) == Vec{0x54, 0x00, 0x03}));
    CHECK((rate(0x1730, 500) == Vec{0x04, 0x00, 0x02}));
}

TEST_CASE("rival650") {
    CHECK((dpi(0x172B, 1000) == Frames{{0x15, 0x01, 0x09}, {0x15, 0x02, 0x09}}));
    CHECK((dpi(0x1726, 12000)[0] == Vec{0x15, 0x01, 0x77}));
    CHECK((rate(0x1726, 125) == Vec{0x17, 0x04}));
}

TEST_CASE("rival110_pmw3326_nearest") {
    CHECK((dpi(0x1729, 210)[0] == Vec{0x03, 0x01, 0x04}));
    CHECK((dpi(0x1729, 290)[1] == Vec{0x03, 0x02, 0x06}));
    CHECK((dpi(0x1729, 4000)[0] == Vec{0x03, 0x01, 0x5C}));
    CHECK((dpi(0x1729, 7200)[0] == Vec{0x03, 0x01, 0xA7}));
    CHECK((dpi(0x1729, 9000)[0] == Vec{0x03, 0x01, 0xA7}));
    CHECK(range(PMW3326) == drivers::DpiRange(drivers::dpi_range::Steps{200, 7200, 100}));
}

TEST_CASE("rounding_matches_rivalcfg") {
    // matches_value_in_range rounds ties up; find_nearest_choice down.
    CHECK_EQ(code(LEGACY, 150), 1);
    CHECK_EQ(code(LEGACY, 149), 0);
    CHECK_EQ(code(LEGACY, 50), 0);
    CHECK_EQ(code(CORE, 250), 0x04);
    CHECK_EQ(code(CORE, 251), 0x06);
}

TEST_CASE("battery_replies") {
    const auto batt = [](Battery k, std::initializer_list<uint8_t> p) { return parse_battery(k, std::span<const uint8_t>(p.begin(), p.size())); };
    CHECK(batt(Battery::Aerox, {0x92, 0x85}) == std::optional<Charge>(Charge{20, true}));
    CHECK(batt(Battery::Aerox, {0x92, 0x15}) == std::optional<Charge>(Charge{100, false}));
    CHECK(batt(Battery::Aerox, {0x92, 0x00}) == std::nullopt);
    CHECK(batt(Battery::Aerox, {0x92, 0x7F}) == std::nullopt);
    CHECK(batt(Battery::Rival, {64, 0, 1}) == std::optional<Charge>(Charge{64, true}));
    CHECK(batt(Battery::Rival, {101, 0, 0}) == std::nullopt);
    CHECK(batt(Battery::Rival, {50}) == std::nullopt);
}

TEST_CASE("report_framing") {
    const std::array<uint8_t, 1> one = {0x09};
    const std::array<uint8_t, 4> four = {1, 2, 3, 4};
    CHECK((report(one, 4) == std::optional<Vec>(Vec{0x00, 0x09, 0x00, 0x00})));
    CHECK(report(four, 4) == std::nullopt);
    const std::array<uint8_t, 3> a = {0x00, 0x92, 0x85};
    const std::array<uint8_t, 2> b = {0x03, 0x01};
    CHECK((vec(payload(a)) == Vec{0x92, 0x85}));
    CHECK((vec(payload(b)) == Vec{0x03, 0x01}));
}

TEST_CASE("windows_interface_number") {
    CHECK_EQ(iface_number(R"(\\?\hid#vid_1038&pid_1824&mi_03#7&1b&0&0000#{4d1e55b2})"), 3);
    CHECK_EQ(iface_number(R"(\\?\HID#VID_1038&PID_1720&MI_00&Col02#8&2a)"), 0);
    CHECK_EQ(iface_number(R"(\\?\hid#vid_1038&pid_1700#6&1)"), 0);
}
#endif
