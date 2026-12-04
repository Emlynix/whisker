// Settings › Mouse tab (hardware info, diagnostics), the "which mouse
// do you use?" dialog and the new-mouse banner.
//
// Drawing functions (pub(super)) are in view/internal.hpp.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "devices.hpp"
#include "i18n.hpp"

namespace view::device {

// Support level as a colour: full, experimental, partial, statistics only.
enum class Badge {
    Good,
    Warn,
    Partial,
    Muted,
};

// One model row of the detect dialog.
struct DetectRow {
    std::string title;
    std::string sub;
    std::string badge;
    Badge kind;
    // Model id to store, or `store::GENERIC_DEVICE`.
    std::string choice;

    bool operator==(const DetectRow&) const = default;
};

// A connected mouse on step 1 of the dialog.
struct Found {
    std::string title;
    // Support level as text, e.g. "Supported".
    std::string badge;
    Badge kind;
    // The mouse in use now.
    bool current;
    // Tag after the support level, e.g. `T::ViaReceiver`.
    std::optional<i18n::T> via;
    // Its catalogue entry as (brand, model) list positions.
    size_t brand;
    size_t model;
    std::pair<uint16_t, uint16_t> usb;

    bool operator==(const Found&) const = default;
};

// A brand in the left list; `kind` = best support among its models.
struct BrandRow {
    std::string name;
    Badge kind;

    bool operator==(const BrandRow&) const = default;
};

// List the arrow keys move in.
enum class Pane {
    Brands,
    Models,
};

// Step of the dialog: the mice still being listed, the detected mice,
// or the whole catalogue.
enum class DetectStep {
    // Listing the mice runs on its thread; nothing to choose yet.
    Searching,
    Found,
    List,
};

// The "which mouse" dialog: detected mice, brands, models of one brand.
struct Detect {
    DetectStep step;
    std::vector<Found> found;
    std::vector<BrandRow> brands;
    // Models of the selected brand.
    std::vector<DetectRow> models;
    size_t brand;
    size_t model;
    // The mouse in use: catalogue id and the support its driver found
    // (an auto-detect entry that named a verified model).
    std::optional<std::pair<std::string, devices::Support>> live;
    // The detected mouse the selection came from, if any.
    std::optional<size_t> chip;
    // Step 1 pick when the lists opened; "Back" restores it.
    std::optional<size_t> kept;
    Pane pane;
    // First visible row of each list.
    size_t brand_top;
    size_t model_top;
    // Arrow keys were used: outline the list they move in.
    bool keys;
    // A scan is listing the mice again: the rows shown are the last list.
    bool refetching;

    bool operator==(const Detect&) const = default;
};

// "New mouse connected: Logitech G305 (Supported)  [Not now] [Switch]".
struct Banner {
    std::string name;
    std::string badge;
    Badge kind;

    bool operator==(const Banner&) const = default;
};

// Device page content prepared by the controller: (caption, value) rows.
struct DeviceView {
    std::vector<std::pair<i18n::T, std::string>> rows;
    // Firmware version for the Overview line; empty if unknown.
    std::string firmware;
    // Raw status bytes as hex, for bug reports; empty if none.
    std::string status;
    bool offline = false;
    // Driver not yet verified on hardware: ask for reports.
    bool experimental = false;

    bool operator==(const DeviceView&) const = default;
};

// Rows of a detect list shown at once.
inline constexpr size_t LIST_ROWS = 9;

// The list under a pointer position, for the mouse wheel.
std::optional<Pane> detect_pane_at(float x, float y);

} // namespace view::device
