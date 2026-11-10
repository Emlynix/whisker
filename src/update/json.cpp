// Minimal JSON reader for release manifests. Hostile input never panics:
// bad syntax, deep nesting or bad escapes give `None`.
#include "update/json.hpp"

#include "util.hpp"

#include <cstdint>

namespace update::json {

namespace {

// Deepest nesting accepted; manifests need 4.
constexpr size_t MAX_DEPTH = 16;

constexpr uint32_t SURROGATE_HI_START = 0xD800;
constexpr uint32_t SURROGATE_HI_END = 0xDC00;
constexpr uint32_t SURROGATE_LO_START = 0xDC00;
constexpr uint32_t SURROGATE_LO_END = 0xE000;
constexpr uint32_t CHAR_LAST = 0x10FFFF;

bool is_digit(uint8_t c) {
    return c >= '0' && c <= '9';
}

bool is_hex(uint8_t c) {
    return is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

uint32_t hex_val(uint8_t c) {
    if (is_digit(c)) {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10u;
    }
    return c - 'A' + 10u;
}

// Rust `str::parse::<f64>()` on the characters `number` collects:
// [sign] (digits | digits '.' digits* | digits* '.' digits) [e [sign] digits].
bool is_f64(std::string_view s) {
    size_t i = 0;
    const auto at = [&](size_t k) { return k < s.size() ? static_cast<uint8_t>(s[k]) : uint8_t{0}; };
    if (at(i) == '+' || at(i) == '-') {
        i += 1;
    }

    size_t int_digits = 0;
    while (is_digit(at(i))) {
        i += 1;
        int_digits += 1;
    }
    size_t frac_digits = 0;
    if (at(i) == '.') {
        i += 1;
        while (is_digit(at(i))) {
            i += 1;
            frac_digits += 1;
        }
    }
    if (int_digits + frac_digits == 0) {
        return false;
    }

    if (at(i) == 'e' || at(i) == 'E') {
        i += 1;
        if (at(i) == '+' || at(i) == '-') {
            i += 1;
        }
        size_t exp_digits = 0;
        while (is_digit(at(i))) {
            i += 1;
            exp_digits += 1;
        }
        if (exp_digits == 0) {
            return false;
        }
    }
    return i == s.size();
}

// Rust `String::from_utf8(..).is_ok()`: strict UTF-8, no overlongs, no
// surrogates, nothing above U+10FFFF.
bool valid_utf8(std::string_view s) {
    size_t i = 0;
    while (i < s.size()) {
        const uint8_t b0 = static_cast<uint8_t>(s[i]);
        if (b0 < 0x80) {
            i += 1;
            continue;
        }

        size_t len = 0;
        uint32_t min = 0;
        uint32_t cp = 0;
        if ((b0 & 0xE0) == 0xC0) {
            len = 2;
            min = 0x80;
            cp = b0 & 0x1Fu;
        } else if ((b0 & 0xF0) == 0xE0) {
            len = 3;
            min = 0x800;
            cp = b0 & 0x0Fu;
        } else if ((b0 & 0xF8) == 0xF0) {
            len = 4;
            min = 0x10000;
            cp = b0 & 0x07u;
        } else {
            return false;
        }
        if (len > s.size() - i) {
            return false;
        }

        for (size_t k = 1; k < len; k++) {
            const uint8_t b = static_cast<uint8_t>(s[i + k]);
            if ((b & 0xC0) != 0x80) {
                return false;
            }
            cp = cp << 6 | (b & 0x3Fu);
        }
        if (cp < min || cp > CHAR_LAST || (cp >= SURROGATE_HI_START && cp < SURROGATE_LO_END)) {
            return false;
        }
        i += len;
    }
    return true;
}

struct Parser {
    std::string_view s;
    size_t i = 0;

    std::optional<uint8_t> peek() const {
        if (i >= s.size()) {
            return std::nullopt;
        }
        return static_cast<uint8_t>(s[i]);
    }

    void ws() {
        while (true) {
            const auto c = peek();
            if (!c || (*c != ' ' && *c != '\t' && *c != '\n' && *c != '\r')) {
                return;
            }
            i += 1;
        }
    }

    bool eat(uint8_t c) {
        ws();
        const auto p = peek();
        if (!p || *p != c) {
            return false;
        }
        i += 1;
        return true;
    }

    std::optional<Json> word(std::string_view w, Json v) {
        if (i > s.size() || !s.substr(i).starts_with(w)) {
            return std::nullopt;
        }
        i += w.size();
        return v;
    }

    std::optional<Json> value(size_t depth) {
        if (depth > MAX_DEPTH) {
            return std::nullopt;
        }
        ws();
        const auto c = peek();
        if (!c) {
            return std::nullopt;
        }
        switch (*c) {
        case '{':
            return object(depth);
        case '[':
            return array(depth);
        case '"':
            return string().transform([](std::string v) { return Json(Str{std::move(v)}); });
        case 't':
            return word("true", Bool{true});
        case 'f':
            return word("false", Bool{false});
        case 'n':
            return word("null", Null{});
        default:
            break;
        }
        if (*c == '-' || is_digit(*c)) {
            return number();
        }
        return std::nullopt;
    }

    std::optional<Json> object(size_t depth) {
        i += 1;
        std::vector<std::pair<std::string, Json>> members;
        ws();
        auto c = peek();
        if (!c) {
            return std::nullopt;
        }
        if (*c == '}') {
            i += 1;
            return Json(Obj{std::move(members)});
        }
        while (true) {
            ws();
            c = peek();
            if (!c || *c != '"') {
                return std::nullopt;
            }
            auto k = string();
            if (!k || !eat(':')) {
                return std::nullopt;
            }
            auto v = value(depth + 1);
            if (!v) {
                return std::nullopt;
            }
            members.emplace_back(std::move(*k), std::move(*v));

            ws();
            c = peek();
            if (!c) {
                return std::nullopt;
            }
            if (*c == ',') {
                i += 1;
                continue;
            }
            if (*c == '}') {
                i += 1;
                return Json(Obj{std::move(members)});
            }
            return std::nullopt;
        }
    }

    std::optional<Json> array(size_t depth) {
        i += 1;
        std::vector<Json> items;
        ws();
        auto c = peek();
        if (!c) {
            return std::nullopt;
        }
        if (*c == ']') {
            i += 1;
            return Json(Arr{std::move(items)});
        }
        while (true) {
            auto v = value(depth + 1);
            if (!v) {
                return std::nullopt;
            }
            items.push_back(std::move(*v));

            ws();
            c = peek();
            if (!c) {
                return std::nullopt;
            }
            if (*c == ',') {
                i += 1;
                continue;
            }
            if (*c == ']') {
                i += 1;
                return Json(Arr{std::move(items)});
            }
            return std::nullopt;
        }
    }

    std::optional<Json> number() {
        const size_t start = i;
        while (true) {
            const auto c = peek();
            if (!c || !(*c == '-' || *c == '+' || *c == '.' || *c == 'e' || *c == 'E' || is_digit(*c))) {
                break;
            }
            i += 1;
        }
        const std::string_view raw = s.substr(start, i - start);
        if (!is_f64(raw)) {
            return std::nullopt;
        }
        return Json(Num{std::string(raw)});
    }

    std::optional<uint32_t> hex4() {
        if (s.size() < 4 || i > s.size() - 4) {
            return std::nullopt;
        }
        const std::string_view h = s.substr(i, 4);
        i += 4;
        uint32_t v = 0;
        for (char ch : h) {
            const uint8_t c = static_cast<uint8_t>(ch);
            if (!is_hex(c)) {
                return std::nullopt;
            }
            v = v << 4 | hex_val(c);
        }
        return v;
    }

    // After `\u`: one code point, a surrogate pair joined; like
    // `char::from_u32`, a lone low surrogate is refused.
    std::optional<uint32_t> unicode() {
        const auto hi = hex4();
        if (!hi) {
            return std::nullopt;
        }
        uint32_t code = *hi;
        if (*hi >= SURROGATE_HI_START && *hi < SURROGATE_HI_END) {
            if (s.size() < 2 || i > s.size() - 2 || s.substr(i, 2) != "\\u") {
                return std::nullopt;
            }
            i += 2;
            const auto lo = util::filter(hex4(), [](uint32_t l) { return l >= SURROGATE_LO_START && l < SURROGATE_LO_END; });
            if (!lo) {
                return std::nullopt;
            }
            code = 0x10000 + ((*hi - SURROGATE_HI_START) << 10) + (*lo - SURROGATE_LO_START);
        }
        if (code > CHAR_LAST || (code >= SURROGATE_HI_START && code < SURROGATE_LO_END)) {
            return std::nullopt;
        }
        return code;
    }

    // `"…"` with escapes; raw control characters are refused.
    std::optional<std::string> string() {
        i += 1;
        std::string out;
        while (true) {
            const auto c = peek();
            if (!c) {
                return std::nullopt;
            }
            i += 1;
            if (*c == '"') {
                if (!valid_utf8(out)) {
                    return std::nullopt;
                }
                return out;
            }
            if (*c <= 0x1F) {
                return std::nullopt;
            }
            if (*c != '\\') {
                out.push_back(static_cast<char>(*c));
                continue;
            }

            const auto e = peek();
            if (!e) {
                return std::nullopt;
            }
            i += 1;
            uint32_t ch = 0;
            switch (*e) {
            case '"':
                ch = '"';
                break;
            case '\\':
                ch = '\\';
                break;
            case '/':
                ch = '/';
                break;
            case 'b':
                ch = 0x8;
                break;
            case 'f':
                ch = 0xC;
                break;
            case 'n':
                ch = '\n';
                break;
            case 'r':
                ch = '\r';
                break;
            case 't':
                ch = '\t';
                break;
            case 'u': {
                const auto code = unicode();
                if (!code) {
                    return std::nullopt;
                }
                ch = *code;
                break;
            }
            default:
                return std::nullopt;
            }
            utf8::push(out, ch);
        }
    }
};

} // namespace

const Json* Json::get(std::string_view key) const {
    const Obj* o = std::get_if<Obj>(this);
    if (o == nullptr) {
        return nullptr;
    }
    for (const auto& [k, v] : o->_0) {
        if (k == key) {
            return &v;
        }
    }
    return nullptr;
}

std::optional<std::string_view> Json::str() const {
    const Str* s = std::get_if<Str>(this);
    if (s == nullptr) {
        return std::nullopt;
    }
    return std::string_view(s->_0);
}

std::span<const Json> Json::items() const {
    const Arr* a = std::get_if<Arr>(this);
    if (a == nullptr) {
        return {};
    }
    return a->_0;
}

std::optional<Json> parse(std::string_view text) {
    Parser p{text, 0};
    auto v = p.value(0);
    if (!v) {
        return std::nullopt;
    }
    p.ws();
    if (p.i != p.s.size()) {
        return std::nullopt;
    }
    return v;
}

} // namespace update::json

#ifdef WHISKER_TESTS
#include "test.hpp"

using update::json::Json;
using update::json::parse;

TEST(reads_nested_values) {
    const Json j = util::must(parse(R"( {"a": [1, -2.5e3, true, null], "b": {"c": "x\"yé\n"}} )"));
    CHECK_EQ(util::must(j.get("a")).items().size(), size_t{4});
    const Json* b = j.get("b");
    const Json* c = b != nullptr ? b->get("c") : nullptr;
    CHECK(c != nullptr && c->str() == std::optional<std::string_view>("x\"y\xC3\xA9\n"));
    CHECK(j.get("missing") == nullptr);
}

TEST(surrogate_pairs_decode) {
    CHECK(parse(R"("😀")") == std::optional<Json>(update::json::Str{"\xF0\x9F\x98\x80"}));
    CHECK(parse(R"("\ud83d")") == std::nullopt);
    CHECK(parse(R"("\ude00")") == std::nullopt);
}

TEST(hostile_input_is_refused) {
    const std::string_view bad[] = {
        "", "{", "[1,", R"({"a" 1})", R"({"a":1,})", "[1 2]", "tru", "\"abc", "\"a\x01"
                                                                             "b\"",
        R"("\x")", R"("\u12")", R"("\u+123")", "1 2", "{}x", "--1", "\"\\", "[", "nul",
    };
    for (std::string_view s : bad) {
        if (parse(s) != std::nullopt) {
            ::test::fail(__FILE__, __LINE__, std::string(s).c_str());
        }
    }
    const std::string deep = std::string(10'000, '[') + std::string(10'000, ']');
    CHECK(parse(deep) == std::nullopt);
}

TEST(every_prefix_is_safe) {
    const std::string_view text = R"({"version":"0.9.1","assets":{"windows-x86_64":{"url":"https://x/y","sha256":"ab"}},"n":[1,2.0,"é"]})";
    for (size_t i = 0; i < text.size(); i++) {
        (void)parse(text.substr(0, i));
    }
    CHECK(parse(text).has_value());
}
#endif
