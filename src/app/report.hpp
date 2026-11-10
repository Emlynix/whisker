// "Help add your mouse" report: what the OS and the read-only driver
// probe tell about one connected mouse, as Markdown for a public GitHub
// issue. Built in English (`i18n::with_lang`). Private by construction:
// no serial numbers, no paths, Bluetooth address masked to its last two
// bytes.
//
//   ### Mouse report: <product> (VID:PID)     header, system, catalogue
//   #### HID collections                     one table row per collection
//   #### Driver probe                         one line per driver tried
//   #### Verification                         guided checks (if run)
//   #### Catalogue entry                      ```toml [[mouse]] block
#pragma once

#include <span>
#include <string>
#include <string_view>
#include <variant>

#include "hid_link.hpp"
#include "mouse.hpp"

namespace app::report {

// Everything the report is made of.
struct Input {
    const hid_link::HidDevice& dev;
    std::span<const mouse::Probe> probes;
    // Verification result lines, if the checks ran.
    std::span<const std::string> checks;
    std::string_view os;
};

// How the new-issue page gets the report. Namespace `issue_`: `issue` is
// the function below.
namespace issue_ {

// Title and body in the link.
struct Prefilled {
    std::string url;
    bool operator==(const Prefilled&) const = default;
};

// Too long for a link: the empty page; the body goes to the clipboard.
struct Paste {
    std::string url;
    bool operator==(const Paste&) const = default;
};

} // namespace issue_

using Issue = std::variant<issue_::Prefilled, issue_::Paste>;

// "Logitech G305", else the vendor and product ids.
std::string product(const hid_link::DeviceInfo& d);

std::string usb_id(const hid_link::DeviceInfo& d);

std::string title(const hid_link::DeviceInfo& d);

std::string_view transport(hid_link::Transport t);

// The whole report as Markdown.
std::string text(const Input& i);

// Driver display name in the report.
std::string_view driver_name(const mouse::Target& t);

// New-issue link with title and body, or the empty page when too long.
Issue issue(std::string_view base, std::string_view title, std::string_view body);

} // namespace app::report
