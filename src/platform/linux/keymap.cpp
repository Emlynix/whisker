// Linux evdev key codes (`KEY_*`, layout independent positions) to the
// Windows virtual keys the core speaks (`shell::KeyEvent::vk`). GDK's
// hardware keycode is the evdev code plus `XKB_OFFSET` on X11 and
// Wayland alike. Pure tables, no I/O.
#include <array>

#include "platform/linux/internal.hpp"

namespace platform::keymap {

namespace {

// X keycodes start 8 above evdev codes.
constexpr uint16_t XKB_OFFSET = 8;

// `(evdev code, vk, extended)`.
struct Key {
    uint16_t code;
    uint16_t vk;
    bool extended;
};

constexpr std::array<Key, 117> TABLE = {
    // Letters.
    Key{30, 0x41, false}, // A
    Key{48, 0x42, false}, // B
    Key{46, 0x43, false}, // C
    Key{32, 0x44, false}, // D
    Key{18, 0x45, false}, // E
    Key{33, 0x46, false}, // F
    Key{34, 0x47, false}, // G
    Key{35, 0x48, false}, // H
    Key{23, 0x49, false}, // I
    Key{36, 0x4A, false}, // J
    Key{37, 0x4B, false}, // K
    Key{38, 0x4C, false}, // L
    Key{50, 0x4D, false}, // M
    Key{49, 0x4E, false}, // N
    Key{24, 0x4F, false}, // O
    Key{25, 0x50, false}, // P
    Key{16, 0x51, false}, // Q
    Key{19, 0x52, false}, // R
    Key{31, 0x53, false}, // S
    Key{20, 0x54, false}, // T
    Key{22, 0x55, false}, // U
    Key{47, 0x56, false}, // V
    Key{17, 0x57, false}, // W
    Key{45, 0x58, false}, // X
    Key{21, 0x59, false}, // Y
    Key{44, 0x5A, false}, // Z
    // Digit row: KEY_1..KEY_9 are 2..10, KEY_0 is 11.
    Key{11, 0x30, false},
    Key{2, 0x31, false},
    Key{3, 0x32, false},
    Key{4, 0x33, false},
    Key{5, 0x34, false},
    Key{6, 0x35, false},
    Key{7, 0x36, false},
    Key{8, 0x37, false},
    Key{9, 0x38, false},
    Key{10, 0x39, false},
    // Punctuation.
    Key{12, 0xBD, false}, // -
    Key{13, 0xBB, false}, // =
    Key{26, 0xDB, false}, // [
    Key{27, 0xDD, false}, // ]
    Key{43, 0xDC, false}, // backslash
    Key{39, 0xBA, false}, // ;
    Key{40, 0xDE, false}, // '
    Key{41, 0xC0, false}, // `
    Key{51, 0xBC, false}, // ,
    Key{52, 0xBE, false}, // .
    Key{53, 0xBF, false}, // /
    Key{86, 0xE2, false}, // 102nd key (ISO <>)
    // Editing and navigation.
    Key{28, 0x0D, false},  // Enter
    Key{96, 0x0D, true},   // Keypad Enter
    Key{1, 0x1B, false},   // Escape
    Key{14, 0x08, false},  // Backspace
    Key{15, 0x09, false},  // Tab
    Key{57, 0x20, false},  // Space
    Key{58, 0x14, false},  // Caps Lock
    Key{110, 0x2D, true},  // Insert
    Key{102, 0x24, true},  // Home
    Key{104, 0x21, true},  // Page Up
    Key{111, 0x2E, true},  // Delete
    Key{107, 0x23, true},  // End
    Key{109, 0x22, true},  // Page Down
    Key{105, 0x25, true},  // ←
    Key{106, 0x27, true},  // →
    Key{108, 0x28, true},  // ↓
    Key{103, 0x26, true},  // ↑
    Key{99, 0x2C, true},   // Print Screen (SysRq)
    Key{70, 0x91, false},  // Scroll Lock
    Key{119, 0x13, false}, // Pause
    Key{127, 0x5D, true},  // Menu (Compose)
    // Keypad.
    Key{82, 0x60, false},
    Key{79, 0x61, false},
    Key{80, 0x62, false},
    Key{81, 0x63, false},
    Key{75, 0x64, false},
    Key{76, 0x65, false},
    Key{77, 0x66, false},
    Key{71, 0x67, false},
    Key{72, 0x68, false},
    Key{73, 0x69, false},
    Key{55, 0x6A, false}, // *
    Key{78, 0x6B, false}, // +
    Key{74, 0x6D, false}, // -
    Key{83, 0x6E, false}, // .
    Key{98, 0x6F, true},  // /
    Key{69, 0x90, true},  // Num Lock
    // Function keys: F1..F10 are 59..68, F11/F12 87/88, F13..F24 183..194.
    Key{59, 0x70, false},
    Key{60, 0x71, false},
    Key{61, 0x72, false},
    Key{62, 0x73, false},
    Key{63, 0x74, false},
    Key{64, 0x75, false},
    Key{65, 0x76, false},
    Key{66, 0x77, false},
    Key{67, 0x78, false},
    Key{68, 0x79, false},
    Key{87, 0x7A, false},
    Key{88, 0x7B, false},
    Key{183, 0x7C, false},
    Key{184, 0x7D, false},
    Key{185, 0x7E, false},
    Key{186, 0x7F, false},
    Key{187, 0x80, false},
    Key{188, 0x81, false},
    Key{189, 0x82, false},
    Key{190, 0x83, false},
    Key{191, 0x84, false},
    Key{192, 0x85, false},
    Key{193, 0x86, false},
    Key{194, 0x87, false},
    // Modifiers (left/right kept apart).
    Key{42, 0xA0, false},  // Left Shift
    Key{54, 0xA1, false},  // Right Shift
    Key{29, 0x11, false},  // Left Control
    Key{97, 0x11, true},   // Right Control
    Key{56, 0x12, false},  // Left Alt
    Key{100, 0x12, true},  // Right Alt (AltGr)
    Key{125, 0x5B, false}, // Left Super = Win
    Key{126, 0x5C, false}, // Right Super
};

} // namespace

std::optional<std::pair<uint16_t, bool>> vk_of(uint16_t keycode) {
    if (keycode < XKB_OFFSET) {
        return std::nullopt;
    }
    const uint16_t code = static_cast<uint16_t>(keycode - XKB_OFFSET);
    for (const Key& k : TABLE) {
        if (k.code == code) {
            return std::pair(k.vk, k.extended);
        }
    }
    return std::nullopt;
}

} // namespace platform::keymap

#ifdef WHISKER_TESTS
#include "test.hpp"

using namespace platform::keymap;

TEST_CASE("codes_are_unique") {
    for (size_t i = 0; i < TABLE.size(); i++) {
        for (size_t j = i + 1; j < TABLE.size(); j++) {
            CHECK(TABLE[j].code != TABLE[i].code);
        }
    }
}

TEST_CASE("x_keycodes_map") {
    // X keycode 38 = evdev 30 = A; 108 = Right Alt.
    CHECK((vk_of(38) == std::optional(std::pair<uint16_t, bool>(0x41, false))));
    CHECK((vk_of(108) == std::optional(std::pair<uint16_t, bool>(0x12, true))));
    CHECK(vk_of(3) == std::nullopt);
}

#endif
