// "Help add your mouse" report: what the OS and the read-only driver
// probe tell about one connected mouse, as Markdown for a public GitHub
// issue or for sending to the developers. Built in English
// (`i18n::with_lang`). Private by construction: no serial numbers, no
// paths, and of a Bluetooth mouse neither the address nor the name (the
// owner names it in the OS, often after themselves).
//
//   ### Mouse report: <product> (VID:PID)     header, system, catalogue
//   #### HID collections                     one table row per collection
//   #### Driver probe                         one line per driver tried
//   #### Verification                         guided checks (if run)
//   #### Catalogue entry                      ```toml [[mouse]] block
#include "app/report.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "app/internal.hpp"
#include "devices.hpp"
#include "drivers/drivers.hpp"
#include "hid_link.hpp"
#include "mouse.hpp"
#include "util.hpp"
#include "whisker.hpp"

namespace app::report {

using devices::Support;
using drivers::Ability;
using drivers::DpiRange;
using drivers::Ident;
using drivers::Reading;
using hid_link::DeviceInfo;
using hid_link::HidDevice;
using hid_link::ReportLayout;
using hid_link::Transport;
using mouse::Probe;
using mouse::Probed;
using mouse::Target;
namespace probed = mouse::probed;
namespace target = mouse::target;

namespace {

// GitHub refuses longer new-issue links; the body is pasted instead.
constexpr size_t URL_MAX = 6000;
constexpr uint16_t DESKTOP_PAGE = 0x01;
constexpr uint16_t MOUSE_USAGE = 0x02;
// Bytes of a raw descriptor per hex line.
constexpr size_t HEX_LINE = 16;

// Rust `env!("CARGO_PKG_VERSION")`.
constexpr std::string_view VERSION = WHISKER_VERSION;

// Rust `char::is_control` (general category Cc).
constexpr bool is_control(char32_t c) {
    return c < 0x20 || (c >= 0x7F && c <= 0x9F);
}

// Rust `char::is_whitespace` (Unicode White_Space).
constexpr bool is_whitespace(char32_t c) {
    return (c >= 0x09 && c <= 0x0D) || c == 0x20 || c == 0x85 || c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) ||
           c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000;
}

// Rust `str::trim` (Unicode whitespace).
std::string trim(std::string_view s) {
    const std::u32string cs = utf8::chars(s);
    size_t from = 0;
    size_t to = cs.size();
    while (from < to && is_whitespace(cs[from])) {
        from++;
    }
    while (to > from && is_whitespace(cs[to - 1])) {
        to--;
    }
    return utf8::encode(std::u32string_view(cs).substr(from, to - from));
}

// Rust `parts.join(sep)`.
std::string join_str(std::span<const std::string> parts, std::string_view sep) {
    std::string out;
    for (size_t i = 0; i < parts.size(); i++) {
        if (i > 0) {
            out += sep;
        }
        out += parts[i];
    }
    return out;
}

// A string the device reports, safe in Markdown and TOML: no control
// characters, table bars, code fences, quotes or @mentions.
std::string clean(std::string_view s) {
    std::u32string cs = utf8::chars(s);
    for (char32_t& c : cs) {
        const bool unsafe = c == '|' || c == '`' || c == '@' || c == '"' || c == '<' || c == '>';
        if (is_control(c) || unsafe) {
            c = ' ';
        }
    }
    return trim(utf8::encode(cs));
}

} // namespace

// "Logitech G305", else the vendor and product ids.
std::string product(const DeviceInfo& d) {
    const std::string name = trim(clean(d.manufacturer) + " " + clean(d.product));
    if (name.empty()) {
        return usb_id(d);
    }
    return name;
}

std::string usb_id(const DeviceInfo& d) {
    return util::format("%04X:%04X", static_cast<unsigned>(d.vid), static_cast<unsigned>(d.pid));
}

std::string title(const DeviceInfo& d) {
    return "Mouse report: " + product(d) + " (" + usb_id(d) + ")";
}

std::string_view transport(Transport t) {
    switch (t) {
    case Transport::Usb:
        return "USB";
    case Transport::Bluetooth:
        return "Bluetooth";
    case Transport::Other:
        return "other";
    }
    return "other";
}

namespace {

std::string_view or_none(std::string_view s) {
    if (s.empty()) {
        return "(none)";
    }
    return s;
}

// Transport of the mouse collection.
std::string_view link_of(const HidDevice& dev) {
    if (dev.collections.empty()) {
        return "unknown";
    }
    return transport(dev.collections.front().second.transport);
}

std::string join(std::span<const uint32_t> v, std::string_view sep) {
    std::vector<std::string> parts;
    for (uint32_t x : v) {
        parts.push_back(std::to_string(x));
    }
    return join_str(parts, sep);
}

std::string dpi_text(const DpiRange& r) {
    if (const auto* s = std::get_if<drivers::dpi_range::Steps>(&r)) {
        return util::format("%u..%u step %u", s->min_, s->max_, s->step);
    }
    return join(std::get<drivers::dpi_range::List>(r)._0, "/");
}

std::string_view support(Support s) {
    switch (s) {
    case Support::Full:
        return "full";
    case Support::Experimental:
        return "experimental";
    case Support::Partial:
        return "partial";
    case Support::StatsOnly:
        return "statistics only";
    }
    return "statistics only";
}

std::string catalogue(const DeviceInfo& d) {
    const devices::Match found = devices::match_device(d);
    if (const auto* k = std::get_if<devices::match::Known>(&found)) {
        const devices::Model& m = *k->_0;
        std::vector<std::string> facts = {std::string(support(m.support))};
        if (m.dpi) {
            facts.push_back("DPI " + dpi_text(*m.dpi));
        }
        if (!m.rates.empty()) {
            facts.push_back("rates " + join(m.rates, "/"));
        }
        if (m.buttons) {
            facts.push_back(std::to_string(*m.buttons) + " buttons");
        }
        return m.full_name() + " (" + join_str(facts, ", ") + ")";
    }
    if (const auto* g = std::get_if<devices::match::Guess>(&found)) {
        return "not listed; same vendor as " + g->_0->full_name();
    }
    return "not listed";
}

std::string usage(uint16_t page, uint16_t usage) {
    const std::string_view name = page == DESKTOP_PAGE && usage == MOUSE_USAGE ? " (mouse)" : "";
    return util::format("0x%04X:0x%04X", static_cast<unsigned>(page), static_cast<unsigned>(usage)) + std::string(name);
}

std::string hex_list(std::span<const uint8_t> ids) {
    std::vector<std::string> parts;
    for (uint8_t b : ids) {
        parts.push_back(util::format("0x%02X", static_cast<unsigned>(b)));
    }
    return join_str(parts, ", ");
}

// Caps summary and raw descriptor of one collection.
std::vector<std::string> caps(std::string_view usage, const ReportLayout& l) {
    std::vector<std::string> out = {std::string(), std::string(usage) + ":"};
    for (const std::string& s : l.summary) {
        out.push_back("- " + s);
    }
    if (!l.descriptor) {
        return out;
    }
    const std::vector<uint8_t>& bytes = *l.descriptor;
    out.emplace_back("```text");
    for (size_t at = 0; at < bytes.size(); at += HEX_LINE) {
        std::vector<std::string> row;
        for (size_t k = at; k < bytes.size() && k < at + HEX_LINE; k++) {
            row.push_back(util::format("%02X", static_cast<unsigned>(bytes[k])));
        }
        out.push_back(join_str(row, " "));
    }
    out.emplace_back("```");
    return out;
}

// Table of collections, their caps and raw descriptors.
std::vector<std::string> collections(const HidDevice& dev) {
    std::vector<std::string> out = {
        "#### HID collections",
        "| Usage page:usage | Interface | Link | Input / output / feature bytes | Report IDs |",
        "|---|---|---|---|---|",
    };
    for (const auto& [c, l] : dev.collections) {
        const std::string u = usage(c.usage_page, c.usage);
        const std::string iface = l.interface ? std::to_string(*l.interface) : "-";
        const std::string ids = l.report_ids.empty() ? "none" : hex_list(l.report_ids);
        const std::string lens = util::format("%zu / %zu / %zu", l.input_len, l.output_len, l.feature_len);
        out.push_back("| " + u + " | " + iface + " | " + std::string(transport(l.transport)) + " | " + lens + " | " + ids + " |");
    }

    for (const auto& [c, l] : dev.collections) {
        const std::vector<std::string> lines = caps(usage(c.usage_page, c.usage), l);
        out.insert(out.end(), lines.begin(), lines.end());
    }
    const bool none = std::ranges::all_of(dev.collections, [](const auto& cl) { return !cl.second.descriptor.has_value(); });
    if (none) {
        out.emplace_back();
        out.emplace_back("Raw report descriptors: not available on this OS (caps above).");
    }
    return out;
}

// Name, firmware and protocol; the serial number stays out.
std::string ident_text(const Ident& i) {
    return "name \"" + clean(i.name) + "\", firmware \"" + clean(i.firmware) + "\", protocol \"" + clean(i.protocol) + "\"";
}

std::string ability_text(const Ability& a) {
    const std::string dpi = a.dpi ? "DPI " + dpi_text(*a.dpi) : "DPI not settable";
    const std::string rates = a.rates.empty() ? "rates unknown" : "rates " + join(a.rates, "/");
    const std::string_view battery = a.battery ? "battery yes" : "battery no";
    return dpi + ", " + rates + ", " + std::string(battery);
}

std::string reading_text(const Reading* r) {
    if (r == nullptr) {
        return "no reading (asleep or not answering)";
    }
    const auto show = [](std::optional<uint32_t> v, std::string_view unit) {
        if (!v) {
            return std::string("?");
        }
        return std::to_string(*v) + std::string(unit);
    };
    const std::string battery = r->battery ? std::to_string(*r->battery) + " %" : "?";
    return "reading: battery " + battery + ", DPI " + show(r->dpi, "") + ", rate " + show(r->rate_hz, " Hz");
}

std::string probed_text(const Probed& p) {
    if (std::holds_alternative<probed::Refused>(p)) {
        return "did not accept the device";
    }
    if (const auto* st = std::get_if<probed::Status>(&p)) {
        if (!st->_1) {
            return "opened " + usb_id(st->_0) + ", no status reply";
        }
        const protocol::Status& s = *st->_1;
        const std::optional<std::string_view> known = devices::sensor_name(s.sensor);
        const std::string sensor = known ? std::string(*known) : util::format("0x%02X", static_cast<unsigned>(s.sensor));
        return "opened " + usb_id(st->_0) + "; status: battery " + std::to_string(s.battery) + " %, DPI stage " +
               std::to_string(s.active_stage + 1) + ", sensor " + sensor;
    }
    const auto& d = std::get<probed::Driver>(p);
    const Reading* reading = d._3 ? &*d._3 : nullptr;
    return "opened " + usb_id(d._0) + "; " + ident_text(d._1) + "; " + ability_text(d._2) + "; " + reading_text(reading);
}

std::vector<std::string> probes(std::span<const Probe> list) {
    std::vector<std::string> out = {"#### Driver probe (identify and read requests only)"};
    if (list.empty()) {
        out.emplace_back("- No Whisker driver knows this vendor id.");
    }
    for (const Probe& p : list) {
        out.push_back("- " + std::string(driver_name(p.target)) + ": " + probed_text(p.got));
        for (const std::string& n : p.notes) {
            out.push_back("  - " + clean(n));
        }
    }
    return out;
}

// Family word of the data file for a driver.
std::string_view family_word(const Target& t) {
    return std::visit(util::overloaded{
                          [](const target::Lionel&) { return std::string_view("telink-m022"); },
                          [](const target::Hidpp&) { return std::string_view("hidpp"); },
                          [](const target::Razer&) { return std::string_view("razer"); },
                          [](const target::Eternico&) { return std::string_view("eternico"); },
                          [](const target::Sinowealth&) { return std::string_view("sinowealth"); },
                          [](const target::SteelSeries&) { return std::string_view("steelseries"); },
                          [](const target::OemHid&) { return std::string_view("oemhid"); },
                          [](const target::Asus&) { return std::string_view("asus"); },
                          [](const target::Corsair&) { return std::string_view("corsair"); },
                          [](const target::Roccat&) { return std::string_view("roccat"); },
                          [](const target::Bluetooth&) { return std::string_view("none"); },
                          [](const target::Nothing&) { return std::string_view("none"); },
                      },
                      static_cast<const Target::variant&>(t));
}

// "Dream Machines" -> "dream-machines"; "unknown" when empty.
std::string slug(std::string_view s) {
    // Bytes, not chars: a multi-byte char adds one '-' either way.
    std::string out;
    for (char c : s) {
        const bool alnum = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
        if (alnum) {
            out.push_back(c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c);
            continue;
        }
        if (!out.empty() && !out.ends_with('-')) {
            out.push_back('-');
        }
    }
    while (out.ends_with('-')) {
        out.pop_back();
    }
    if (out.empty()) {
        return "unknown";
    }
    return out;
}

// Ready-to-paste `[[mouse]]` block for data/mice.toml.
std::vector<std::string> data_block(const DeviceInfo& d, std::span<const Probe> list) {
    // A receiver calls itself "USB Receiver"; the mouse behind it knows better.
    std::optional<std::string> reported;
    for (const Probe& p : list) {
        const auto* drv = std::get_if<probed::Driver>(&p.got);
        if (drv == nullptr || clean(drv->_1.name).empty()) {
            continue;
        }
        reported = clean(drv->_1.name);
        break;
    }
    const std::string model = reported ? *reported : clean(d.product);
    // The first driver that opened the mouse, with its abilities if it has any.
    std::optional<std::pair<Target, const Ability*>> opened;
    for (const Probe& p : list) {
        if (const auto* drv = std::get_if<probed::Driver>(&p.got)) {
            opened.emplace(p.target, &drv->_2);
            break;
        }
        if (std::holds_alternative<probed::Status>(p.got)) {
            opened.emplace(p.target, nullptr);
            break;
        }
    }
    const std::string_view family = opened ? family_word(opened->first) : "none";
    const std::string_view support = family == "none" ? "stats-only" : "experimental";
    std::vector<std::string> out = {"#### Catalogue entry (paste into data/mice.toml)", "```toml"};

    // A new brand needs its own block before the mouse.
    std::string brand;
    const devices::Match found = devices::match_device(d);
    if (const auto* k = std::get_if<devices::match::Known>(&found)) {
        brand = k->_0->brand;
    } else if (const auto* g = std::get_if<devices::match::Guess>(&found)) {
        brand = g->_0->brand;
    } else {
        const std::string id = slug(d.manufacturer);
        const std::string name = d.manufacturer.empty() ? id : clean(d.manufacturer);
        out.push_back("[[brand]]");
        out.push_back("id = " + id);
        out.push_back("name = \"" + name + "\"");
        out.push_back("family = " + std::string(family));
        out.emplace_back();
        brand = id;
    }
    out.emplace_back("[[mouse]]");
    out.push_back("brand = " + brand);
    out.push_back("model = \"" + model + "\"");
    out.push_back(util::format("vid = 0x%04X", static_cast<unsigned>(d.vid)));
    out.push_back(util::format("pids = 0x%04X", static_cast<unsigned>(d.pid)));
    out.push_back("family = " + std::string(family));
    out.push_back("support = " + std::string(support));
    if (opened && opened->second != nullptr) {
        const Ability& a = *opened->second;
        if (a.dpi) {
            if (const auto* s = std::get_if<drivers::dpi_range::Steps>(&*a.dpi)) {
                out.push_back(util::format("dpi = %u..%u step %u", s->min_, s->max_, s->step));
            }
        }
        if (!a.rates.empty()) {
            out.push_back("rates = " + join(a.rates, ", "));
        }
    }
    out.emplace_back("```");
    return out;
}

// Rust `out.extend(lines)`.
void extend(std::vector<std::string>& out, const std::vector<std::string>& lines) {
    out.insert(out.end(), lines.begin(), lines.end());
}

// Percent-encoding of everything but unreserved characters (RFC 3986).
std::string encode(std::string_view s) {
    std::string out;
    for (char ch : s) {
        const auto b = static_cast<unsigned char>(ch);
        const bool alnum = (b >= '0' && b <= '9') || (b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z');
        if (alnum || b == '-' || b == '.' || b == '_' || b == '~') {
            out.push_back(ch);
            continue;
        }
        out += util::format("%%%02X", static_cast<unsigned>(b));
    }
    return out;
}

} // namespace

// The device as the report may show it: a Bluetooth mouse without the
// name and address the OS knows it by.
DeviceInfo public_(const DeviceInfo& d) {
    if (!d.bt_address) {
        return d;
    }
    DeviceInfo out = d;
    out.product.clear();
    out.bt_address.reset();
    return out;
}

// The whole report as Markdown.
std::string text(const Input& i) {
    const bool bluetooth = i.dev.info.bt_address.has_value();
    const DeviceInfo pub = public_(i.dev.info);
    const DeviceInfo& d = pub;
    std::vector<std::string> out = {"### " + title(d), std::string()};
    out.push_back("- " + std::string(APP_NAME) + " " + std::string(VERSION) + " on " + std::string(i.os));
    out.push_back("- Manufacturer: " + std::string(or_none(clean(d.manufacturer))));
    const std::string product = bluetooth ? std::string("(Bluetooth name left out)") : std::string(or_none(clean(d.product)));
    out.push_back("- Product: " + product);
    out.push_back("- USB ID: " + usb_id(d) + ", release " + devices::bcd_version(d.version));
    const std::string_view link = bluetooth ? std::string_view("Bluetooth LE") : link_of(i.dev);
    out.push_back("- Connection: " + std::string(link));
    out.push_back("- Catalogue: " + catalogue(d));

    out.emplace_back();
    extend(out, collections(i.dev));
    out.emplace_back();
    extend(out, probes(i.probes));
    if (!i.checks.empty()) {
        out.emplace_back();
        out.emplace_back("#### Verification (guided checks on the real mouse)");
        out.insert(out.end(), i.checks.begin(), i.checks.end());
    }
    out.emplace_back();
    extend(out, data_block(d, i.probes));
    return join_str(out, "\n");
}

// Driver display name in the report.
std::string_view driver_name(const Target& t) {
    return std::visit(util::overloaded{
                          [](const target::Lionel&) { return std::string_view("Telink M022 (White Shark Lionel family)"); },
                          [](const target::Hidpp&) { return std::string_view("Logitech HID++ 2.0"); },
                          [](const target::Razer&) { return std::string_view("Razer"); },
                          [](const target::Eternico&) { return std::string_view("Eternico (listen-only)"); },
                          [](const target::Sinowealth&) { return std::string_view("Sinowealth OEM"); },
                          [](const target::SteelSeries&) { return std::string_view("SteelSeries"); },
                          [](const target::OemHid&) { return std::string_view("ATK / VXE / VGN / Lamzu OEM"); },
                          [](const target::Asus&) { return std::string_view("ASUS ROG"); },
                          [](const target::Corsair&) { return std::string_view("Corsair Bragi"); },
                          [](const target::Roccat&) { return std::string_view("Roccat Kone"); },
                          [](const target::Bluetooth&) { return std::string_view("none"); },
                          [](const target::Nothing&) { return std::string_view("none"); },
                      },
                      static_cast<const Target::variant&>(t));
}

// New-issue link with title and body, or the empty page when too long.
Issue issue(std::string_view base, std::string_view title, std::string_view body) {
    std::string url = std::string(base) + "?title=" + encode(title) + "&body=" + encode(body);
    if (url.size() <= URL_MAX) {
        return issue_::Prefilled{std::move(url)};
    }
    return issue_::Paste{std::string(base)};
}

} // namespace app::report

#ifdef WHISKER_TESTS
#include <cstdlib>

#include "test.hpp"

namespace {

using namespace app::report;
using hid_link::DeviceInfo;
using hid_link::HidDevice;
using hid_link::Interface;
using hid_link::ReportLayout;
using hid_link::Transport;
using mouse::Probe;
using mouse::Probed;
namespace target = mouse::target;
namespace probed = mouse::probed;

ReportLayout layout(Transport transport, std::vector<uint8_t> ids) {
    return ReportLayout{
        .transport = transport,
        .interface = uint8_t{1},
        .input_len = 8,
        .output_len = 0,
        .feature_len = 33,
        .report_ids = std::move(ids),
        .descriptor = std::nullopt,
        .summary = {"input id 0x02: buttons 0x09:0x01-0x05"},
    };
}

HidDevice device(std::optional<std::string_view> bt) {
    const DeviceInfo info{
        .vid = 0x1234,
        .pid = 0x5678,
        .version = 0x0112,
        .manufacturer = "Acme",
        .product = "Glide \"Pro\"",
        .serial = "SN-SECRET-42",
        .bt_address = bt.transform([](std::string_view s) { return std::string(s); }),
    };
    const Interface mouse{
        .path = R"(\\?\hid#vid_1234&pid_5678&mi_01#7&secret&0&0000#{guid})",
        .info = info,
        .usage_page = 1,
        .usage = 2,
        .output_len = 0,
        .feature_len = 33,
    };
    Interface vendor = mouse;
    vendor.usage_page = 0xFF00;
    vendor.usage = 1;
    const Transport t = bt ? Transport::Bluetooth : Transport::Usb;
    return HidDevice{info, {{mouse, layout(t, {2})}, {vendor, layout(t, {})}}};
}

std::string report(const HidDevice& dev, std::span<const Probe> probes) {
    return text(Input{dev, probes, {}, "Windows 11 26300"});
}

bool has(std::string_view t, std::string_view s) {
    return t.find(s) != std::string_view::npos;
}

} // namespace

TEST_CASE("report_keeps_private_data_out") {
    const HidDevice dev = device("B66B18D71E00");
    const drivers::Ident ident{.name = "Glide", .firmware = "1.2", .serial = "IDENT-SERIAL-7", .protocol = "X"};
    const Probe probes[] = {Probe{target::Razer{}, probed::Driver{dev.info, ident, drivers::Ability{}, std::nullopt}, {}}};
    const std::string t = report(dev, probes);
    CHECK((!has(t, "SN-SECRET-42") && !has(t, "IDENT-SERIAL-7")));
    // No paths.
    CHECK((!has(t, "secret") && !has(t, R"(\\?\)")));
    // Bluetooth: neither the address, not even masked, nor the name
    // the owner gave the mouse; the text can be sent as it is.
    CHECK((!has(t, "B6:6B") && !has(t, "B66B") && !has(t, "1E:00")));
    CHECK(!has(t, dev.info.product));
    CHECK(has(t, "- Connection: Bluetooth LE\n"));
    const char* env = std::getenv("USERNAME");
    const std::string user = env != nullptr ? env : "";
    CHECK((user.empty() || !has(t, user)));
}

TEST_CASE("probe_notes_and_the_mouse_name_reach_the_report") {
    // Issues #2 and #4: a Logitech receiver calls itself "USB Receiver".
    const HidDevice dev = device(std::nullopt);
    drivers::Ident ident;
    ident.name = "G502 X PLUS";
    std::vector<std::string> notes = {"features (index:id): 00:0000, 01:0001", "onboard mode: `x`"};
    const Probe probes[] = {Probe{target::Hidpp{}, probed::Driver{dev.info, ident, drivers::Ability{}, std::nullopt}, std::move(notes)}};
    const std::string t = report(dev, probes);

    CHECK(has(t, "  - features (index:id): 00:0000, 01:0001"));
    // Cleaned like every string from a device.
    CHECK(has(t, "  - onboard mode:  x"));
    CHECK(has(t, "model = \"G502 X PLUS\""));
}

TEST_CASE("report_lists_collections_probe_and_data_block") {
    const HidDevice dev = device(std::nullopt);
    const drivers::Ability a{
        .dpi = drivers::DpiRange{drivers::dpi_range::Steps{.min_ = 100, .max_ = 8000, .step = 50}},
        .rates = {125, 1000},
        .battery = true,
        .stages = std::nullopt,
    };
    const Probe probes[] = {
        Probe{target::Corsair{}, probed::Refused{}, {}},
        Probe{target::Razer{}, probed::Driver{dev.info, drivers::Ident{}, a, std::nullopt}, {}},
    };
    const std::string t = report(dev, probes);
    CHECK(t.starts_with("### Mouse report: Acme Glide  Pro (1234:5678)"));
    // Device strings are cleaned.
    CHECK_EQ(clean("a@b|c`d\ne"), "a b c d e");
    CHECK((has(t, "- Whisker ") && has(t, "on Windows 11 26300")));
    CHECK(has(t, "| 0x0001:0x0002 (mouse) | 1 | USB | 8 / 0 / 33 | 0x02 |"));
    CHECK(has(t, "| 0xFF00:0x0001 | 1 | USB | 8 / 0 / 33 | none |"));
    CHECK(has(t, "- Corsair Bragi: did not accept the device"));
    CHECK(has(t, "DPI 100..8000 step 50, rates 125/1000, battery yes"));

    const size_t at = t.find("```toml\n");
    CHECK(at != std::string::npos);
    const std::string_view block = std::string_view(t).substr(at + std::string_view("```toml\n").size());
    CHECK(has(t, "not available on this OS"));
    const std::string_view toml = block.substr(0, block.find("```"));
    // The block pastes into data/mice.toml.
    CHECK((devices::check_data(toml) == std::expected<size_t, std::string>(1)));
    CHECK(block.starts_with("[[brand]]\nid = acme\nname = \"Acme\"\nfamily = razer\n\n[[mouse]]\nbrand = acme\nmodel = \"Glide  "
                            "Pro\"\nvid = 0x1234\npids = 0x5678\nfamily = razer\nsupport = experimental\ndpi = 100..8000 step "
                            "50\nrates = 125, 1000\n```"));
}

TEST_CASE("long_reports_are_pasted") {
    const std::string_view base = "https://github.com/Emlynix/whisker/issues/new";
    const Issue short_ = issue(base, "Mouse report: A", "a b&c");
    const auto* url = std::get_if<issue_::Prefilled>(&short_);
    // Short report goes in the link.
    CHECK(url != nullptr);
    if (url == nullptr) {
        return;
    }
    CHECK_EQ(url->url, std::string(base) + "?title=Mouse%20report%3A%20A&body=a%20b%26c");
    CHECK((issue(base, "t", std::string(URL_MAX, 'x')) == Issue{issue_::Paste{std::string(base)}}));
}
#endif
