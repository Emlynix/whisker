// Windows virtual keys -> HID keyboard usages (what the mouse firmware
// sends) and short display names. Pure tables, no I/O.
#include "keys.hpp"

#include <array>

#include "util.hpp"

namespace keys {

namespace {

struct Entry {
    uint16_t vk;
    uint8_t hid;
    std::string_view name;
};

// `(vk, hid usage, name)`. Letters and digits are generated below.
constexpr Entry TABLE[] = {
    {0x0D, 0x28, "Enter"},
    {0x1B, 0x29, "Esc"},
    {0x08, 0x2A, "Backspace"},
    {0x09, 0x2B, "Tab"},
    {0x20, 0x2C, "Space"},
    {0xBD, 0x2D, "-"},
    {0xBB, 0x2E, "="},
    {0xDB, 0x2F, "["},
    {0xDD, 0x30, "]"},
    {0xDC, 0x31, "\\"},
    {0xBA, 0x33, ";"},
    {0xDE, 0x34, "'"},
    {0xC0, 0x35, "`"},
    {0xBC, 0x36, ","},
    {0xBE, 0x37, "."},
    {0xBF, 0x38, "/"},
    {0x14, 0x39, "Caps Lock"},
    {0x2C, 0x46, "Print Screen"},
    {0x91, 0x47, "Scroll Lock"},
    {0x13, 0x48, "Pause"},
    {0x2D, 0x49, "Insert"},
    {0x24, 0x4A, "Home"},
    {0x21, 0x4B, "Page Up"},
    {0x2E, 0x4C, "Delete"},
    {0x23, 0x4D, "End"},
    {0x22, 0x4E, "Page Down"},
    {0x27, 0x4F, "→"},
    {0x25, 0x50, "←"},
    {0x28, 0x51, "↓"},
    {0x26, 0x52, "↑"},
    {0x90, 0x53, "Num Lock"},
    {0x6F, 0x54, "Num /"},
    {0x6A, 0x55, "Num *"},
    {0x6D, 0x56, "Num -"},
    {0x6B, 0x57, "Num +"},
    {0x6E, 0x63, "Num ."},
    {0x5D, 0x65, "Menu"},
};

constexpr uint16_t VK_A = 0x41;
constexpr uint16_t VK_0 = 0x30;
constexpr uint16_t VK_NUMPAD0 = 0x60;
constexpr uint16_t VK_F1 = 0x70;
constexpr uint8_t HID_A = 0x04;
constexpr uint8_t HID_1 = 0x1E;
constexpr uint8_t HID_0 = 0x27;
constexpr uint8_t HID_NUM1 = 0x59;
constexpr uint8_t HID_NUM0 = 0x62;
constexpr uint8_t HID_F1 = 0x3A;
constexpr uint8_t HID_F13 = 0x68;

// `lo..=hi`.
constexpr bool in(unsigned v, unsigned lo, unsigned hi) {
    return v >= lo && v <= hi;
}

} // namespace

// HID usage for a virtual key, `None` for modifiers and unsupported keys.
std::optional<uint8_t> hid_of(uint16_t vk) {
    if (in(vk, 0x41, 0x5A)) {
        return static_cast<uint8_t>(HID_A + (vk - VK_A));
    }
    if (in(vk, 0x31, 0x39)) {
        return static_cast<uint8_t>(HID_1 + (vk - 0x31));
    }
    if (vk == VK_0) {
        return HID_0;
    }
    if (in(vk, 0x61, 0x69)) {
        return static_cast<uint8_t>(HID_NUM1 + (vk - 0x61));
    }
    if (vk == VK_NUMPAD0) {
        return HID_NUM0;
    }
    if (in(vk, 0x70, 0x7B)) {
        return static_cast<uint8_t>(HID_F1 + (vk - VK_F1));
    }
    if (in(vk, 0x7C, 0x87)) {
        return static_cast<uint8_t>(HID_F13 + (vk - 0x7C));
    }
    for (const Entry& e : TABLE) {
        if (e.vk == vk) {
            return e.hid;
        }
    }
    return std::nullopt;
}

// Short name of a HID usage, e.g. `0x04` -> "A", `0x3A` -> "F1".
std::string name_of(uint8_t usage) {
    if (in(usage, 0x04, 0x1D)) {
        return std::string(1, static_cast<char>('A' + usage - HID_A));
    }
    if (in(usage, 0x1E, 0x26)) {
        return std::string(1, static_cast<char>('1' + usage - HID_1));
    }
    if (usage == HID_0) {
        return "0";
    }
    if (in(usage, 0x59, 0x61)) {
        return util::format("Num %d", usage - HID_NUM1 + 1);
    }
    if (usage == HID_NUM0) {
        return "Num 0";
    }
    if (in(usage, 0x3A, 0x45)) {
        return util::format("F%d", usage - HID_F1 + 1);
    }
    if (in(usage, 0x68, 0x73)) {
        return util::format("F%d", usage - HID_F13 + 13);
    }
    for (const Entry& e : TABLE) {
        if (e.hid == usage) {
            return std::string(e.name);
        }
    }
    return util::format("#%02X", usage);
}

// Modifier keys as macro modifier bits (HID usages E0..E7).
// `extended` distinguishes right Ctrl/Alt; right Shift has its own vk.
std::optional<uint8_t> macro_mod_of(uint16_t vk, bool extended) {
    switch (vk) {
    case 0x10:
    case 0xA0:
        return uint8_t{0x02};
    case 0xA1:
        return uint8_t{0x20};
    case 0x11:
    case 0xA2:
        return static_cast<uint8_t>(extended ? 0x10 : 0x01);
    case 0xA3:
        return uint8_t{0x10};
    case 0x12:
    case 0xA4:
        return static_cast<uint8_t>(extended ? 0x40 : 0x04);
    case 0xA5:
        return uint8_t{0x40};
    case 0x5B:
        return uint8_t{0x08};
    case 0x5C:
        return uint8_t{0x80};
    default:
        return std::nullopt;
    }
}

// Name of macro modifier bits, e.g. `0x01` -> "Ctrl".
std::string_view mod_name(uint8_t bits) {
    switch (bits) {
    case 0x01:
    case 0x10:
        return "Ctrl";
    case 0x02:
    case 0x20:
        return "Shift";
    case 0x04:
        return "Alt";
    case 0x40:
        return "AltGr";
    default:
        return "Win";
    }
}

} // namespace keys

#ifdef WHISKER_TESTS
#include "test.hpp"

using namespace keys;

TEST_CASE("letters_digits_function_keys") {
    CHECK_EQ(hid_of(0x41), std::optional<uint8_t>(uint8_t{0x04}));
    CHECK_EQ(hid_of(0x5A), std::optional<uint8_t>(uint8_t{0x1D}));
    CHECK_EQ(hid_of(0x31), std::optional<uint8_t>(uint8_t{0x1E}));
    CHECK_EQ(hid_of(0x30), std::optional<uint8_t>(uint8_t{0x27}));
    CHECK_EQ(hid_of(0x70), std::optional<uint8_t>(uint8_t{0x3A}));
    CHECK_EQ(hid_of(0x7B), std::optional<uint8_t>(uint8_t{0x45}));
    CHECK_EQ(hid_of(0x60), std::optional<uint8_t>(uint8_t{0x62}));
    CHECK_EQ(hid_of(0x10), std::optional<uint8_t>());
}

TEST_CASE("names_roundtrip") {
    for (uint16_t vk = 0x08; vk <= 0xDE; vk++) {
        const auto h = hid_of(vk);
        if (!h) {
            continue;
        }
        CHECK(!name_of(*h).starts_with('#'));
    }
    CHECK_EQ(name_of(0x04), "A");
    CHECK_EQ(name_of(0x45), "F12");
}

TEST_CASE("modifiers") {
    CHECK_EQ(macro_mod_of(0x11, false), std::optional<uint8_t>(uint8_t{0x01}));
    CHECK_EQ(macro_mod_of(0x11, true), std::optional<uint8_t>(uint8_t{0x10}));
    CHECK_EQ(hid_of(0x11), std::optional<uint8_t>());
}
#endif
