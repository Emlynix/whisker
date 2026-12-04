// Drivers for mice beyond the Lionel family. Each driver owns a HID
// channel and offers the same small surface: identify, read status,
// set DPI and report rate.
//
//   mouse service ──> Driver::{Hidpp, Razer} ──> hid_link::raw::Channel
#include "drivers/drivers.hpp"

#include <algorithm>
#include <array>
#include <utility>

#include "util.hpp"

namespace drivers {

bool Pick::allows(uint16_t vid_, uint16_t pid) const {
    return (!vid || *vid == vid_) && (pids.empty() || std::ranges::find(pids, pid) != pids.end());
}

std::vector<hid_link::Interface> Pick::interfaces(uint16_t vid_) const {
    std::vector<hid_link::Interface> out;
    for (hid_link::Interface& i : hid_link::raw::interfaces(vid_)) {
        if (allows(i.info.vid, i.info.pid)) {
            out.push_back(std::move(i));
        }
    }
    return out;
}

std::vector<uint32_t> DpiRange::values() const {
    if (const auto* l = std::get_if<dpi_range::List>(this)) {
        return l->_0;
    }

    // `(min..=max).step_by(step.max(1))`, without overflow at u32::MAX.
    const auto& s = util::must(std::get_if<dpi_range::Steps>(this));
    const uint32_t step = std::max<uint32_t>(s.step, 1);
    std::vector<uint32_t> out;
    for (uint32_t v = s.min_; v <= s.max_;) {
        out.push_back(v);
        const auto next = util::checked_add(v, step);
        if (!next) {
            break;
        }
        v = *next;
    }
    return out;
}

uint8_t percent_from_mv(uint16_t mv) {
    struct Point {
        uint16_t volts;
        uint8_t percent;
    };
    constexpr std::array<Point, 7> CURVE = {{
        {4150, 100},
        {4000, 85},
        {3900, 70},
        {3800, 50},
        {3700, 30},
        {3600, 10},
        {3500, 0},
    }};
    if (mv >= CURVE[0].volts) {
        return 100;
    }
    for (size_t k = 0; k + 1 < CURVE.size(); k++) {
        const auto [hv, hp] = CURVE[k];
        const auto [lv, lp] = CURVE[k + 1];
        if (mv >= lv) {
            const float t = static_cast<float>(mv - lv) / static_cast<float>(hv - lv);
            return static_cast<uint8_t>(lp + util::to_int<uint8_t>(util::round(static_cast<float>(hp - lp) * t)));
        }
    }
    return 0;
}

} // namespace drivers

#ifdef WHISKER_TESTS
#include "test.hpp"

using namespace drivers;

TEST_CASE("pick_limits_vendor_and_products") {
    const Pick any;
    CHECK(any.allows(0x1B1C, 0x1B80));
    const Pick vendor{uint16_t{0x1B1C}, {}};
    CHECK((vendor.allows(0x1B1C, 0x1234) && !vendor.allows(0x0B05, 0x1234)));
    const Pick chosen{uint16_t{0x1B1C}, {0x1B80}};
    CHECK((chosen.allows(0x1B1C, 0x1B80) && !chosen.allows(0x1B1C, 0x1B81)));
}

TEST_CASE("dpi_range_values") {
    const DpiRange r = dpi_range::Steps{200, 400, 100};
    CHECK((r.values() == std::vector<uint32_t>{200, 300, 400}));
}

TEST_CASE("voltage_curve") {
    CHECK_EQ(percent_from_mv(4200), 100);
    CHECK_EQ(percent_from_mv(3750), 40);
    CHECK_EQ(percent_from_mv(3400), 0);
}
#endif
