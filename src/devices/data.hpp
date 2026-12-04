// Parser of the catalogue file `data/mice.toml` (format: see the
// `devices` module doc). Hand-written, no crates; it never panics and
// every error names its 1-based line.
//
//     text ──lines──> blocks [[brand]] / [[mouse]] ──keys──> records
//
// Rust `pub(super)`: for devices.cpp only. Every `string_view` points
// into the parsed `src` (Rust lifetime `'a`).
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "devices.hpp"
#include "drivers/drivers.hpp"
#include "i18n.hpp"

namespace devices::data {

// A parse failure at a 1-based line.
struct ParseError {
    size_t line = 0;
    std::string msg;

    bool operator==(const ParseError&) const = default;

    // Rust `Display`: "line {line}: {msg}".
    std::string to_string() const;
};

// One `[[brand]]` block.
struct BrandRec {
    std::string_view id;
    // Empty when `label` names the group.
    std::string_view name;
    std::optional<i18n::T> label;
    bool in_names = false;
    // Family of its models unless a model says otherwise.
    Family family = Family::NoDriver;
    // Vendor id of "Other <brand> mouse (auto-detect)", if any.
    std::optional<uint16_t> auto_;
    // Model words verified on hardware through the auto entry.
    std::vector<std::string_view> verified;
    // Product ids of `auto` shared by many models (Unifying, Bolt…).
    std::vector<uint16_t> receivers;
};

// One `[[mouse]]` block.
struct MouseRec {
    std::string_view brand;
    std::string_view model;
    uint16_t vid = 0;
    std::vector<std::pair<uint16_t, std::optional<Link>>> pids;
    // `None`: the brand's family.
    std::optional<Family> family;
    Support support = Support::StatsOnly;
    std::optional<drivers::DpiRange> dpi;
    std::vector<uint32_t> rates;
    std::vector<uint32_t> stage_dpi;
    std::optional<uint8_t> buttons;
    std::optional<Layout> layout;
};

// The whole file, records in file order.
struct Data {
    std::vector<BrandRec> brands;
    std::vector<MouseRec> mice;
};

// Parses the catalogue file.
std::expected<Data, ParseError> parse(std::string_view src);

// `left 2, top 1, tilt`: counted parts with their number, the others
// as bare words; `plain` alone for none.
std::expected<Layout, std::string> layout(std::string_view v);

} // namespace devices::data
