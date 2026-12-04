// Report descriptor parser (HID 1.11, 6.2.2): the top-level collections
// of a device and the byte length of their reports, as Windows reports
// them per collection (`HIDP_CAPS`): longest report of a kind plus one
// byte for the report id (also when unnumbered), 0 when there is none.
// hidraw gives one descriptor per device; drivers pick collections by
// usage and these lengths, as on Windows. Pure, no I/O.
//
//   05 01  09 02  A1 01  85 02 … 81 02 … C0    page 1, usage 2, Application
//   ^page  ^usage ^coll. ^id     ^input  ^end   -> Collection { 0x01, 0x02, … }
#include <algorithm>
#include <tuple>

#include "platform/linux/internal.hpp"

namespace platform::descriptor {

namespace {

// Item types in bits 2..3 of the prefix.
constexpr uint8_t TYPE_MAIN = 0;
constexpr uint8_t TYPE_GLOBAL = 1;
constexpr uint8_t TYPE_LOCAL = 2;
// Main item tags.
constexpr uint8_t TAG_INPUT = 0x8;
constexpr uint8_t TAG_OUTPUT = 0x9;
constexpr uint8_t TAG_FEATURE = 0xB;
constexpr uint8_t TAG_COLLECTION = 0xA;
constexpr uint8_t TAG_END_COLLECTION = 0xC;
// Global item tags.
constexpr uint8_t TAG_USAGE_PAGE = 0x0;
constexpr uint8_t TAG_REPORT_SIZE = 0x7;
constexpr uint8_t TAG_REPORT_ID = 0x8;
constexpr uint8_t TAG_REPORT_COUNT = 0x9;
constexpr uint8_t TAG_PUSH = 0xA;
constexpr uint8_t TAG_POP = 0xB;
// Local item tag.
constexpr uint8_t TAG_USAGE = 0x0;
constexpr uint8_t LONG_ITEM = 0xFE;
// Room for the report id byte in each length.
constexpr size_t ID_BYTE = 1;
// Push/pop depth kept; deeper pushes are ignored (bad descriptor).
constexpr size_t STACK_MAX = 16;

struct Globals {
    uint16_t page = 0;
    uint32_t size = 0;
    uint32_t count = 0;
    uint8_t id = 0;
};

enum class Kind {
    Input,
    Output,
    Feature,
};

// Bits per `(kind, report id)` of one collection.
struct Bits {
    std::vector<std::tuple<Kind, uint8_t, uint32_t>> _0;

    void add(Kind kind, uint8_t id, uint32_t bits) {
        for (auto& [k, i, n] : _0) {
            if (k == kind && i == id) {
                n = util::saturating_add(n, bits);
                return;
            }
        }
        _0.emplace_back(kind, id, bits);
    }

    // Longest report of `kind` in bytes plus the id byte; 0 when none.
    size_t len(Kind kind) const {
        std::optional<uint32_t> max;
        for (const auto& [k, i, n] : _0) {
            if (k == kind) {
                max = std::max(max.value_or(0), n);
            }
        }
        if (!max) {
            return 0;
        }
        return (static_cast<size_t>(*max) + 7) / 8 + ID_BYTE;
    }
};

// Little-endian unsigned item data.
uint32_t value(std::span<const uint8_t> data) {
    uint32_t v = 0;
    for (size_t i = data.size(); i > 0; i--) {
        v = (v << 8) | data[i - 1];
    }
    return v;
}

} // namespace

std::vector<Collection> collections(std::span<const uint8_t> desc) {
    std::vector<std::pair<Collection, Bits>> tops;
    Globals g;
    std::vector<Globals> stack;
    std::vector<std::pair<std::optional<uint16_t>, uint16_t>> usages;
    size_t depth = 0;
    size_t at = 0;

    while (at < desc.size()) {
        const uint8_t prefix = desc[at];

        // Long item: prefix, data size, tag, data. Carries nothing we use.
        if (prefix == LONG_ITEM) {
            if (at + 1 >= desc.size()) {
                break;
            }
            at += 3 + desc[at + 1];
            continue;
        }
        const size_t len = (prefix & 0x03) == 3 ? 4 : prefix & 0x03;
        if (at + 1 + len > desc.size()) {
            break;
        }
        const std::span<const uint8_t> data = desc.subspan(at + 1, len);
        at += 1 + len;
        const uint8_t kind = (prefix >> 2) & 0x03;
        const uint8_t tag = prefix >> 4;
        const uint32_t v = value(data);

        if (kind == TYPE_GLOBAL && tag == TAG_USAGE_PAGE) {
            g.page = static_cast<uint16_t>(v);
        } else if (kind == TYPE_GLOBAL && tag == TAG_REPORT_SIZE) {
            g.size = v;
        } else if (kind == TYPE_GLOBAL && tag == TAG_REPORT_COUNT) {
            g.count = v;
        } else if (kind == TYPE_GLOBAL && tag == TAG_REPORT_ID) {
            g.id = static_cast<uint8_t>(v);
        } else if (kind == TYPE_GLOBAL && tag == TAG_PUSH && stack.size() < STACK_MAX) {
            stack.push_back(g);
        } else if (kind == TYPE_GLOBAL && tag == TAG_POP) {
            if (!stack.empty()) {
                g = stack.back();
                stack.pop_back();
            }
        } else if (kind == TYPE_LOCAL && tag == TAG_USAGE && len == 4) {
            // A 4-byte usage carries its own page in the high half.
            usages.emplace_back(static_cast<uint16_t>(v >> 16), static_cast<uint16_t>(v));
        } else if (kind == TYPE_LOCAL && tag == TAG_USAGE) {
            usages.emplace_back(std::nullopt, static_cast<uint16_t>(v));
        } else if (kind == TYPE_MAIN && tag == TAG_COLLECTION) {
            if (depth == 0) {
                uint16_t page = g.page;
                uint16_t usage = 0;
                if (!usages.empty()) {
                    page = usages.front().first.value_or(g.page);
                    usage = usages.front().second;
                }
                tops.emplace_back(Collection{.usage_page = page, .usage = usage}, Bits{});
            }
            depth += 1;
        } else if (kind == TYPE_MAIN && tag == TAG_END_COLLECTION) {
            depth = util::saturating_sub(depth, size_t{1});
        } else if (kind == TYPE_MAIN && (tag == TAG_INPUT || tag == TAG_OUTPUT || tag == TAG_FEATURE)) {
            const Kind report = tag == TAG_INPUT ? Kind::Input : tag == TAG_OUTPUT ? Kind::Output : Kind::Feature;
            if (!tops.empty()) {
                const uint32_t bits = util::checked_mul(g.size, g.count).value_or(std::numeric_limits<uint32_t>::max());
                tops.back().second.add(report, g.id, bits);
            }
        }
        // Local items apply to the next main item only.
        if (kind == TYPE_MAIN) {
            usages.clear();
        }
    }

    std::vector<Collection> out;
    for (auto& [c, bits] : tops) {
        c.input_len = bits.len(Kind::Input);
        c.output_len = bits.len(Kind::Output);
        c.feature_len = bits.len(Kind::Feature);
        out.push_back(c);
    }
    return out;
}

} // namespace platform::descriptor

#ifdef WHISKER_TESTS
#include <array>

#include "test.hpp"

using namespace platform::descriptor;

namespace {

// Mouse (id 2: 5 buttons + 3 pad bits, X/Y 16 bit) plus a vendor
// collection (id 5, 32-byte feature) with a long item in between;
// the same bytes as the `hid_link` test.
constexpr std::array<uint8_t, 76> MOUSE_DESC = {
    0x05, 0x01, 0x09, 0x02, 0xA1, 0x01, 0x85, 0x02, 0x09, 0x01, 0xA1, 0x00, 0x05, 0x09, 0x19, 0x01, 0x29, 0x05, 0x15, 0x00,
    0x25, 0x01, 0x95, 0x05, 0x75, 0x01, 0x81, 0x02, 0x95, 0x01, 0x75, 0x03, 0x81, 0x01, 0x05, 0x01, 0x09, 0x30, 0x09, 0x31,
    0x16, 0x01, 0x80, 0x26, 0xFF, 0x7F, 0x75, 0x10, 0x95, 0x02, 0x81, 0x06, 0xC0, 0xC0, 0x06, 0x00, 0xFF, 0x09, 0x01, 0xA1,
    0x01, 0xFE, 0x01, 0x10, 0x85, 0x85, 0x05, 0x95, 0x20, 0x75, 0x08, 0x09, 0x02, 0xB1, 0x02, 0xC0,
};

} // namespace

TEST_CASE("mouse_and_vendor_collections") {
    const auto c = collections(MOUSE_DESC);
    CHECK_EQ(c.size(), size_t{2});
    // 8 button bits + 32 motion bits = 5 bytes, + id byte.
    CHECK(c[0] == (Collection{.usage_page = 0x01, .usage = 0x02, .input_len = 6, .output_len = 0, .feature_len = 0}));
    // 32-byte feature + id byte: the Lionel config collection's 33.
    CHECK(c[1] == (Collection{.usage_page = 0xFF00, .usage = 0x01, .input_len = 0, .output_len = 0, .feature_len = 33}));
}

TEST_CASE("unnumbered_report_still_counts_the_id_byte") {
    // Usage page 1, usage 2, Application; 8 x 8-bit input.
    const std::array<uint8_t, 13> d = {0x05, 0x01, 0x09, 0x02, 0xA1, 0x01, 0x75, 0x08, 0x95, 0x08, 0x81, 0x02, 0xC0};
    CHECK_EQ(collections(d)[0].input_len, size_t{9});
}

TEST_CASE("extended_usage_carries_its_page") {
    // Usage 0xFF00:0001 as one 4-byte item.
    const std::array<uint8_t, 8> d = {0x0B, 0x01, 0x00, 0x00, 0xFF, 0xA1, 0x01, 0xC0};
    const Collection c = collections(d)[0];
    CHECK((std::pair(c.usage_page, c.usage) == std::pair<uint16_t, uint16_t>(0xFF00, 0x01)));
}

TEST_CASE("garbage_never_panics") {
    const std::array<uint8_t, 1> a = {0xA1};
    const std::array<uint8_t, 2> b = {0xFE, 0xFF};
    CHECK(collections(a).empty());
    CHECK(collections(b).empty());
    std::vector<uint8_t> noise;
    for (uint32_t i = 0; i < 4096; i++) {
        noise.push_back(static_cast<uint8_t>((i * 2'654'435'761u) >> 13));
    }
    for (size_t n = 0; n < noise.size(); n++) {
        collections(std::span<const uint8_t>(noise).subspan(n));
    }
}

#endif
