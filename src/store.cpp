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
#include "store.hpp"

#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <system_error>

#include "devices.hpp"
#include "main.hpp"
#include "platform/platform.hpp"
#include "util.hpp"

namespace store {

namespace fs = std::filesystem;

using protocol::Action;
using protocol::BREATHING_MAX;
using protocol::BUTTON_COUNT;
using protocol::COLORFUL_SLOTS;
using protocol::DEFAULT_ACTIONS;
using protocol::Direction;
using protocol::Effect;
using protocol::Lighting;
using protocol::Lod;
using protocol::MACRO_COUNT;
using protocol::MACRO_MAX_EVENTS;
using protocol::MacroEvent;
using protocol::PollingRate;
using protocol::STAGE_COUNT;

namespace {

constexpr std::string_view APP_DIR = APP_NAME;
// Folder of the app's former name, moved once on start.
constexpr std::string_view OLD_APP_DIR = "Lionel";
constexpr std::string_view CONFIG_FILE = "config.txt";
constexpr std::string_view VENDOR_DIR = "GamingMouseData20230920C\\config";

// ---- Rust std stand-ins ----------------------------------------------------

// Rust `s.parse::<T>()` / `T::from_str_radix(s, base)` for unsigned `T`:
// an optional `+`, then digits only.
template <class T>
std::optional<T> parse_int(std::string_view s, int base = 10) {
    if (s.starts_with('+')) {
        s.remove_prefix(1);
    }
    if (s.empty()) {
        return std::nullopt;
    }
    T v{};
    const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), v, base);
    if (ec != std::errc{} || end != s.data() + s.size()) {
        return std::nullopt;
    }
    return v;
}

// Rust `s.split_once(sep)`.
std::optional<std::pair<std::string_view, std::string_view>> split_once(std::string_view s, char sep) {
    const size_t at = s.find(sep);
    if (at == std::string_view::npos) {
        return std::nullopt;
    }
    return std::pair{s.substr(0, at), s.substr(at + 1)};
}

// Rust `s.lines()`: split at `\n`, a trailing `\r` dropped, no empty last line.
std::vector<std::string_view> lines(std::string_view text) {
    std::vector<std::string_view> out = util::split(text, '\n');
    if (!out.empty() && out.back().empty()) {
        out.pop_back();
    }
    for (std::string_view& l : out) {
        if (l.ends_with('\r')) {
            l.remove_suffix(1);
        }
    }
    return out;
}

// Rust `v.join(sep)`.
std::string join(const std::vector<std::string>& v, std::string_view sep) {
    std::string out;
    for (size_t i = 0; i < v.size(); i++) {
        if (i > 0) {
            out += sep;
        }
        out += v[i];
    }
    return out;
}

// Path piece from UTF-8 text (a narrow string is the ANSI code page on Windows).
fs::path u8path(std::string_view s) {
    return fs::path(std::u8string(s.begin(), s.end()));
}

// Rust `String::from_utf8(bytes).is_ok()`.
bool valid_utf8(std::string_view s) {
    constexpr std::string_view REPLACEMENT = "\xEF\xBF\xBD";
    for (size_t i = 0; i < s.size();) {
        const size_t at = i;
        if (utf8::next(s, i) == 0xFFFD && s.substr(at, i - at) != REPLACEMENT) {
            return false;
        }
    }
    return true;
}

// Rust `String::from_utf16_lossy`.
std::string from_utf16_lossy(const std::vector<uint16_t>& units) {
    constexpr char32_t REPLACEMENT = 0xFFFD;
    const auto is_low = [](uint16_t u) { return u >= 0xDC00 && u <= 0xDFFF; };
    std::string out;
    for (size_t i = 0; i < units.size(); i++) {
        const uint16_t u = units[i];
        if (is_low(u)) {
            utf8::push(out, REPLACEMENT);
            continue;
        }
        const bool high = u >= 0xD800 && u <= 0xDBFF;
        if (!high) {
            utf8::push(out, u);
            continue;
        }
        if (i + 1 >= units.size() || !is_low(units[i + 1])) {
            utf8::push(out, REPLACEMENT);
            continue;
        }
        utf8::push(out, 0x10000 + ((static_cast<char32_t>(u) - 0xD800) << 10) + (static_cast<char32_t>(units[i + 1]) - 0xDC00));
        i += 1;
    }
    return out;
}

std::FILE* open_file(const fs::path& path, bool write) {
#ifdef _WIN32
    return _wfopen(path.c_str(), write ? L"wb" : L"rb");
#else
    return std::fopen(path.c_str(), write ? "wb" : "rb");
#endif
}

// Rust `std::fs::read`.
std::optional<std::string> read_file(const fs::path& path) {
    std::FILE* f = open_file(path, false);
    if (f == nullptr) {
        return std::nullopt;
    }
    std::string out;
    char buf[4096];
    size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) {
        out.append(buf, n);
    }
    const bool failed = std::ferror(f) != 0;
    std::fclose(f);
    if (failed) {
        return std::nullopt;
    }
    return out;
}

// Rust `std::fs::write` (create or truncate).
bool write_file(const fs::path& path, std::string_view text) {
    std::FILE* f = open_file(path, true);
    if (f == nullptr) {
        return false;
    }
    const bool written = std::fwrite(text.data(), 1, text.size(), f) == text.size();
    const bool closed = std::fclose(f) == 0;
    return written && closed;
}

// Config and statistics are the user's alone: 0600 on Unix.
bool write_private(const fs::path& path, std::string_view text) {
#ifndef _WIN32
    std::error_code ec;
    // `mode` applies only to a new file: drop a leftover one first.
    fs::remove(path, ec);
    // Rust opens the new file with `mode(0o600)`; here the empty file gets
    // its mode before any byte is written.
    if (!write_file(path, {})) {
        return false;
    }
    fs::permissions(path, fs::perms::owner_read | fs::perms::owner_write, fs::perm_options::replace, ec);
    if (ec) {
        return false;
    }
#endif
    return write_file(path, text);
}

// ---- values ------------------------------------------------------------------

std::optional<uint32_t> rgb(std::string_view s) {
    return util::filter(parse_int<uint32_t>(util::trim(s), 16), [](uint32_t c) { return c <= 0xFF'FFFF; });
}

std::vector<uint32_t> rgb_list(std::string_view v) {
    std::vector<uint32_t> out;
    for (std::string_view x : util::split(v, ',')) {
        if (const auto c = rgb(x)) {
            out.push_back(*c);
        }
    }
    return out;
}

std::string hex_list(std::span<const uint32_t> colors) {
    std::vector<std::string> parts;
    for (uint32_t c : colors) {
        parts.push_back(util::format("%06X", c));
    }
    return join(parts, ",");
}

// `"100100"` -> `[0x10, 0x01, 0x00]`.
std::optional<std::array<uint8_t, 3>> triple(std::string_view v) {
    const auto n = util::filter(parse_int<uint32_t>(util::trim(v), 16), [](uint32_t n) { return n <= 0xFF'FFFF; });
    if (!n) {
        return std::nullopt;
    }
    return std::array<uint8_t, 3>{static_cast<uint8_t>(*n >> 16), static_cast<uint8_t>(*n >> 8), static_cast<uint8_t>(*n)};
}

std::string triple_hex(std::array<uint8_t, 3> t) {
    return util::format("%02X%02X%02X", t[0], t[1], t[2]);
}

// `"1B1C:1B80"` -> `(0x1B1C, 0x1B80)`.
std::optional<std::pair<uint16_t, uint16_t>> usb_ids(std::string_view v) {
    const auto ids = split_once(v, ':');
    if (!ids) {
        return std::nullopt;
    }
    const auto vid = parse_int<uint16_t>(ids->first, 16);
    const auto pid = parse_int<uint16_t>(ids->second, 16);
    if (!vid || !pid) {
        return std::nullopt;
    }
    return std::pair{*vid, *pid};
}

std::vector<uint32_t> nums(std::string_view v) {
    std::vector<uint32_t> out;
    for (std::string_view x : util::split(v, ',')) {
        if (const auto n = parse_int<uint32_t>(util::trim(x))) {
            out.push_back(*n);
        }
    }
    return out;
}

// Rust `vec.try_into::<[T; N]>()`.
template <size_t N, class T>
std::optional<std::array<T, N>> to_array(const std::vector<T>& v) {
    if (v.size() != N) {
        return std::nullopt;
    }
    std::array<T, N> out{};
    std::copy(v.begin(), v.end(), out.begin());
    return out;
}

// Rust `Some(v.to_string()).filter(|v| !v.is_empty())`.
std::optional<std::string> non_empty(std::string_view v) {
    if (v.empty()) {
        return std::nullopt;
    }
    return std::string(v);
}

// Applies the keys present in `text` on top of `c`; unknown or bad values
// are skipped so one broken line never loses the rest.
AppConfig parse_config(std::string_view text, AppConfig c) {
    for (const auto& [k, v] : pairs(text)) {
        const std::optional<uint32_t> n = parse_int<uint32_t>(v);

        if (k == "stages") {
            std::vector<size_t> s;
            for (uint32_t x : nums(v)) {
                s.push_back(static_cast<size_t>(x));
            }
            if (const auto a = to_array<STAGE_COUNT>(s)) {
                c.dpi.stages = *a;
            }
        } else if (k == "enabled" && n) {
            c.dpi.enabled = static_cast<uint8_t>(*n);
        } else if (k == "active" && n) {
            c.dpi.active = static_cast<size_t>(*n);
        } else if (k == "polling" && n) {
            for (PollingRate r : protocol::polling_rate::ALL) {
                if (protocol::polling_rate::hz(r) == *n) {
                    c.polling = r;
                    break;
                }
            }
        } else if (k == "lighting") {
            const std::vector<uint32_t> p = nums(v);
            if (p.size() == 4) {
                c.lighting.effect = protocol::effect::from_id(static_cast<uint8_t>(p[0])).value_or(c.lighting.effect);
                c.lighting.brightness = static_cast<uint8_t>(p[1]);
                c.lighting.speed = static_cast<uint8_t>(p[2]);
                c.lighting.direction = p[3] == 1 ? Direction::Reverse : Direction::Forward;
            }
        } else if (k == "steady") {
            c.lighting.steady = rgb(v).value_or(c.lighting.steady);
        } else if (k == "breathing") {
            c.lighting.breathing = rgb_list(v);
        } else if (k == "colorful") {
            if (const auto a = to_array<COLORFUL_SLOTS>(rgb_list(v))) {
                c.lighting.colorful = *a;
            }
        } else if (k == "dpi_colors") {
            if (const auto a = to_array<protocol::DPI_COLOR_SLOTS>(rgb_list(v))) {
                c.dpi_colors = *a;
            }
        } else if (k == "debounce" && n) {
            c.debounce = static_cast<uint8_t>(*n);
        } else if (k == "lod" && n) {
            c.lod = *n == 1 ? Lod::Mm1 : Lod::Mm2;
        } else if (k == "sleep" && n) {
            c.power.sleep_min = static_cast<uint8_t>(*n);
        } else if (k == "dark_moving") {
            c.power.dark_while_moving = v == "1";
        } else if (k == "buttons") {
            const std::vector<std::string_view> parts = util::split(v, ',');
            for (size_t i = 0; i < parts.size() && i < BUTTON_COUNT; i++) {
                if (const auto a = triple(parts[i]).and_then(Action::from_triple)) {
                    c.buttons[i] = *a;
                }
            }
        } else if (k.starts_with("macro")) {
            const auto i = util::filter(parse_int<size_t>(k.substr(5)), [](size_t i) { return i < MACRO_COUNT; });
            if (!i) {
                continue;
            }
            std::vector<MacroEvent> events;
            for (std::string_view t : util::split(v, ',')) {
                if (events.size() == MACRO_MAX_EVENTS) {
                    break;
                }
                if (const auto e = triple(t).and_then(MacroEvent::decode)) {
                    events.push_back(*e);
                }
            }
            c.macros[*i] = std::move(events);
        } else if (k == "device" && !v.empty()) {
            // Ids of the flat catalogue are renamed to brand/model ids.
            c.device = std::string(devices::migrate_id(v));
        } else if (k == "device_usb") {
            c.device_usb = usb_ids(v);
        } else if (k == "stage" && n && *n > 0) {
            c.last_stage = static_cast<uint8_t>(*n);
        } else if (k == "setup_asked") {
            c.setup_asked = v == "1";
        } else if (k == "theme") {
            c.theme = theme::Choice::from_id(v);
        } else if (k == "lang") {
            c.lang = i18n::from_code(v);
        } else if (k == "update_check") {
            c.update_check = v != "0";
        } else if (k == "update_checked" && n) {
            c.update_checked = parse_int<uint64_t>(v).value_or(0);
        } else if (k == "update_skip") {
            c.update_skip = non_empty(v);
        } else if (k == "update_notified") {
            c.update_notified = non_empty(v);
        } else if (k == "ignored_mice") {
            c.ignored_mice.clear();
            for (std::string_view m : util::split(v, ',')) {
                const std::string_view key = util::trim(m);
                if (!key.empty()) {
                    c.ignored_mice.emplace_back(key);
                }
            }
        }
    }
    return c;
}

std::string format_config(const AppConfig& c) {
    std::vector<std::string> stages;
    for (size_t s : c.dpi.stages) {
        stages.push_back(std::to_string(s));
    }
    std::vector<std::string> buttons;
    for (const Action& a : c.buttons) {
        buttons.push_back(triple_hex(a.to_stored()));
    }
    const std::string device_usb = c.device_usb ? util::format("%04X:%04X", c.device_usb->first, c.device_usb->second) : std::string();
    const Lighting& l = c.lighting;
    const std::vector<std::string> lines = {
        "stages=" + join(stages, ","),
        util::format("enabled=%u", c.dpi.enabled),
        "active=" + std::to_string(c.dpi.active),
        util::format("polling=%u", protocol::polling_rate::hz(c.polling)),
        util::format("lighting=%u,%u,%u,%u", protocol::effect::id(l.effect), l.brightness, l.speed, static_cast<unsigned>(l.direction)),
        util::format("steady=%06X", l.steady),
        "breathing=" + hex_list(l.breathing),
        "colorful=" + hex_list(l.colorful),
        "dpi_colors=" + hex_list(c.dpi_colors),
        util::format("debounce=%u", c.debounce),
        util::format("lod=%u", static_cast<unsigned>(c.lod)),
        util::format("sleep=%u", c.power.sleep_min),
        util::format("dark_moving=%u", static_cast<unsigned>(c.power.dark_while_moving)),
        "buttons=" + join(buttons, ","),
        "device=" + c.device.value_or(""),
        "device_usb=" + device_usb,
        util::format("stage=%u", c.last_stage.value_or(0)),
        util::format("setup_asked=%u", static_cast<unsigned>(c.setup_asked)),
        "theme=" + std::string(c.theme.id()),
        "lang=" + std::string(c.lang ? i18n::code(*c.lang) : "system"),
        "ignored_mice=" + join(c.ignored_mice, ","),
        util::format("update_check=%u", static_cast<unsigned>(c.update_check)),
        util::format("update_checked=%llu", static_cast<unsigned long long>(c.update_checked)),
        "update_skip=" + c.update_skip.value_or(""),
        "update_notified=" + c.update_notified.value_or(""),
    };
    std::string text = join(lines, "\n") + "\n";
    for (size_t i = 0; i < c.macros.size(); i++) {
        const std::vector<MacroEvent>& m = c.macros[i];
        if (m.empty()) {
            continue;
        }
        std::vector<std::string> events;
        for (const MacroEvent& e : m) {
            events.push_back(triple_hex(e.encode()));
        }
        text += util::format("macro%zu=", i) + join(events, ",") + "\n";
    }
    return text;
}

// Keeps a hand-edited or imported config inside valid bounds.
AppConfig sanitize(AppConfig c) {
    const auto all_stages = static_cast<uint8_t>((1u << STAGE_COUNT) - 1);
    c.dpi.enabled &= all_stages;
    if (c.dpi.enabled == 0) {
        c.dpi.enabled = all_stages;
    }
    c.dpi.active = std::min(c.dpi.active, STAGE_COUNT - 1);
    for (size_t& s : c.dpi.stages) {
        s = std::min(s, protocol::dpi_steps() - 1);
    }

    Lighting& l = c.lighting;
    l.brightness = std::clamp<uint8_t>(l.brightness, 1, protocol::BRIGHTNESS_MAX);
    l.speed = std::clamp<uint8_t>(l.speed, 1, protocol::SPEED_MAX);
    if (l.breathing.size() > BREATHING_MAX) {
        l.breathing.resize(BREATHING_MAX);
    }
    if (std::find(DEBOUNCE_CHOICES.begin(), DEBOUNCE_CHOICES.end(), c.debounce) == DEBOUNCE_CHOICES.end()) {
        c.debounce = DEBOUNCE_DEFAULT;
    }
    if (std::find(SLEEP_CHOICES.begin(), SLEEP_CHOICES.end(), c.power.sleep_min) == SLEEP_CHOICES.end()) {
        c.power.sleep_min = SLEEP_DEFAULT;
    }

    // Buttons and macros go to the mouse as-is: keep them safe to replay,
    // and never leave the user without a left click.
    for (Action& a : c.buttons) {
        a = a.sanitized();
    }
    const Action left = protocol::action::Mouse{protocol::MB_LEFT};
    if (std::find(c.buttons.begin(), c.buttons.end(), left) == c.buttons.end()) {
        c.buttons[0] = DEFAULT_ACTIONS[0];
    }
    for (std::vector<MacroEvent>& m : c.macros) {
        m = protocol::balance(std::move(m));
    }
    return c;
}

// ---- vendor import -------------------------------------------------------

using Pairs = std::vector<std::pair<std::string, std::string>>;

// Reads a UTF-16LE ini file (vendor format) into `key=value` pairs.
std::optional<Pairs> read_utf16_ini(const fs::path& path) {
    const std::optional<std::string> bytes = read_file(path);
    if (!bytes) {
        return std::nullopt;
    }
    std::vector<uint16_t> units;
    for (size_t i = 0; i + 1 < bytes->size(); i += 2) {
        const auto lo = static_cast<uint8_t>((*bytes)[i]);
        const auto hi = static_cast<uint8_t>((*bytes)[i + 1]);
        units.push_back(static_cast<uint16_t>(lo | (hi << 8)));
    }
    const std::string text = from_utf16_lossy(units);

    constexpr std::string_view BOM = "\xEF\xBB\xBF";
    Pairs out;
    for (std::string_view l : lines(text)) {
        l = util::trim(l);
        while (l.starts_with(BOM)) {
            l.remove_prefix(BOM.size());
        }
        const auto kv = split_once(l, '=');
        if (!kv) {
            continue;
        }
        out.emplace_back(std::string(util::trim(kv->first)), std::string(util::trim(kv->second)));
    }
    return out;
}

std::optional<std::string_view> value(const Pairs& pairs, std::string_view key) {
    for (const auto& [k, v] : pairs) {
        if (k == key) {
            return std::string_view(v);
        }
    }
    return std::nullopt;
}

std::optional<size_t> hex_of(const Pairs& pairs, std::string_view key) {
    return value(pairs, key).and_then([](std::string_view v) { return parse_int<size_t>(v, 16); });
}

std::optional<uint8_t> dec_of(const Pairs& pairs, std::string_view key) {
    return value(pairs, key).and_then([](std::string_view v) { return parse_int<uint8_t>(v); });
}

// Vendor per-effect tables: `a|b|c` per effect, effects separated by `;`.
// `grid[effect][slot]`, e.g. `FF0000|00FF00;0000FF` -> [[FF0000, 00FF00], [0000FF]].
std::vector<std::vector<std::string_view>> grid(std::string_view v) {
    std::vector<std::vector<std::string_view>> out;
    for (std::string_view g : util::split(v, ';')) {
        out.push_back(util::split(g, '|'));
    }
    return out;
}

// Vendor `KeyNValue=100100`. The vendor numbers Forward as Key3 and Back as
// Key4, while the device has Back at 3 and Forward at 4. Macros are not
// imported (vendor stores them in another format); such buttons keep defaults.
void import_buttons(const Pairs& psf, std::array<Action, BUTTON_COUNT>& buttons) {
    constexpr std::array<size_t, BUTTON_COUNT> PSF_KEY_FOR_DEVICE = {0, 1, 2, 4, 3, 5};
    for (size_t dev = 0; dev < PSF_KEY_FOR_DEVICE.size(); dev++) {
        const std::string key = util::format("Key%zuValue", PSF_KEY_FOR_DEVICE[dev]);
        const auto action = value(psf, key).and_then(triple).and_then(Action::from_triple);
        if (action && !std::holds_alternative<protocol::action::Macro>(*action)) {
            buttons[dev] = *action;
        }
    }
}

void import_lighting(const Pairs& psf, Lighting& l) {
    const auto mode = value(psf, "Lighting1ModeValue").and_then([](std::string_view v) -> std::optional<uint8_t> {
        if (v.size() < 2) {
            return std::nullopt;
        }
        return parse_int<uint8_t>(v.substr(0, 2), 16);
    });
    if (!mode) {
        return;
    }
    const std::optional<Effect> effect = protocol::effect::from_id(*mode);
    if (!effect) {
        return;
    }
    l.effect = *effect;
    const size_t e = protocol::effect::id(*effect);

    // Per-effect slider indices; the wire value is index + 1.
    const auto pick = [&](std::string_view key) -> std::optional<uint8_t> {
        const auto v = value(psf, key);
        if (!v) {
            return std::nullopt;
        }
        const std::vector<std::string_view> parts = util::split(*v, '|');
        if (e >= parts.size()) {
            return std::nullopt;
        }
        return parse_int<uint8_t>(parts[e], 16);
    };
    const auto next = [](uint8_t i) { return util::saturating_add<uint8_t>(i, 1); };
    l.brightness = pick("Lighting1Brightness").transform(next).value_or(l.brightness);
    l.speed = pick("Lighting1Speed").transform(next).value_or(l.speed);
    l.direction = pick("Lighting1Direction") == uint8_t{1} ? Direction::Reverse : Direction::Forward;

    const auto colors_v = value(psf, "Lighting1FixedColor");
    const auto selected_v = value(psf, "Lighting1ColorSelected");
    if (!colors_v || !selected_v) {
        return;
    }
    const auto colors = grid(*colors_v);
    const auto selected = grid(*selected_v);
    const auto color = [&](Effect eff, size_t slot) -> std::optional<uint32_t> {
        const size_t id = protocol::effect::id(eff);
        if (id >= colors.size() || slot >= colors[id].size()) {
            return std::nullopt;
        }
        return rgb(colors[id][slot]);
    };
    const auto chosen = [&](Effect eff, size_t slot) {
        const size_t id = protocol::effect::id(eff);
        return id < selected.size() && slot < selected[id].size() && selected[id][slot] == "01";
    };

    if (const auto c = color(Effect::Steady, 0)) {
        l.steady = *c;
    }
    l.breathing.clear();
    for (size_t k = 0; k < BREATHING_MAX; k++) {
        if (!chosen(Effect::Breathing, k)) {
            continue;
        }
        const auto c = color(Effect::Breathing, k);
        if (c && *c != 0) {
            l.breathing.push_back(*c);
        }
    }
    for (size_t k = 0; k < COLORFUL_SLOTS; k++) {
        if (const auto c = color(Effect::ColorfulSteady, k)) {
            l.colorful[k] = *c;
        }
    }
}

// Imports the active profile of the vendor app, e.g. `XYSetting1Value=0006`.
std::optional<AppConfig> import_vendor() {
    const auto base = platform::config_dir();
    if (!base) {
        return std::nullopt;
    }
    const fs::path dir = *base / u8path(VENDOR_DIR);
    const auto main = read_utf16_ini(dir / "config.ini");
    if (!main) {
        return std::nullopt;
    }
    const auto profile = value(*main, "CurrentProfile");
    if (!profile) {
        return std::nullopt;
    }
    if (!std::all_of(profile->begin(), profile->end(), [](char ch) { return ch >= '0' && ch <= '9'; })) {
        return std::nullopt;
    }
    const auto psf = read_utf16_ini(dir / u8path("default" + std::string(*profile) + ".psf"));
    if (!psf) {
        return std::nullopt;
    }

    AppConfig cfg;
    for (size_t i = 0; i < STAGE_COUNT; i++) {
        const auto s = hex_of(*psf, util::format("XYSetting%zuValue", i + 1));
        if (!s) {
            return std::nullopt;
        }
        cfg.dpi.stages[i] = *s;
    }
    const auto enabled = hex_of(*psf, "DPIOffOnFlagValue");
    if (!enabled) {
        return std::nullopt;
    }
    cfg.dpi.enabled = static_cast<uint8_t>(*enabled);
    const auto active = hex_of(*psf, "CurrentDPILevelValue");
    if (!active) {
        return std::nullopt;
    }
    cfg.dpi.active = *active;

    // "030000": first byte is the rate index 0..3 (125/250/500/1000 Hz).
    const auto rate_value = hex_of(*psf, "PollingRateValue");
    if (!rate_value) {
        return std::nullopt;
    }
    const size_t rate = *rate_value >> 16;
    if (rate >= protocol::polling_rate::ALL.size()) {
        return std::nullopt;
    }
    cfg.polling = protocol::polling_rate::ALL[rate];

    // Optional parts: keep defaults when a key is missing.
    for (size_t i = 0; i < cfg.dpi_colors.size(); i++) {
        if (const auto v = value(*psf, util::format("DPILevelIndication%zuValuer", i)).and_then(rgb)) {
            cfg.dpi_colors[i] = *v;
        }
    }
    cfg.debounce = dec_of(*psf, "KeyDebounce").value_or(cfg.debounce);
    cfg.lod = dec_of(*psf, "LiftDetectionHeight") == uint8_t{1} ? Lod::Mm1 : Lod::Mm2;
    cfg.power.sleep_min = dec_of(*psf, "PowerDownTime").value_or(cfg.power.sleep_min);
    if (const auto m = dec_of(*psf, "MoveLightingOnOffMode")) {
        cfg.power.dark_while_moving = *m == 1;
    }
    import_lighting(*psf, cfg.lighting);
    import_buttons(*psf, cfg.buttons);
    return cfg;
}

} // namespace

// `%APPDATA%\Whisker`, resolved by the shell; `None` disables saving.
std::optional<fs::path> data_dir() {
#ifndef NDEBUG
    // Debug builds: `WHISKER_DATA=<dir>` keeps demo runs off the real data.
#ifdef _WIN32
    if (const wchar_t* dir = _wgetenv(L"WHISKER_DATA")) {
        return fs::path(dir);
    }
#else
    if (const char* dir = std::getenv("WHISKER_DATA")) {
        return fs::path(dir);
    }
#endif
#endif
    return platform::config_dir().transform([](const fs::path& base) { return base / u8path(APP_DIR); });
}

// Moves settings and statistics from the app's former folder name once.
void migrate_old_dir() {
    const auto base = platform::config_dir();
    if (!base) {
        return;
    }
    const fs::path old = *base / u8path(OLD_APP_DIR);
    const fs::path new_ = *base / u8path(APP_DIR);
    std::error_code ec;
    if (fs::is_directory(old, ec) && !fs::exists(new_, ec)) {
        fs::rename(old, new_, ec);
    }
}

// Writes via temp file + rename so a crash never leaves half a file.
void save_text(std::string_view name, std::string_view text) {
    const auto dir = data_dir();
    if (!dir) {
        return;
    }
    std::error_code ec;
    fs::create_directories(*dir, ec);
    if (ec) {
        return;
    }
    const fs::path tmp = *dir / u8path(std::string(name) + ".tmp");
    if (write_private(tmp, text)) {
        fs::rename(tmp, *dir / u8path(name), ec);
    }
}

std::optional<std::string> load_text(std::string_view name) {
    const auto dir = data_dir();
    if (!dir) {
        return std::nullopt;
    }
    return util::filter(read_file(*dir / u8path(name)), [](const std::string& t) { return valid_utf8(t); });
}

// Deletes only the files this app writes, then the folder if it is empty.
void remove_data() {
    const auto dir = data_dir();
    if (!dir) {
        return;
    }
    std::error_code ec;
    for (std::string_view name : {CONFIG_FILE, STATS_FILE}) {
        fs::remove(*dir / u8path(name), ec);
        fs::remove(*dir / u8path(std::string(name) + ".tmp"), ec);
    }
    // Removes only an empty folder, like Rust `remove_dir`.
    fs::remove(*dir, ec);
}

// `key=value` lines as pairs; other lines are ignored.
std::vector<std::pair<std::string_view, std::string_view>> pairs(std::string_view text) {
    std::vector<std::pair<std::string_view, std::string_view>> out;
    for (std::string_view l : lines(text)) {
        const auto kv = split_once(l, '=');
        if (!kv) {
            continue;
        }
        out.emplace_back(util::trim(kv->first), util::trim(kv->second));
    }
    return out;
}

AppConfig load_config() {
    AppConfig base = import_vendor().value_or(AppConfig{});
    const std::optional<std::string> text = load_text(CONFIG_FILE);
    AppConfig cfg = text ? parse_config(*text, std::move(base)) : std::move(base);
    return sanitize(std::move(cfg));
}

void save_config(const AppConfig& c) {
    save_text(CONFIG_FILE, format_config(c));
}

} // namespace store

#ifdef WHISKER_TESTS
#include <tuple>

#include "test.hpp"

using namespace store;
using protocol::Action;
using protocol::DEFAULT_ACTIONS;
using protocol::Effect;
using protocol::Lod;
using protocol::MacroEvent;
using protocol::PollingRate;
using protocol::Power;

using UsbIds = std::optional<std::pair<uint16_t, uint16_t>>;

TEST(config_roundtrip) {
    AppConfig c;
    c.dpi.stages = {6, 12, 22, 30, 51, 58};
    c.polling = PollingRate::Hz1000;
    c.setup_asked = true;
    c.lighting.effect = Effect::Breathing;
    c.lighting.breathing = {0xFF0000, 0x0000FF};
    c.debounce = 8;
    c.lod = Lod::Mm1;
    c.power = Power{.sleep_min = 3, .dark_while_moving = false};
    const AppConfig back = parse_config(format_config(c), AppConfig{});
    CHECK(back.dpi == c.dpi);
    CHECK_EQ(back.polling, c.polling);
    CHECK(back.lighting == c.lighting);
    CHECK((std::tuple(back.debounce, back.lod, back.power) == std::tuple(c.debounce, c.lod, c.power)));
    CHECK(back.setup_asked);
}

TEST(old_device_ids_migrate) {
    AppConfig c = parse_config("device=corsair\ndevice_usb=1B1C:1B80\n", AppConfig{});
    CHECK_EQ(c.device, std::optional<std::string>("corsair/auto"));
    CHECK(c.device_usb == UsbIds(std::pair(uint16_t{0x1B1C}, uint16_t{0x1B80})));
    c = parse_config("device=whiteshark-lionel\n", AppConfig{});
    CHECK_EQ(c.device, std::optional<std::string>("whiteshark/lionel"));
    const AppConfig back = parse_config(format_config(c), AppConfig{});
    CHECK((std::tuple(back.device, back.device_usb) == std::tuple(c.device, UsbIds())));
}

TEST(ignored_mice_roundtrip) {
    AppConfig c;
    c.ignored_mice = {"046D:C547", "05AC:024F:AB12"};
    const AppConfig back = parse_config(format_config(c), AppConfig{});
    CHECK(back.ignored_mice == c.ignored_mice);
}

TEST(update_settings_roundtrip) {
    AppConfig c;
    CHECK(c.update_check);
    c.update_check = false;
    c.update_checked = 1'790'000'000;
    c.update_skip = "0.9.1";
    const AppConfig back = parse_config(format_config(c), AppConfig{});
    CHECK(!back.update_check);
    CHECK_EQ(back.update_checked, c.update_checked);
    CHECK(back.update_skip == c.update_skip);
    CHECK(back.update_notified == std::nullopt);
}

TEST(buttons_and_macros_roundtrip) {
    using protocol::Edge;
    AppConfig c;
    c.buttons[3] = protocol::action::Macro{.index = 2, .mode = protocol::macro_mode::Toggle{}};
    c.buttons[5] = protocol::action::Key{.mods = 0x01, .usage = 0x06};
    c.macros[2] = {MacroEvent{.ev = protocol::ev::Key{0x04, Edge::Down}, .delay_ms = 30}};
    const AppConfig back = parse_config(format_config(c), AppConfig{});
    CHECK(back.buttons == c.buttons);
    CHECK(back.macros == c.macros);
}

TEST(vendor_buttons_swap_back_forward) {
    const Pairs psf = {{"Key3Value", "101000"}, {"Key4Value", "100800"}};
    std::array<Action, protocol::BUTTON_COUNT> b = DEFAULT_ACTIONS;
    import_buttons(psf, b);
    CHECK(b == DEFAULT_ACTIONS);
}

TEST(config_cannot_remove_left_click) {
    AppConfig c = parse_config("buttons=000000,100200,100400,100800,101000,400100", AppConfig{});
    c = sanitize(c);
    const Action left = protocol::action::Mouse{protocol::MB_LEFT};
    CHECK(std::find(c.buttons.begin(), c.buttons.end(), left) != c.buttons.end());
}

TEST(missing_keys_keep_base) {
    AppConfig base;
    base.debounce = 16;
    const AppConfig c = parse_config("polling=1000\nbroken line\nlighting=x", base);
    CHECK_EQ(c.debounce, 16);
    CHECK_EQ(c.polling, PollingRate::Hz1000);
}

TEST(vendor_grid_parsing) {
    const auto g = grid("FF0000|00FF00;0000FF");
    CHECK(g == (std::vector<std::vector<std::string_view>>{{"FF0000", "00FF00"}, {"0000FF"}}));
}
#endif
