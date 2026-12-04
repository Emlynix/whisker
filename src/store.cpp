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
//   buttons=100100,…          the active profile's layout (and `macroN=`)
//   profile=1                 index of the active profile
//   profile0.name=Desktop     every profile: name, its mouse, buttons, macros
//   profile0.device=whiteshark/lionel
//   profile0.current=1        the one the user chose among its mouse's profiles
//   profile0.app=game.exe     works while this app is in focus (`auto_profiles=1`)
//   profile0.buttons=100100,…
//   profile0.macro2=…
//   known_mice=046D:C52B|logitech/m705,…    mice the user has chosen
//
// `buttons` and `macros` of `AppConfig` are the working copy of the active
// profile; `profiles[profile]` takes them over when the config is written
// or another profile is activated.
//
// A profile belongs to the mouse model it was made for: mice differ in
// the number and place of their buttons. Each mouse has its own active
// profile. An exported file holds profiles in the same lines under the
// head line `whisker-profiles=1`.
#include "store.hpp"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <system_error>
#include <tuple>

#include "devices.hpp"
#include "edition.hpp"
#include "platform/platform.hpp"
#include "util.hpp"
#include "whisker.hpp"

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

using Buttons = std::array<Action, BUTTON_COUNT>;
using Macros = std::vector<std::vector<MacroEvent>>;

namespace {

constexpr std::string_view APP_DIR = APP_NAME;
// Folder of the app's former name, moved once on start.
constexpr std::string_view OLD_APP_DIR = "Lionel";
constexpr std::string_view CONFIG_FILE = "config.txt";
constexpr std::string_view VENDOR_DIR = "GamingMouseData20230920C\\config";

// Profiles a file may hold: above `PROFILE_TOTAL`, since a mouse chosen
// for the first time always gets a profile of its own.
constexpr size_t PROFILE_STORED = 256;
// First line of an exported file.
constexpr std::string_view EXPORT_HEAD = "whisker-profiles=1";
// The most an imported file is read; a full export is a few kilobytes.
constexpr uint64_t IMPORT_MAX_BYTES = 256 * 1024;
// Characters of a model id, e.g. "whiteshark/lionel".
constexpr size_t DEVICE_ID_MAX = 64;
// Mice remembered for the automatic switch.
constexpr size_t KNOWN_MAX = 16;
// Characters of a program's file name.
constexpr size_t APP_NAME_MAX = 64;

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

// Rust `char::is_control` (general category Cc).
constexpr bool is_control(char32_t c) {
    return c < 0x20 || (c >= 0x7F && c <= 0x9F);
}

// Rust `char::is_whitespace` (Unicode White_Space).
constexpr bool is_whitespace(char32_t c) {
    return (c >= 0x09 && c <= 0x0D) || c == 0x20 || c == 0x85 || c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) ||
           c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000;
}

// Rust `char::is_alphanumeric` above ASCII: Alphabetic or Numeric code
// points, generated with rustc 1.100 (Unicode 17).
struct Range {
    char32_t lo;
    char32_t hi;
};
constexpr Range ALNUM[] = {
    {0xAA, 0xAA}, {0xB2, 0xB3}, {0xB5, 0xB5}, {0xB9, 0xBA}, {0xBC, 0xBE}, {0xC0, 0xD6}, {0xD8, 0xF6}, {0xF8, 0x2C1}, {0x2C6, 0x2D1},
    {0x2E0, 0x2E4}, {0x2EC, 0x2EC}, {0x2EE, 0x2EE}, {0x345, 0x345}, {0x363, 0x374}, {0x376, 0x377}, {0x37A, 0x37D}, {0x37F, 0x37F},
    {0x386, 0x386}, {0x388, 0x38A}, {0x38C, 0x38C}, {0x38E, 0x3A1}, {0x3A3, 0x3F5}, {0x3F7, 0x481}, {0x48A, 0x52F}, {0x531, 0x556},
    {0x558, 0x559}, {0x560, 0x588}, {0x58B, 0x58C}, {0x5B0, 0x5BD}, {0x5BF, 0x5BF}, {0x5C1, 0x5C2}, {0x5C4, 0x5C5}, {0x5C7, 0x5C9},
    {0x5D0, 0x5EA}, {0x5EF, 0x5F2}, {0x610, 0x61A}, {0x620, 0x657}, {0x659, 0x669}, {0x66E, 0x6D3}, {0x6D5, 0x6DC}, {0x6E1, 0x6E8},
    {0x6ED, 0x6FC}, {0x6FF, 0x6FF}, {0x710, 0x73F}, {0x74D, 0x7B1}, {0x7C0, 0x7EA}, {0x7F4, 0x7F5}, {0x7FA, 0x7FA}, {0x800, 0x817},
    {0x81A, 0x82C}, {0x840, 0x858}, {0x860, 0x86A}, {0x870, 0x887}, {0x889, 0x88F}, {0x897, 0x897}, {0x8A0, 0x8C9}, {0x8D4, 0x8DF},
    {0x8E3, 0x8E9}, {0x8F0, 0x93B}, {0x93D, 0x94C}, {0x94E, 0x950}, {0x955, 0x963}, {0x966, 0x96F}, {0x971, 0x983}, {0x985, 0x98C},
    {0x98F, 0x990}, {0x993, 0x9A8}, {0x9AA, 0x9B0}, {0x9B2, 0x9B2}, {0x9B6, 0x9B9}, {0x9BD, 0x9C4}, {0x9C7, 0x9C8}, {0x9CB, 0x9CC},
    {0x9CE, 0x9CE}, {0x9D7, 0x9D7}, {0x9DC, 0x9DD}, {0x9DF, 0x9E3}, {0x9E6, 0x9F1}, {0x9F4, 0x9F9}, {0x9FC, 0x9FC}, {0xA01, 0xA03},
    {0xA05, 0xA0A}, {0xA0F, 0xA10}, {0xA13, 0xA28}, {0xA2A, 0xA30}, {0xA32, 0xA33}, {0xA35, 0xA36}, {0xA38, 0xA39}, {0xA3E, 0xA42},
    {0xA47, 0xA48}, {0xA4B, 0xA4C}, {0xA51, 0xA51}, {0xA59, 0xA5C}, {0xA5E, 0xA5E}, {0xA66, 0xA75}, {0xA81, 0xA83}, {0xA85, 0xA8D},
    {0xA8F, 0xA91}, {0xA93, 0xAA8}, {0xAAA, 0xAB0}, {0xAB2, 0xAB3}, {0xAB5, 0xAB9}, {0xABD, 0xAC5}, {0xAC7, 0xAC9}, {0xACB, 0xACC},
    {0xAD0, 0xAD0}, {0xAE0, 0xAE3}, {0xAE6, 0xAEF}, {0xAF9, 0xAFC}, {0xB01, 0xB03}, {0xB05, 0xB0C}, {0xB0F, 0xB10}, {0xB13, 0xB28},
    {0xB2A, 0xB30}, {0xB32, 0xB33}, {0xB35, 0xB39}, {0xB3D, 0xB44}, {0xB47, 0xB48}, {0xB4B, 0xB4C}, {0xB56, 0xB57}, {0xB5C, 0xB5D},
    {0xB5F, 0xB63}, {0xB66, 0xB6F}, {0xB71, 0xB77}, {0xB82, 0xB83}, {0xB85, 0xB8A}, {0xB8E, 0xB90}, {0xB92, 0xB95}, {0xB99, 0xB9A},
    {0xB9C, 0xB9C}, {0xB9E, 0xB9F}, {0xBA3, 0xBA4}, {0xBA8, 0xBAA}, {0xBAE, 0xBB9}, {0xBBE, 0xBC2}, {0xBC6, 0xBC8}, {0xBCA, 0xBCC},
    {0xBD0, 0xBD0}, {0xBD7, 0xBD7}, {0xBE6, 0xBF2}, {0xC00, 0xC0C}, {0xC0E, 0xC10}, {0xC12, 0xC28}, {0xC2A, 0xC39}, {0xC3D, 0xC44},
    {0xC46, 0xC48}, {0xC4A, 0xC4C}, {0xC55, 0xC56}, {0xC58, 0xC5A}, {0xC5C, 0xC5D}, {0xC60, 0xC63}, {0xC66, 0xC6F}, {0xC78, 0xC7E},
    {0xC80, 0xC83}, {0xC85, 0xC8C}, {0xC8E, 0xC90}, {0xC92, 0xCA8}, {0xCAA, 0xCB3}, {0xCB5, 0xCB9}, {0xCBD, 0xCC4}, {0xCC6, 0xCC8},
    {0xCCA, 0xCCC}, {0xCD5, 0xCD6}, {0xCDC, 0xCDE}, {0xCE0, 0xCE3}, {0xCE6, 0xCEF}, {0xCF1, 0xCF3}, {0xD00, 0xD0C}, {0xD0E, 0xD10},
    {0xD12, 0xD3A}, {0xD3D, 0xD44}, {0xD46, 0xD48}, {0xD4A, 0xD4C}, {0xD4E, 0xD4E}, {0xD54, 0xD63}, {0xD66, 0xD78}, {0xD7A, 0xD7F},
    {0xD81, 0xD83}, {0xD85, 0xD96}, {0xD9A, 0xDB1}, {0xDB3, 0xDBB}, {0xDBD, 0xDBD}, {0xDC0, 0xDC6}, {0xDCF, 0xDD4}, {0xDD6, 0xDD6},
    {0xDD8, 0xDDF}, {0xDE6, 0xDEF}, {0xDF2, 0xDF3}, {0xE01, 0xE3A}, {0xE40, 0xE46}, {0xE4D, 0xE4D}, {0xE50, 0xE59}, {0xE81, 0xE82},
    {0xE84, 0xE84}, {0xE86, 0xE8A}, {0xE8C, 0xEA3}, {0xEA5, 0xEA5}, {0xEA7, 0xEB9}, {0xEBB, 0xEBD}, {0xEC0, 0xEC4}, {0xEC6, 0xEC6},
    {0xECD, 0xECD}, {0xED0, 0xED9}, {0xEDC, 0xEDF}, {0xF00, 0xF00}, {0xF20, 0xF33}, {0xF40, 0xF47}, {0xF49, 0xF6C}, {0xF71, 0xF83},
    {0xF88, 0xF97}, {0xF99, 0xFBC}, {0x1000, 0x1036}, {0x1038, 0x1038}, {0x103B, 0x1049}, {0x1050, 0x109D}, {0x10A0, 0x10C5},
    {0x10C7, 0x10C7}, {0x10CD, 0x10CD}, {0x10D0, 0x10FA}, {0x10FC, 0x1248}, {0x124A, 0x124D}, {0x1250, 0x1256}, {0x1258, 0x1258},
    {0x125A, 0x125D}, {0x1260, 0x1288}, {0x128A, 0x128D}, {0x1290, 0x12B0}, {0x12B2, 0x12B5}, {0x12B8, 0x12BE}, {0x12C0, 0x12C0},
    {0x12C2, 0x12C5}, {0x12C8, 0x12D6}, {0x12D8, 0x1310}, {0x1312, 0x1315}, {0x1318, 0x135A}, {0x1369, 0x137C}, {0x1380, 0x138F},
    {0x13A0, 0x13F5}, {0x13F8, 0x13FD}, {0x1401, 0x166C}, {0x166F, 0x167F}, {0x1681, 0x169A}, {0x16A0, 0x16EA}, {0x16EE, 0x16F8},
    {0x1700, 0x1713}, {0x171F, 0x1733}, {0x1740, 0x1753}, {0x1760, 0x176C}, {0x176E, 0x1770}, {0x1772, 0x1773}, {0x1780, 0x17B3},
    {0x17B6, 0x17C8}, {0x17D7, 0x17D7}, {0x17DC, 0x17DC}, {0x17E0, 0x17E9}, {0x17F0, 0x17F9}, {0x1810, 0x1819}, {0x1820, 0x1878},
    {0x1880, 0x18AA}, {0x18B0, 0x18F5}, {0x1900, 0x191E}, {0x1920, 0x192B}, {0x1930, 0x1938}, {0x1946, 0x196D}, {0x1970, 0x1974},
    {0x1980, 0x19AB}, {0x19B0, 0x19C9}, {0x19D0, 0x19DA}, {0x1A00, 0x1A1B}, {0x1A20, 0x1A5E}, {0x1A61, 0x1A74}, {0x1A80, 0x1A89},
    {0x1A90, 0x1A99}, {0x1AA7, 0x1AA7}, {0x1ABF, 0x1AC0}, {0x1ACC, 0x1ACE}, {0x1B00, 0x1B33}, {0x1B35, 0x1B43}, {0x1B45, 0x1B4C},
    {0x1B50, 0x1B59}, {0x1B80, 0x1BA9}, {0x1BAC, 0x1BE5}, {0x1BE7, 0x1BF1}, {0x1C00, 0x1C36}, {0x1C40, 0x1C49}, {0x1C4D, 0x1C7D},
    {0x1C80, 0x1C8A}, {0x1C90, 0x1CBA}, {0x1CBD, 0x1CBF}, {0x1CE9, 0x1CEC}, {0x1CEE, 0x1CF3}, {0x1CF5, 0x1CF6}, {0x1CFA, 0x1CFA},
    {0x1D00, 0x1DBF}, {0x1DD3, 0x1DF4}, {0x1E00, 0x1F15}, {0x1F18, 0x1F1D}, {0x1F20, 0x1F45}, {0x1F48, 0x1F4D}, {0x1F50, 0x1F57},
    {0x1F59, 0x1F59}, {0x1F5B, 0x1F5B}, {0x1F5D, 0x1F5D}, {0x1F5F, 0x1F7D}, {0x1F80, 0x1FB4}, {0x1FB6, 0x1FBC}, {0x1FBE, 0x1FBE},
    {0x1FC2, 0x1FC4}, {0x1FC6, 0x1FCC}, {0x1FD0, 0x1FD3}, {0x1FD6, 0x1FDB}, {0x1FE0, 0x1FEC}, {0x1FF2, 0x1FF4}, {0x1FF6, 0x1FFC},
    {0x2070, 0x2071}, {0x2074, 0x2079}, {0x207F, 0x2089}, {0x208F, 0x209F}, {0x2102, 0x2102}, {0x2107, 0x2107}, {0x210A, 0x2113},
    {0x2115, 0x2115}, {0x2119, 0x211D}, {0x2124, 0x2124}, {0x2126, 0x2126}, {0x2128, 0x2128}, {0x212A, 0x212D}, {0x212F, 0x2139},
    {0x213C, 0x213F}, {0x2145, 0x2149}, {0x214E, 0x214E}, {0x2150, 0x2189}, {0x2460, 0x249B}, {0x24B6, 0x24FF}, {0x2776, 0x2793},
    {0x2C00, 0x2CE4}, {0x2CEB, 0x2CEE}, {0x2CF2, 0x2CF3}, {0x2CFD, 0x2CFD}, {0x2D00, 0x2D25}, {0x2D27, 0x2D27}, {0x2D2D, 0x2D2D},
    {0x2D30, 0x2D67}, {0x2D6F, 0x2D6F}, {0x2D80, 0x2D96}, {0x2DA0, 0x2DA6}, {0x2DA8, 0x2DAE}, {0x2DB0, 0x2DB6}, {0x2DB8, 0x2DBE},
    {0x2DC0, 0x2DC6}, {0x2DC8, 0x2DCE}, {0x2DD0, 0x2DD6}, {0x2DD8, 0x2DDE}, {0x2DE0, 0x2DFF}, {0x2E2F, 0x2E2F}, {0x3005, 0x3007},
    {0x3021, 0x3029}, {0x3031, 0x3035}, {0x3038, 0x303C}, {0x3041, 0x3096}, {0x309D, 0x309F}, {0x30A1, 0x30FA}, {0x30FC, 0x30FF},
    {0x3105, 0x312F}, {0x3131, 0x318E}, {0x3192, 0x3195}, {0x31A0, 0x31BF}, {0x31F0, 0x31FF}, {0x3220, 0x3229}, {0x3248, 0x324F},
    {0x3251, 0x325F}, {0x3280, 0x3289}, {0x32B1, 0x32BF}, {0x3400, 0x4DBF}, {0x4E00, 0xA48C}, {0xA4D0, 0xA4FD}, {0xA500, 0xA60C},
    {0xA610, 0xA62B}, {0xA640, 0xA66E}, {0xA674, 0xA67B}, {0xA67F, 0xA6EF}, {0xA717, 0xA71F}, {0xA722, 0xA788}, {0xA78B, 0xA7DD},
    {0xA7E2, 0xA7E2}, {0xA7F1, 0xA805}, {0xA807, 0xA827}, {0xA830, 0xA835}, {0xA840, 0xA873}, {0xA880, 0xA8C3}, {0xA8C5, 0xA8C5},
    {0xA8D0, 0xA8D9}, {0xA8F2, 0xA8F7}, {0xA8FB, 0xA8FB}, {0xA8FD, 0xA92A}, {0xA930, 0xA952}, {0xA960, 0xA97C}, {0xA980, 0xA9B2},
    {0xA9B4, 0xA9BF}, {0xA9CF, 0xA9D9}, {0xA9E0, 0xA9FE}, {0xAA00, 0xAA36}, {0xAA40, 0xAA4D}, {0xAA50, 0xAA59}, {0xAA60, 0xAA76},
    {0xAA7A, 0xAABE}, {0xAAC0, 0xAAC0}, {0xAAC2, 0xAAC2}, {0xAADB, 0xAADD}, {0xAAE0, 0xAAEF}, {0xAAF2, 0xAAF5}, {0xAB01, 0xAB06},
    {0xAB09, 0xAB0E}, {0xAB11, 0xAB16}, {0xAB20, 0xAB26}, {0xAB28, 0xAB2E}, {0xAB30, 0xAB5A}, {0xAB5C, 0xAB69}, {0xAB6C, 0xAB6D},
    {0xAB70, 0xABEA}, {0xABF0, 0xABF9}, {0xAC00, 0xD7A3}, {0xD7B0, 0xD7C6}, {0xD7CB, 0xD7FB}, {0xF900, 0xFA6D}, {0xFA70, 0xFAD9},
    {0xFB00, 0xFB06}, {0xFB13, 0xFB17}, {0xFB1D, 0xFB28}, {0xFB2A, 0xFB36}, {0xFB38, 0xFB3C}, {0xFB3E, 0xFB3E}, {0xFB40, 0xFB41},
    {0xFB43, 0xFB44}, {0xFB46, 0xFBB1}, {0xFBD3, 0xFD3D}, {0xFD50, 0xFD8F}, {0xFD92, 0xFDC7}, {0xFDF0, 0xFDFB}, {0xFE70, 0xFE74},
    {0xFE76, 0xFEFC}, {0xFF10, 0xFF19}, {0xFF21, 0xFF3A}, {0xFF41, 0xFF5A}, {0xFF66, 0xFFBE}, {0xFFC2, 0xFFC7}, {0xFFCA, 0xFFCF},
    {0xFFD2, 0xFFD7}, {0xFFDA, 0xFFDC}, {0x10000, 0x1000B}, {0x1000D, 0x10026}, {0x10028, 0x1003A}, {0x1003C, 0x1003D}, {0x1003F, 0x1004D},
    {0x10050, 0x1005D}, {0x10080, 0x100FA}, {0x10107, 0x10133}, {0x10140, 0x10178}, {0x1018A, 0x1018B}, {0x10280, 0x1029C},
    {0x102A0, 0x102D0}, {0x102E1, 0x102FB}, {0x10300, 0x10323}, {0x1032D, 0x1034A}, {0x10350, 0x1037A}, {0x10380, 0x1039D},
    {0x103A0, 0x103C3}, {0x103C8, 0x103CF}, {0x103D1, 0x103D5}, {0x10400, 0x1049D}, {0x104A0, 0x104A9}, {0x104B0, 0x104D3},
    {0x104D8, 0x104FB}, {0x10500, 0x10527}, {0x10530, 0x10563}, {0x10570, 0x1057A}, {0x1057C, 0x1058A}, {0x1058C, 0x10592},
    {0x10594, 0x10595}, {0x10597, 0x105A1}, {0x105A3, 0x105B1}, {0x105B3, 0x105B9}, {0x105BB, 0x105BC}, {0x105C0, 0x105F3},
    {0x10600, 0x10736}, {0x10740, 0x10755}, {0x10760, 0x10767}, {0x10780, 0x10785}, {0x10787, 0x107B0}, {0x107B2, 0x107BF},
    {0x10800, 0x10805}, {0x10808, 0x10808}, {0x1080A, 0x10835}, {0x10837, 0x10838}, {0x1083C, 0x1083C}, {0x1083F, 0x10855},
    {0x10858, 0x10876}, {0x10879, 0x1089E}, {0x108A7, 0x108AF}, {0x108E0, 0x108F2}, {0x108F4, 0x108F5}, {0x108FB, 0x1091B},
    {0x10920, 0x10939}, {0x10940, 0x10959}, {0x10980, 0x109B7}, {0x109BC, 0x109CF}, {0x109D2, 0x10A03}, {0x10A05, 0x10A06},
    {0x10A0C, 0x10A13}, {0x10A15, 0x10A17}, {0x10A19, 0x10A35}, {0x10A40, 0x10A48}, {0x10A60, 0x10A7E}, {0x10A80, 0x10A9F},
    {0x10AC0, 0x10AC7}, {0x10AC9, 0x10AE4}, {0x10AEB, 0x10AEF}, {0x10B00, 0x10B35}, {0x10B40, 0x10B55}, {0x10B58, 0x10B72},
    {0x10B78, 0x10B91}, {0x10BA9, 0x10BAF}, {0x10C00, 0x10C48}, {0x10C80, 0x10CB2}, {0x10CC0, 0x10CF2}, {0x10CFA, 0x10D27},
    {0x10D30, 0x10D39}, {0x10D40, 0x10D65}, {0x10D69, 0x10D69}, {0x10D6F, 0x10D85}, {0x10E60, 0x10E7E}, {0x10E80, 0x10EA9},
    {0x10EAB, 0x10EAC}, {0x10EB0, 0x10EB1}, {0x10EC2, 0x10EC7}, {0x10ECB, 0x10ECD}, {0x10ED9, 0x10EEE}, {0x10EF3, 0x10EF3},
    {0x10EF5, 0x10EF5}, {0x10EF7, 0x10EF8}, {0x10EFA, 0x10EFC}, {0x10F00, 0x10F27}, {0x10F30, 0x10F45}, {0x10F51, 0x10F54},
    {0x10F70, 0x10F81}, {0x10FB0, 0x10FCB}, {0x10FE0, 0x10FF6}, {0x11000, 0x11045}, {0x11052, 0x1106F}, {0x11071, 0x11075},
    {0x11080, 0x110B8}, {0x110C2, 0x110C2}, {0x110D0, 0x110E8}, {0x110F0, 0x110F9}, {0x11100, 0x11132}, {0x11136, 0x1113F},
    {0x11144, 0x11147}, {0x11150, 0x11172}, {0x11176, 0x11176}, {0x11180, 0x111BF}, {0x111C1, 0x111C4}, {0x111CE, 0x111DA},
    {0x111DC, 0x111DC}, {0x111E1, 0x111F4}, {0x11200, 0x11211}, {0x11213, 0x11234}, {0x11237, 0x11237}, {0x1123E, 0x11241},
    {0x11280, 0x11286}, {0x11288, 0x11288}, {0x1128A, 0x1128D}, {0x1128F, 0x1129D}, {0x1129F, 0x112A8}, {0x112B0, 0x112E8},
    {0x112F0, 0x112F9}, {0x11300, 0x11303}, {0x11305, 0x1130C}, {0x1130F, 0x11310}, {0x11313, 0x11328}, {0x1132A, 0x11330},
    {0x11332, 0x11333}, {0x11335, 0x11339}, {0x1133D, 0x11344}, {0x11347, 0x11348}, {0x1134B, 0x1134C}, {0x11350, 0x11350},
    {0x11357, 0x11357}, {0x1135D, 0x11363}, {0x11380, 0x11389}, {0x1138B, 0x1138B}, {0x1138E, 0x1138E}, {0x11390, 0x113B5},
    {0x113B7, 0x113C0}, {0x113C2, 0x113C2}, {0x113C5, 0x113C5}, {0x113C7, 0x113CA}, {0x113CC, 0x113CD}, {0x113D1, 0x113D1},
    {0x113D3, 0x113D3}, {0x11400, 0x11441}, {0x11443, 0x11445}, {0x11447, 0x1144A}, {0x11450, 0x11459}, {0x1145F, 0x11461},
    {0x11480, 0x114C1}, {0x114C4, 0x114C5}, {0x114C7, 0x114C7}, {0x114D0, 0x114D9}, {0x11580, 0x115B5}, {0x115B8, 0x115BE},
    {0x115D8, 0x115DD}, {0x11600, 0x1163E}, {0x11640, 0x11640}, {0x11644, 0x11644}, {0x11650, 0x11659}, {0x11680, 0x116B5},
    {0x116B8, 0x116B8}, {0x116C0, 0x116C9}, {0x116D0, 0x116E3}, {0x11700, 0x1171A}, {0x1171D, 0x1172A}, {0x11730, 0x1173B},
    {0x11740, 0x11746}, {0x11800, 0x11838}, {0x118A0, 0x118F2}, {0x118FF, 0x11906}, {0x11909, 0x11909}, {0x1190C, 0x11913},
    {0x11915, 0x11916}, {0x11918, 0x11935}, {0x11937, 0x11938}, {0x1193B, 0x1193C}, {0x1193F, 0x11942}, {0x11950, 0x11959},
    {0x119A0, 0x119A7}, {0x119AA, 0x119D7}, {0x119DA, 0x119DF}, {0x119E1, 0x119E1}, {0x119E3, 0x119E4}, {0x11A00, 0x11A32},
    {0x11A35, 0x11A3E}, {0x11A50, 0x11A97}, {0x11A9D, 0x11A9D}, {0x11AB0, 0x11AF8}, {0x11B0A, 0x11B0A}, {0x11B60, 0x11B67},
    {0x11BC0, 0x11BE0}, {0x11BF0, 0x11BF9}, {0x11C00, 0x11C08}, {0x11C0A, 0x11C36}, {0x11C38, 0x11C3E}, {0x11C40, 0x11C40},
    {0x11C50, 0x11C6C}, {0x11C72, 0x11C8F}, {0x11C92, 0x11CA7}, {0x11CA9, 0x11CB6}, {0x11D00, 0x11D06}, {0x11D08, 0x11D09},
    {0x11D0B, 0x11D36}, {0x11D3A, 0x11D3A}, {0x11D3C, 0x11D3D}, {0x11D3F, 0x11D41}, {0x11D43, 0x11D43}, {0x11D46, 0x11D47},
    {0x11D50, 0x11D59}, {0x11D60, 0x11D65}, {0x11D67, 0x11D68}, {0x11D6A, 0x11D8E}, {0x11D90, 0x11D91}, {0x11D93, 0x11D96},
    {0x11D98, 0x11D98}, {0x11DA0, 0x11DA9}, {0x11DB0, 0x11DDB}, {0x11DE0, 0x11DE9}, {0x11DF0, 0x11DF1}, {0x11EE0, 0x11EF6},
    {0x11F00, 0x11F10}, {0x11F12, 0x11F3A}, {0x11F3E, 0x11F40}, {0x11F50, 0x11F59}, {0x11FB0, 0x11FB0}, {0x11FC0, 0x11FD4},
    {0x12000, 0x12399}, {0x12400, 0x1246F}, {0x12475, 0x12543}, {0x12550, 0x12686}, {0x12F90, 0x12FF0}, {0x13000, 0x1342F},
    {0x13441, 0x13446}, {0x13460, 0x143FA}, {0x14400, 0x14646}, {0x16100, 0x1612E}, {0x16130, 0x16139}, {0x16800, 0x16A38},
    {0x16A40, 0x16A5E}, {0x16A60, 0x16A69}, {0x16A70, 0x16ABE}, {0x16AC0, 0x16AC9}, {0x16AD0, 0x16AED}, {0x16B00, 0x16B2F},
    {0x16B40, 0x16B43}, {0x16B50, 0x16B59}, {0x16B5B, 0x16B61}, {0x16B63, 0x16B77}, {0x16B7D, 0x16B8F}, {0x16D40, 0x16D6C},
    {0x16D70, 0x16D79}, {0x16E40, 0x16E96}, {0x16EA0, 0x16EB8}, {0x16EBB, 0x16ED3}, {0x16F00, 0x16F4A}, {0x16F4F, 0x16F87},
    {0x16F8F, 0x16F9F}, {0x16FE0, 0x16FE1}, {0x16FE3, 0x16FE3}, {0x16FF0, 0x16FF6}, {0x17000, 0x18CDA}, {0x18CFF, 0x18D20},
    {0x18D80, 0x18DF2}, {0x18E00, 0x19191}, {0x191A0, 0x191D2}, {0x1AFF0, 0x1AFF3}, {0x1AFF5, 0x1AFFB}, {0x1AFFD, 0x1AFFE},
    {0x1B000, 0x1B128}, {0x1B132, 0x1B132}, {0x1B150, 0x1B152}, {0x1B155, 0x1B155}, {0x1B164, 0x1B168}, {0x1B170, 0x1B2FB},
    {0x1BC00, 0x1BC6A}, {0x1BC70, 0x1BC7C}, {0x1BC80, 0x1BC88}, {0x1BC90, 0x1BC99}, {0x1BC9E, 0x1BC9E}, {0x1CCF0, 0x1CCF9},
    {0x1D2C0, 0x1D2D3}, {0x1D2E0, 0x1D2F3}, {0x1D360, 0x1D378}, {0x1D400, 0x1D454}, {0x1D456, 0x1D49C}, {0x1D49E, 0x1D49F},
    {0x1D4A2, 0x1D4A2}, {0x1D4A5, 0x1D4A6}, {0x1D4A9, 0x1D4AC}, {0x1D4AE, 0x1D4B9}, {0x1D4BB, 0x1D4BB}, {0x1D4BD, 0x1D4C3},
    {0x1D4C5, 0x1D505}, {0x1D507, 0x1D50A}, {0x1D50D, 0x1D514}, {0x1D516, 0x1D51C}, {0x1D51E, 0x1D539}, {0x1D53B, 0x1D53E},
    {0x1D540, 0x1D544}, {0x1D546, 0x1D546}, {0x1D54A, 0x1D550}, {0x1D552, 0x1D6A6}, {0x1D6A8, 0x1D6C0}, {0x1D6C2, 0x1D6DA},
    {0x1D6DC, 0x1D6FA}, {0x1D6FC, 0x1D714}, {0x1D716, 0x1D734}, {0x1D736, 0x1D74E}, {0x1D750, 0x1D76E}, {0x1D770, 0x1D788},
    {0x1D78A, 0x1D7A8}, {0x1D7AA, 0x1D7C2}, {0x1D7C4, 0x1D7CB}, {0x1D7CE, 0x1D7FF}, {0x1DF00, 0x1DF81}, {0x1DF90, 0x1DF96},
    {0x1DFCD, 0x1E006}, {0x1E008, 0x1E018}, {0x1E01B, 0x1E021}, {0x1E023, 0x1E024}, {0x1E026, 0x1E02A}, {0x1E030, 0x1E06D},
    {0x1E08F, 0x1E08F}, {0x1E100, 0x1E12C}, {0x1E137, 0x1E13D}, {0x1E140, 0x1E149}, {0x1E14E, 0x1E14E}, {0x1E290, 0x1E2AD},
    {0x1E2C0, 0x1E2EB}, {0x1E2F0, 0x1E2F9}, {0x1E4D0, 0x1E4EB}, {0x1E4F0, 0x1E4F9}, {0x1E5D0, 0x1E5ED}, {0x1E5F0, 0x1E5FA},
    {0x1E6C0, 0x1E6DE}, {0x1E6E0, 0x1E6F5}, {0x1E6FE, 0x1E6FF}, {0x1E7E0, 0x1E7E6}, {0x1E7E8, 0x1E7EB}, {0x1E7ED, 0x1E7EE},
    {0x1E7F0, 0x1E7FE}, {0x1E800, 0x1E8C4}, {0x1E8C7, 0x1E8CF}, {0x1E900, 0x1E943}, {0x1E947, 0x1E947}, {0x1E94B, 0x1E94B},
    {0x1E950, 0x1E959}, {0x1EC71, 0x1ECAB}, {0x1ECAD, 0x1ECAF}, {0x1ECB1, 0x1ECB4}, {0x1ED01, 0x1ED2D}, {0x1ED2F, 0x1ED3D},
    {0x1EE00, 0x1EE03}, {0x1EE05, 0x1EE1F}, {0x1EE21, 0x1EE22}, {0x1EE24, 0x1EE24}, {0x1EE27, 0x1EE27}, {0x1EE29, 0x1EE32},
    {0x1EE34, 0x1EE37}, {0x1EE39, 0x1EE39}, {0x1EE3B, 0x1EE3B}, {0x1EE42, 0x1EE42}, {0x1EE47, 0x1EE47}, {0x1EE49, 0x1EE49},
    {0x1EE4B, 0x1EE4B}, {0x1EE4D, 0x1EE4F}, {0x1EE51, 0x1EE52}, {0x1EE54, 0x1EE54}, {0x1EE57, 0x1EE57}, {0x1EE59, 0x1EE59},
    {0x1EE5B, 0x1EE5B}, {0x1EE5D, 0x1EE5D}, {0x1EE5F, 0x1EE5F}, {0x1EE61, 0x1EE62}, {0x1EE64, 0x1EE64}, {0x1EE67, 0x1EE6A},
    {0x1EE6C, 0x1EE72}, {0x1EE74, 0x1EE77}, {0x1EE79, 0x1EE7C}, {0x1EE7E, 0x1EE7E}, {0x1EE80, 0x1EE89}, {0x1EE8B, 0x1EE9B},
    {0x1EEA1, 0x1EEA3}, {0x1EEA5, 0x1EEA9}, {0x1EEAB, 0x1EEBB}, {0x1F100, 0x1F10C}, {0x1F130, 0x1F149}, {0x1F150, 0x1F169},
    {0x1F170, 0x1F189}, {0x1FBF0, 0x1FBF9}, {0x20000, 0x2A6DF}, {0x2A700, 0x2B81E}, {0x2B820, 0x2CEAD}, {0x2CEB0, 0x2EBE0},
    {0x2EBF0, 0x2EE5D}, {0x2F800, 0x2FA1D}, {0x30000, 0x3134A}, {0x31350, 0x33479}, {0x3D000, 0x3FC3F},
};

// Rust `char::is_alphanumeric`.
bool is_alphanumeric(char32_t c) {
    if (c < 0x80) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    }
    const auto* it = std::upper_bound(std::begin(ALNUM), std::end(ALNUM), c, [](char32_t v, const Range& r) { return v < r.lo; });
    return it != std::begin(ALNUM) && c <= (it - 1)->hi;
}

// Rust `str::trim` (Unicode whitespace).
std::string_view trim(std::string_view s) {
    size_t from = s.size();
    size_t to = 0;
    for (size_t i = 0; i < s.size();) {
        const size_t at = i;
        if (is_whitespace(utf8::next(s, i))) {
            continue;
        }
        from = std::min(from, at);
        to = i;
    }
    if (from >= to) {
        return s.substr(0, 0);
    }
    return s.substr(from, to - from);
}

// Rust `s.chars().filter(allowed).take(max).collect::<String>()`.
template <class P>
std::string keep_chars(std::string_view s, P allowed, size_t max) {
    std::string out;
    size_t n = 0;
    for (size_t i = 0; i < s.size() && n < max;) {
        const char32_t c = utf8::next(s, i);
        if (!allowed(c)) {
            continue;
        }
        utf8::push(out, c);
        n++;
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
    // "e": close-on-exec, so curl or the browser never inherit the file.
    return std::fopen(path.c_str(), write ? "wbe" : "rbe");
#endif
}

// Rust `File::open(path)?.take(limit).read_to_end(..)`: at most `limit` bytes.
std::optional<std::string> read_file(const fs::path& path, uint64_t limit = UINT64_MAX) {
    std::FILE* f = open_file(path, false);
    if (f == nullptr) {
        return std::nullopt;
    }
    std::string out;
    char buf[4096];
    while (out.size() < limit) {
        const size_t want = static_cast<size_t>(std::min<uint64_t>(sizeof buf, limit - out.size()));
        const size_t n = std::fread(buf, 1, want, f);
        if (n == 0) {
            break;
        }
        out.append(buf, n);
    }
    const bool failed = std::ferror(f) != 0;
    std::fclose(f);
    if (failed) {
        return std::nullopt;
    }
    return out;
}

// Rust `std::fs::write`.
bool write_file(const fs::path& path, std::string_view text) {
    std::FILE* f = open_file(path, true);
    if (f == nullptr) {
        return false;
    }
    const bool written = std::fwrite(text.data(), 1, text.size(), f) == text.size();
    return std::fclose(f) == 0 && written;
}

// Config and statistics are the user's alone: 0600 on Unix.
bool write_private(const fs::path& path, std::string_view text) {
    return platform::write_private(path, text);
}

// ---- values ------------------------------------------------------------------

std::optional<uint32_t> rgb(std::string_view s) {
    return util::filter(parse_int<uint32_t>(trim(s), 16), [](uint32_t c) { return c <= 0xFF'FFFF; });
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
    const auto n = util::filter(parse_int<uint32_t>(trim(v), 16), [](uint32_t n) { return n <= 0xFF'FFFF; });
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

// `"100100,100200"` over the layout; a bad entry keeps its button.
void parse_buttons(std::string_view v, Buttons& buttons) {
    const std::vector<std::string_view> parts = util::split(v, ',');
    for (size_t i = 0; i < parts.size() && i < BUTTON_COUNT; i++) {
        if (const auto a = triple(parts[i]).and_then(Action::from_triple)) {
            buttons[i] = *a;
        }
    }
}

std::vector<MacroEvent> parse_macro(std::string_view v) {
    std::vector<MacroEvent> events;
    for (std::string_view t : util::split(v, ',')) {
        if (events.size() == MACRO_MAX_EVENTS) {
            break;
        }
        if (const auto e = triple(t).and_then(MacroEvent::decode)) {
            events.push_back(*e);
        }
    }
    return events;
}

// Index after `prefix` in a key, e.g. `("macro3", "macro")` -> 3.
std::optional<size_t> index_of(std::string_view key, std::string_view prefix, size_t count) {
    return util::strip_prefix(key, prefix).and_then([](std::string_view s) { return parse_int<size_t>(s); }).and_then([&](size_t i) {
        return i < count ? std::optional<size_t>(i) : std::nullopt;
    });
}

// A model id as stored: its own letters only, e.g. "whiteshark/lionel".
std::string clean_device(std::string_view id) {
    const auto allowed = [](char32_t c) {
        const bool alnum = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
        return alnum || c == '/' || c == '-' || c == '_';
    };
    return keep_chars(trim(id), allowed, DEVICE_ID_MAX);
}

// One `profileK.field=value` line, e.g. `profile1.macro3=…`.
void parse_profile(std::string_view key, std::string_view v, std::vector<Profile>& profiles) {
    const auto head_field = split_once(key, '.');
    if (!head_field) {
        return;
    }
    const auto [head, field] = *head_field;
    const std::optional<size_t> k = index_of(head, "profile", PROFILE_STORED);
    if (!k) {
        return;
    }
    if (profiles.size() <= *k) {
        profiles.resize(*k + 1);
    }
    Profile& p = profiles[*k];
    if (field == "name") {
        p.name = clean_name(v);
    } else if (field == "device") {
        p.device = clean_device(v);
    } else if (field == "current") {
        p.current = v == "1";
    } else if (field == "app") {
        p.app = clean_app(v);
    } else if (field == "buttons") {
        parse_buttons(v, p.buttons);
    } else if (const auto i = index_of(field, "macro", MACRO_COUNT)) {
        // A profile built elsewhere may hold fewer lists: Rust would panic.
        if (*i >= p.macros.size()) {
            p.macros.resize(MACRO_COUNT);
        }
        p.macros[*i] = parse_macro(v);
    }
}

// `"046D:C52B|logitech/m705"`.
std::optional<KnownMouse> known_mouse(std::string_view v) {
    const auto usb_device = split_once(v, '|');
    if (!usb_device) {
        return std::nullopt;
    }
    const std::string_view device = trim(usb_device->second);
    if (device.empty()) {
        return std::nullopt;
    }
    const auto usb = usb_ids(trim(usb_device->first));
    if (!usb) {
        return std::nullopt;
    }
    return KnownMouse{.device = std::string(devices::migrate_id(device)), .usb = *usb};
}

std::string button_text(const Buttons& buttons) {
    std::vector<std::string> parts;
    for (const Action& a : buttons) {
        parts.push_back(triple_hex(a.to_stored()));
    }
    return join(parts, ",");
}

// `macroN=` lines of the recorded macros, each key behind `prefix`.
std::string macro_lines(std::string_view prefix, const Macros& macros) {
    std::string text;
    for (size_t i = 0; i < macros.size(); i++) {
        const std::vector<MacroEvent>& m = macros[i];
        if (m.empty()) {
            continue;
        }
        std::vector<std::string> events;
        for (const MacroEvent& e : m) {
            events.push_back(triple_hex(e.encode()));
        }
        text += std::string(prefix) + util::format("macro%zu=", i) + join(events, ",") + "\n";
    }
    return text;
}

// The lines of profile `k`, with the given layout and macros.
std::string profile_lines(size_t k, const Profile& p, const Buttons& buttons, const Macros& macros) {
    const std::string head = util::format("profile%zu.", k);
    std::string text = head + "name=" + p.name + "\n" + head + "device=" + p.device + "\n" + head + "current=" + (p.current ? "1" : "0") + "\n" +
                       head + "app=" + p.app + "\n" + head + "buttons=" + button_text(buttons) + "\n";
    text += macro_lines(head, macros);
    return text;
}

std::vector<uint32_t> nums(std::string_view v) {
    std::vector<uint32_t> out;
    for (std::string_view x : util::split(v, ',')) {
        if (const auto n = parse_int<uint32_t>(trim(x))) {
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
            parse_buttons(v, c.buttons);
        } else if (k.starts_with("macro")) {
            const auto i = index_of(k, "macro", MACRO_COUNT);
            if (!i) {
                continue;
            }
            // A base built elsewhere may hold fewer lists: Rust would panic.
            if (*i >= c.macros.size()) {
                c.macros.resize(MACRO_COUNT);
            }
            c.macros[*i] = parse_macro(v);
        } else if (k == "profile" && n) {
            c.profile = static_cast<size_t>(*n);
        } else if (k == "known_mice") {
            c.known_mice.clear();
            for (std::string_view m : util::split(v, ',')) {
                if (c.known_mice.size() == KNOWN_MAX) {
                    break;
                }
                if (auto known = known_mouse(m)) {
                    c.known_mice.push_back(std::move(*known));
                }
            }
        } else if (k.starts_with("profile")) {
            parse_profile(k, v, c.profiles);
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
        } else if (k == "fx_texture") {
            c.fx_texture = v != "0";
        } else if (k == "fx_motion") {
            c.fx_motion = v != "0";
        } else if (k == "tui") {
            c.tui = v == "1";
        } else if (k == "auto_profiles") {
            c.auto_profiles = v == "1";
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
                const std::string_view key = trim(m);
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
    std::vector<std::string> known;
    for (const KnownMouse& k : c.known_mice) {
        known.push_back(util::format("%04X:%04X|", static_cast<unsigned>(k.usb.first), static_cast<unsigned>(k.usb.second)) + k.device);
    }
    const std::string device_usb =
        c.device_usb ? util::format("%04X:%04X", static_cast<unsigned>(c.device_usb->first), static_cast<unsigned>(c.device_usb->second)) : std::string();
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
        "buttons=" + button_text(c.buttons),
        "profile=" + std::to_string(c.profile),
        "known_mice=" + join(known, ","),
        "device=" + c.device.value_or(""),
        "device_usb=" + device_usb,
        util::format("stage=%u", c.last_stage.value_or(0)),
        util::format("setup_asked=%u", static_cast<unsigned>(c.setup_asked)),
        "theme=" + std::string(c.theme.id()),
        "lang=" + std::string(c.lang ? i18n::code(*c.lang) : "system"),
        "ignored_mice=" + join(c.ignored_mice, ","),
        util::format("fx_texture=%u", static_cast<unsigned>(c.fx_texture)),
        util::format("fx_motion=%u", static_cast<unsigned>(c.fx_motion)),
        util::format("tui=%u", static_cast<unsigned>(c.tui)),
        util::format("auto_profiles=%u", static_cast<unsigned>(c.auto_profiles)),
        util::format("update_check=%u", static_cast<unsigned>(c.update_check)),
        util::format("update_checked=%llu", static_cast<unsigned long long>(c.update_checked)),
        "update_skip=" + c.update_skip.value_or(""),
        "update_notified=" + c.update_notified.value_or(""),
    };
    std::string text = join(lines, "\n") + "\n" + macro_lines("", c.macros);
    for (size_t k = 0; k < c.profiles.size(); k++) {
        const Profile& p = c.profiles[k];
        // The active profile is written as it is being worked on.
        const bool active = k == c.profile;
        text += profile_lines(k, p, active ? c.buttons : p.buttons, active ? c.macros : p.macros);
    }
    return text;
}

// A layout and its macros as they may go to the mouse.
std::pair<Buttons, Macros> safe_layout(const Buttons& buttons, Macros macros) {
    Buttons out = buttons;
    for (Action& a : out) {
        a = a.sanitized();
    }
    const Action left = protocol::action::Mouse{protocol::MB_LEFT};
    if (std::find(out.begin(), out.end(), left) == out.end()) {
        out[0] = DEFAULT_ACTIONS[0];
    }
    macros.resize(MACRO_COUNT);
    for (std::vector<MacroEvent>& m : macros) {
        m = protocol::balance(std::move(m));
    }
    return {out, std::move(macros)};
}

// A profile from a file, safe to keep and to send to a mouse.
Profile safe_profile(Profile p) {
    p.name = clean_name(p.name);
    p.device = clean_device(p.device);
    p.app = clean_app(p.app);
    std::tie(p.buttons, p.macros) = safe_layout(p.buttons, std::move(p.macros));
    return p;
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
    std::tie(c.buttons, c.macros) = safe_layout(c.buttons, std::move(c.macros));
    if (c.profiles.size() > PROFILE_STORED) {
        c.profiles.resize(PROFILE_STORED);
    }
    // An index far up fills the list below it with profiles no line set:
    // they go, and the active index moves down with the list.
    const Profile unset;
    const size_t active = c.profile;
    size_t gone_before = 0;
    std::vector<Profile> kept;
    for (size_t at = 0; at < c.profiles.size(); at++) {
        const bool keep = at == active || c.profiles[at] != unset;
        if (!keep) {
            gone_before += at < active ? 1 : 0;
            continue;
        }
        kept.push_back(safe_profile(std::move(c.profiles[at])));
    }
    c.profiles = std::move(kept);
    c.profile = util::saturating_sub(active, gone_before);
    if (c.profiles.empty()) {
        c.profiles.push_back(safe_profile(Profile{}));
    }
    c.profile = std::min(c.profile, c.profiles.size() - 1);
    c.keep_active();

    // A mouse chosen before mice were remembered is one of them.
    if (c.device && c.device_usb) {
        const auto usb = *c.device_usb;
        const bool known = std::any_of(c.known_mice.begin(), c.known_mice.end(), [&](const KnownMouse& k) { return k.usb == usb; });
        if (!known) {
            const std::string device = *c.device;
            c.remember_mouse(device, usb);
        }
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
        l = trim(l);
        while (l.starts_with(BOM)) {
            l.remove_prefix(BOM.size());
        }
        const auto kv = split_once(l, '=');
        if (!kv) {
            continue;
        }
        out.emplace_back(std::string(trim(kv->first)), std::string(trim(kv->second)));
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
void import_buttons(const Pairs& psf, Buttons& buttons) {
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

// ---- impl AppConfig ----------------------------------------------------------

// Puts the working layout and macros into the active profile.
void AppConfig::keep_active() {
    if (profile >= profiles.size()) {
        return;
    }
    Profile& p = profiles[profile];
    p.buttons = buttons;
    p.macros = macros;
}

// Makes profile `i` the working one; `false` if there is none.
bool AppConfig::activate(size_t i) {
    if (i >= profiles.size()) {
        return false;
    }
    keep_active();
    set_active(i);
    return true;
}

// Loads profile `i` as the working one, without keeping the layout
// worked on, and marks it as the one chosen for its mouse.
void AppConfig::set_active(size_t i) {
    if (i >= profiles.size()) {
        return;
    }
    const std::string device = profiles[i].device;
    for (size_t k = 0; k < profiles.size(); k++) {
        if (profiles[k].device != device) {
            continue;
        }
        profiles[k].current = k == i;
    }
    profile = i;
    buttons = profiles[i].buttons;
    macros = profiles[i].macros;
}

// Puts profile `i` to work for the app in focus: the profile the
// user chose keeps its mark. `false` if there is none.
bool AppConfig::work_on(size_t i) {
    if (i >= profiles.size()) {
        return false;
    }
    keep_active();
    profile = i;
    buttons = profiles[i].buttons;
    macros = profiles[i].macros;
    return true;
}

// The mouse `device` (a model with button settings) is the chosen one:
// its active profile becomes the working one. Profiles bound to no
// mouse yet become its own; a mouse without any gets a default one.
void AppConfig::use_device(std::string_view device) {
    for (Profile& p : profiles) {
        if (p.device.empty()) {
            p.device = std::string(device);
        }
    }
    const auto own = [&](const Profile& p) { return p.device == device; };
    // Its marked profile; the working one if it is its own (profiles
    // of an older config carry no mark); else its first.
    std::optional<size_t> found;
    for (size_t k = 0; k < profiles.size() && !found; k++) {
        if (own(profiles[k]) && profiles[k].current) {
            found = k;
        }
    }
    if (!found && profile < profiles.size() && own(profiles[profile])) {
        found = profile;
    }
    for (size_t k = 0; k < profiles.size() && !found; k++) {
        if (own(profiles[k])) {
            found = k;
        }
    }
    // Always: the working layout must be this mouse's own.
    if (!found) {
        Profile own_one;
        own_one.device = std::string(device);
        profiles.push_back(std::move(own_one));
        found = profiles.size() - 1;
    }
    keep_active();
    set_active(*found);
}

// The mouse was chosen: it leads the remembered ones.
void AppConfig::remember_mouse(std::string_view device, std::pair<uint16_t, uint16_t> usb) {
    std::erase_if(known_mice, [&](const KnownMouse& k) { return k.usb == usb; });
    known_mice.insert(known_mice.begin(), KnownMouse{.device = std::string(device), .usb = usb});
    if (known_mice.size() > KNOWN_MAX) {
        known_mice.resize(KNOWN_MAX);
    }
}

// ---- names -------------------------------------------------------------------

// A profile name as stored: letters, digits, spaces, `-` and `.` only,
// no leading or trailing blanks, at most `PROFILE_NAME_MAX` characters.
// Names go into menus: `_` and `&` mark shortcut letters there, and
// invisible or direction-changing characters would mislead.
std::string clean_name(std::string_view name) {
    const auto allowed = [](char32_t c) { return is_alphanumeric(c) || c == ' ' || c == '-' || c == '.'; };
    const std::string kept = keep_chars(name, allowed, PROFILE_NAME_MAX);
    return std::string(trim(kept));
}

// A program's file name as stored and compared, e.g. "game.exe": one
// line, nothing that would break a config line, and no invisible or
// direction-changing characters that would show another name.
std::string clean_app(std::string_view name) {
    const auto hidden = [](char32_t c) {
        return (c >= 0x200B && c <= 0x200F) || (c >= 0x202A && c <= 0x202E) || (c >= 0x2060 && c <= 0x2069) || c == 0xFEFF;
    };
    const auto allowed = [&](char32_t c) { return !is_control(c) && !hidden(c) && c != '=' && c != '/' && c != '\\'; };
    const std::string kept = keep_chars(name, allowed, APP_NAME_MAX);
    return std::string(trim(kept));
}

// ---- export and import -------------------------------------------------------

// Profiles as the text of an export file.
std::string export_profiles(std::span<const Profile* const> profiles) {
    std::string text = std::string(EXPORT_HEAD) + "\n";
    for (size_t k = 0; k < profiles.size(); k++) {
        const Profile& p = *profiles[k];
        text += profile_lines(k, p, p.buttons, p.macros);
    }
    return text;
}

// Profiles of an export file, each safe to send to a mouse; none if the
// text is not such a file.
std::vector<Profile> import_profiles(std::string_view text) {
    constexpr std::string_view BOM = "\xEF\xBB\xBF";
    std::string_view body = text;
    while (body.starts_with(BOM)) {
        body.remove_prefix(BOM.size());
    }
    std::optional<std::string_view> first;
    for (std::string_view l : lines(body)) {
        l = trim(l);
        if (!l.empty()) {
            first = l;
            break;
        }
    }
    if (first != EXPORT_HEAD) {
        return {};
    }
    std::vector<Profile> profiles;
    for (const auto& [k, v] : pairs(text)) {
        if (k.starts_with("profile")) {
            parse_profile(k, v, profiles);
        }
    }
    // An index far up fills the list below it with profiles no line set.
    const Profile unset;
    std::vector<Profile> out;
    for (Profile& p : profiles) {
        if (out.size() == PROFILE_TOTAL) {
            break;
        }
        if (p == unset) {
            continue;
        }
        out.push_back(safe_profile(std::move(p)));
    }
    return out;
}

// Reads a file the user picked for import; `None` if it cannot be read
// or is larger than any export.
std::optional<std::string> read_import(const fs::path& path) {
    // A pipe or device would never end.
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) {
        return std::nullopt;
    }
    std::optional<std::string> text = read_file(path, IMPORT_MAX_BYTES + 1);
    if (!text || !valid_utf8(*text) || text->size() > IMPORT_MAX_BYTES) {
        return std::nullopt;
    }
    return text;
}

// Writes an export where the user chose; `false` if it failed.
bool write_export(const fs::path& path, std::string_view text) {
    return write_file(path, text);
}

// ---- files -------------------------------------------------------------------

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
    // The app's own files, then those of an attached edition.
    std::vector<std::string_view> names = {CONFIG_FILE, STATS_FILE};
    for (std::string_view name : edition::data_files()) {
        names.push_back(name);
    }
    std::error_code ec;
    for (std::string_view name : names) {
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
        out.emplace_back(trim(kv->first), trim(kv->second));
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
using protocol::Edge;
using protocol::Effect;
using protocol::Lod;
using protocol::MacroEvent;
using protocol::PollingRate;
using protocol::Power;

using UsbIds = std::optional<std::pair<uint16_t, uint16_t>>;

namespace {

const Action LEFT = protocol::action::Mouse{protocol::MB_LEFT};

bool has_left(const store::Buttons& b) {
    return std::find(b.begin(), b.end(), LEFT) != b.end();
}

std::vector<std::string> names_of(const std::vector<Profile>& profiles) {
    std::vector<std::string> out;
    for (const Profile& p : profiles) {
        out.push_back(p.name);
    }
    return out;
}

MacroEvent key_event(Edge edge) {
    return MacroEvent{.ev = protocol::ev::Key{0x04, edge}, .delay_ms = 30};
}

// Rust `Profile { name, device, app, ..Profile::default() }`.
Profile with(std::string_view name, std::string_view device = "", std::string_view app = "") {
    Profile p;
    p.name = std::string(name);
    p.device = std::string(device);
    p.app = std::string(app);
    return p;
}

constexpr std::string_view LIONEL = "whiteshark/lionel";
constexpr std::string_view OTHER = "eternico/aet-ms480b";

} // namespace

TEST_CASE("config_roundtrip") {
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

TEST_CASE("old_device_ids_migrate") {
    AppConfig c = parse_config("device=corsair\ndevice_usb=1B1C:1B80\n", AppConfig{});
    CHECK_EQ(c.device, std::optional<std::string>("corsair/auto"));
    CHECK(c.device_usb == UsbIds(std::pair(uint16_t{0x1B1C}, uint16_t{0x1B80})));
    c = parse_config("device=whiteshark-lionel\n", AppConfig{});
    CHECK_EQ(c.device, std::optional<std::string>("whiteshark/lionel"));
    const AppConfig back = parse_config(format_config(c), AppConfig{});
    CHECK((std::tuple(back.device, back.device_usb) == std::tuple(c.device, UsbIds())));
}

TEST_CASE("ignored_mice_roundtrip") {
    AppConfig c;
    c.ignored_mice = {"046D:C547", "05AC:024F:AB12"};
    const AppConfig back = parse_config(format_config(c), AppConfig{});
    CHECK(back.ignored_mice == c.ignored_mice);
}

TEST_CASE("update_settings_roundtrip") {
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

TEST_CASE("buttons_and_macros_roundtrip") {
    AppConfig c;
    c.buttons[3] = protocol::action::Macro{.index = 2, .mode = protocol::macro_mode::Toggle{}};
    c.buttons[5] = protocol::action::Key{.mods = 0x01, .usage = 0x06};
    c.macros[2] = {key_event(Edge::Down)};
    const AppConfig back = parse_config(format_config(c), AppConfig{});
    CHECK(back.buttons == c.buttons);
    CHECK(back.macros == c.macros);
}

TEST_CASE("profiles_roundtrip") {
    AppConfig c;
    c.profiles[0].name = "Desktop";
    c.profiles.push_back(with("Hry 2.0"));
    CHECK(c.activate(1));
    // Edits go to the working copy; the file carries them for the active profile.
    c.buttons[5] = protocol::action::Key{.mods = 0x01, .usage = 0x06};
    c.macros[2] = {key_event(Edge::Down), key_event(Edge::Up)};

    const AppConfig back = sanitize(parse_config(format_config(c), AppConfig{}));
    CHECK_EQ(back.profile, size_t{1});
    CHECK(names_of(back.profiles) == (std::vector<std::string>{"Desktop", "Hry 2.0"}));
    CHECK((back.buttons == c.buttons && back.macros == c.macros));
    CHECK((back.profiles[1].buttons == c.buttons && back.profiles[1].macros == c.macros));
    CHECK(back.profiles[0].buttons == DEFAULT_ACTIONS);
}

TEST_CASE("a_config_without_profiles_gets_one_from_its_layout") {
    const AppConfig c = sanitize(parse_config("buttons=100100,100200,100400,100800,101000,400100\n", AppConfig{}));
    CHECK((std::pair(c.profiles.size(), c.profile) == std::pair(size_t{1}, size_t{0})));
    CHECK(c.profiles[0].buttons == c.buttons);
    CHECK_EQ(c.profiles[0].name, "");
}

TEST_CASE("a_broken_profile_list_stays_usable") {
    const std::string_view text = "profile=7\nprofile1.name=  A\t_&‮B  \nprofile1.buttons=000000,000000,000000,000000,000000,000000\nprofile99.name=x\nprofile999.name=y\n";
    const AppConfig c = sanitize(parse_config(text, AppConfig{}));
    // Only the profiles a line set stay, and the active one.
    CHECK(names_of(c.profiles) == (std::vector<std::string>{"AB", "", "x"}));
    CHECK_EQ(c.profile, size_t{1});
    CHECK(has_left(c.buttons));
    CHECK(has_left(c.profiles[0].buttons));
}

TEST_CASE("switching_profiles_keeps_each_layout") {
    AppConfig c;
    c.profiles.push_back(Profile{});
    c.buttons[4] = protocol::action::Disable{};
    CHECK(c.activate(1));
    CHECK(c.buttons == DEFAULT_ACTIONS);
    CHECK(c.activate(0));
    CHECK(c.buttons[4] == Action{protocol::action::Disable{}});
    CHECK(!c.activate(5));
    CHECK_EQ(c.profile, size_t{0});
}

TEST_CASE("each_mouse_has_its_own_active_profile") {
    AppConfig c;
    // An older config: its profiles belong to the first mouse with buttons.
    c.profiles.push_back(with("FPS"));
    c.profile = 1;
    c.use_device(LIONEL);
    CHECK(std::all_of(c.profiles.begin(), c.profiles.end(), [](const Profile& p) { return p.device == LIONEL; }));
    // The profile that was active stays.
    CHECK((std::pair(c.profile, c.profiles[1].current) == std::pair(size_t{1}, true)));
    c.buttons[4] = protocol::action::Disable{};

    // Another mouse starts with a default profile of its own.
    c.use_device(OTHER);
    CHECK((std::pair(c.profiles.size(), c.profile) == std::pair(size_t{3}, size_t{2})));
    CHECK_EQ(c.profiles[2].device, OTHER);
    CHECK(c.buttons == DEFAULT_ACTIONS);

    // Back on the first one: the profile that was active there, as edited.
    c.use_device(LIONEL);
    CHECK_EQ(c.profile, size_t{1});
    CHECK(c.buttons[4] == Action{protocol::action::Disable{}});
    const AppConfig back = sanitize(parse_config(format_config(c), AppConfig{}));
    CHECK(back.profiles == c.profiles);
}

TEST_CASE("export_and_import_roundtrip") {
    Profile fps = with("FPS", LIONEL, "Game 2 (x64).exe");
    fps.current = true;
    fps.buttons[5] = protocol::action::Key{.mods = 0x01, .usage = 0x06};
    fps.macros[1] = {key_event(Edge::Down), key_event(Edge::Up)};
    const Profile desk = with("Desktop", OTHER);

    const Profile* both[] = {&fps, &desk};
    const std::string text = export_profiles(both);
    CHECK(import_profiles(text) == (std::vector<Profile>{fps, desk}));
    // With a byte-order mark and Windows line ends, as an editor saves it.
    std::string edited = "\xEF\xBB\xBF";
    for (char ch : text) {
        edited += ch == '\n' ? std::string("\r\n") : std::string(1, ch);
    }
    CHECK_EQ(import_profiles(edited).size(), size_t{2});
}

TEST_CASE("import_takes_only_export_files_and_makes_them_safe") {
    CHECK(import_profiles("profile0.name=x\n").empty());
    CHECK(import_profiles("stages=1,2,3\n").empty());
    CHECK(import_profiles("").empty());

    const std::string_view text = "whisker-profiles=1\nprofile0.name=A‮_B\nprofile0.device=../x y\nprofile0.buttons=000000,000000,000000,000000,000000,000000\nprofile99.name=far\n";
    const std::vector<Profile> got = import_profiles(text);
    // Only the profiles the file sets.
    CHECK_EQ(got.size(), size_t{2});
    if (got.size() != 2) {
        return;
    }
    CHECK_EQ(got[0].name, "AB");
    CHECK_EQ(got[0].device, "/xy");
    CHECK(has_left(got[0].buttons));
}

TEST_CASE("an_app_puts_a_profile_to_work_without_choosing_it") {
    AppConfig c;
    c.profiles.push_back(with("FPS", "", "game.exe"));
    c.use_device(LIONEL);
    c.auto_profiles = true;
    CHECK(c.work_on(1));
    CHECK((std::tuple(c.profile, c.profiles[0].current, c.profiles[1].current) == std::tuple(size_t{1}, true, false)));

    // Saved while the game runs: the next start is on the chosen profile.
    AppConfig back = sanitize(parse_config(format_config(c), AppConfig{}));
    CHECK(back.auto_profiles);
    CHECK_EQ(back.profiles[1].app, "game.exe");
    back.use_device(LIONEL);
    CHECK_EQ(back.profile, size_t{0});
    CHECK_EQ(clean_app(" a=b/c\\d\n‮.exe "), "abcd.exe");
}

TEST_CASE("known_mice_roundtrip_last_used_first") {
    AppConfig c;
    c.remember_mouse("whiteshark/lionel", {0x248A, 0x5B2F});
    c.remember_mouse("logitech/auto", {0x046D, 0xC52B});
    c.remember_mouse("whiteshark/lionel", {0x248A, 0x5B2F});
    std::vector<uint16_t> vids;
    for (const KnownMouse& k : c.known_mice) {
        vids.push_back(k.usb.first);
    }
    CHECK(vids == (std::vector<uint16_t>{0x248A, 0x046D}));
    const AppConfig back = parse_config(format_config(c), AppConfig{});
    CHECK(back.known_mice == c.known_mice);
    CHECK(parse_config("known_mice=zz|x,046D:C52B|,\n", AppConfig{}).known_mice.empty());
}

TEST_CASE("the_mouse_of_an_older_config_is_remembered") {
    const AppConfig c = sanitize(parse_config("device=logitech/auto\ndevice_usb=046D:C52B\n", AppConfig{}));
    CHECK(c.known_mice == (std::vector<KnownMouse>{KnownMouse{.device = "logitech/auto", .usb = {0x046D, 0xC52B}}}));
}

TEST_CASE("vendor_buttons_swap_back_forward") {
    const Pairs psf = {{"Key3Value", "101000"}, {"Key4Value", "100800"}};
    store::Buttons b = DEFAULT_ACTIONS;
    import_buttons(psf, b);
    CHECK(b == DEFAULT_ACTIONS);
}

TEST_CASE("config_cannot_remove_left_click") {
    AppConfig c = parse_config("buttons=000000,100200,100400,100800,101000,400100", AppConfig{});
    c = sanitize(c);
    CHECK(has_left(c.buttons));
}

TEST_CASE("missing_keys_keep_base") {
    AppConfig base;
    base.debounce = 16;
    const AppConfig c = parse_config("polling=1000\nbroken line\nlighting=x", base);
    CHECK_EQ(c.debounce, 16);
    CHECK_EQ(c.polling, PollingRate::Hz1000);
}

TEST_CASE("vendor_grid_parsing") {
    const auto g = grid("FF0000|00FF00;0000FF");
    CHECK(g == (std::vector<std::vector<std::string_view>>{{"FF0000", "00FF00"}, {"0000FF"}}));
}
#endif
