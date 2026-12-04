// Parser of the catalogue file `data/mice.toml` (format: see the
// `devices` module doc). Hand-written, no crates; it never panics and
// every error names its 1-based line.
//
//     text ──lines──> blocks [[brand]] / [[mouse]] ──keys──> records
#include "devices/data.hpp"

#include <array>
#include <charconv>
#include <limits>
#include <tuple>

#include "devices/internal.hpp"
#include "util.hpp"

namespace devices::data {

namespace {

using i18n::T;

constexpr std::string_view BRAND_HEADER = "[[brand]]";
constexpr std::string_view MOUSE_HEADER = "[[mouse]]";
constexpr std::string_view HEX_PREFIX = "0x";
// `dpi = 100..26000 step 50`.
constexpr std::string_view RANGE_SEP = "..";
constexpr std::string_view STEP_WORD = "step";
constexpr std::string_view BOM = "\xEF\xBB\xBF";

template <class V>
using Table = std::span<const std::pair<std::string_view, V>>;

// Family words, e.g. `family = telink-m022`.
constexpr std::array<std::pair<std::string_view, Family>, 11> FAMILIES = {{
    {"telink-m022", Family::TelinkM022},
    {"hidpp", Family::Hidpp},
    {"razer", Family::Razer},
    {"eternico", Family::Eternico},
    {"sinowealth", Family::Sinowealth},
    {"steelseries", Family::SteelSeries},
    {"oemhid", Family::OemHid},
    {"roccat", Family::Roccat},
    {"corsair", Family::Corsair},
    {"asus", Family::Asus},
    {"none", Family::NoDriver},
}};

constexpr std::array<std::pair<std::string_view, Support>, 4> SUPPORTS = {{
    {"full", Support::Full},
    {"experimental", Support::Experimental},
    {"partial", Support::Partial},
    {"stats-only", Support::StatsOnly},
}};

constexpr std::array<std::pair<std::string_view, Link>, 2> LINKS = {{{"receiver", Link::Receiver}, {"cable", Link::Cable}}};

// Translated group names, e.g. `label = oem`.
constexpr std::array<std::pair<std::string_view, T>, 1> LABELS = {{{"oem", T::BrandOem}}};

constexpr std::array<std::pair<std::string_view, bool>, 2> BOOLS = {{{"true", true}, {"false", false}}};

constexpr std::array<std::pair<std::string_view, Hand>, 4> HANDS = {{
    {"right", Hand::Right},
    {"ambi", Hand::Ambi},
    {"left", Hand::Left},
    {"vertical", Hand::Vertical},
}};
// `layout = plain`: nothing beside the main buttons and the wheel.
constexpr std::string_view PLAIN_WORD = "plain";
// More buttons of one kind than any mouse has: a typo.
constexpr uint8_t MAX_PART = 20;

enum class Kind {
    Brand,
    Mouse,
};

// `key = value` at a line.
struct Field {
    std::string_view key;
    std::string_view value;
    size_t line = 0;
};

struct Block {
    Kind kind = Kind::Brand;
    size_t line = 0;
    std::vector<Field> fields;
};

template <class V>
using Res = std::expected<V, std::string>;

ParseError fail(size_t line, std::string msg) {
    return ParseError{line, std::move(msg)};
}

// ---- text helpers (Rust `str` methods) --------------------------------------

// Rust `char::is_whitespace` (Unicode White_Space).
bool is_space(char32_t c) {
    return (c >= 0x09 && c <= 0x0D) || c == 0x20 || c == 0x85 || c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) ||
           c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000;
}

// Length of the white-space character at the start of `s`, 0 if none.
size_t space_at(std::string_view s) {
    if (s.empty()) {
        return 0;
    }
    size_t i = 0;
    const char32_t c = utf8::next(s, i);
    return is_space(c) ? i : 0;
}

// Length of the white-space character at the end of `s`, 0 if none.
size_t space_before_end(std::string_view s) {
    // A UTF-8 character is at most 4 bytes; find where the last one starts.
    for (size_t len = 1; len <= 4 && len <= s.size(); len++) {
        const uint8_t b = static_cast<uint8_t>(s[s.size() - len]);
        if ((b & 0xC0) == 0x80) {
            continue;
        }
        const std::string_view last = s.substr(s.size() - len);
        size_t i = 0;
        const char32_t c = utf8::next(last, i);
        return i == len && is_space(c) ? len : 0;
    }
    return 0;
}

// Rust `str::trim`.
std::string_view trim(std::string_view s) {
    while (const size_t n = space_at(s)) {
        s.remove_prefix(n);
    }
    while (const size_t n = space_before_end(s)) {
        s.remove_suffix(n);
    }
    return s;
}

// Rust `str::split_whitespace`.
std::vector<std::string_view> split_ws(std::string_view s) {
    std::vector<std::string_view> out;
    size_t i = 0;
    size_t start = 0;
    bool in_word = false;
    while (i < s.size()) {
        const size_t at = i;
        const char32_t c = utf8::next(s, i);
        if (is_space(c)) {
            if (in_word) {
                out.push_back(s.substr(start, at - start));
            }
            in_word = false;
            continue;
        }
        if (!in_word) {
            start = at;
            in_word = true;
        }
    }
    if (in_word) {
        out.push_back(s.substr(start));
    }
    return out;
}

// Rust `str::lines`: split at `\n`, a trailing `\r` dropped, no last empty line.
std::vector<std::string_view> lines(std::string_view s) {
    std::vector<std::string_view> out;
    while (!s.empty()) {
        const size_t at = s.find('\n');
        std::string_view line = s.substr(0, at);
        s = at == std::string_view::npos ? std::string_view{} : s.substr(at + 1);
        if (line.ends_with('\r')) {
            line.remove_suffix(1);
        }
        out.push_back(line);
    }
    return out;
}

// Rust `str::split_once`.
std::optional<std::pair<std::string_view, std::string_view>> split_once(std::string_view s, std::string_view sep) {
    const size_t at = s.find(sep);
    if (at == std::string_view::npos) {
        return std::nullopt;
    }
    return std::pair{s.substr(0, at), s.substr(at + sep.size())};
}

// ---- blocks -------------------------------------------------------------------

// Text before a `#` that is not inside quotes.
std::string_view strip_comment(std::string_view s) {
    bool quoted = false;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '"') {
            quoted = !quoted;
        } else if (s[i] == '#' && !quoted) {
            return s.substr(0, i);
        }
    }
    return s;
}

// Splits the text into blocks of fields; comments and blank lines go.
std::expected<std::vector<Block>, ParseError> blocks(std::string_view src) {
    src = util::strip_prefix(src, BOM).value_or(src);
    std::vector<Block> out;
    const std::vector<std::string_view> all = lines(src);
    for (size_t i = 0; i < all.size(); i++) {
        const size_t line = i + 1;
        const std::string_view text = trim(strip_comment(all[i]));
        if (text.empty()) {
            continue;
        }

        if (text.starts_with('[')) {
            Kind kind = Kind::Brand;
            if (text == BRAND_HEADER) {
                kind = Kind::Brand;
            } else if (text == MOUSE_HEADER) {
                kind = Kind::Mouse;
            } else {
                return std::unexpected(fail(line, "unknown block " + std::string(text)));
            }
            out.push_back(Block{kind, line, {}});
            continue;
        }

        const auto kv = split_once(text, "=");
        if (!kv) {
            return std::unexpected(fail(line, "expected key = value"));
        }
        if (out.empty()) {
            return std::unexpected(fail(line, "key outside a [[brand]] or [[mouse]] block"));
        }
        Block& block = out.back();
        const std::string_view key = trim(kv->first);
        const std::string_view value = trim(kv->second);
        if (value.empty()) {
            return std::unexpected(fail(line, std::string(key) + " has no value"));
        }
        if (std::ranges::any_of(block.fields, [&](const Field& f) { return f.key == key; })) {
            return std::unexpected(fail(line, "duplicate key " + std::string(key)));
        }
        block.fields.push_back(Field{key, value, line});
    }
    return out;
}

// ---- values -----------------------------------------------------------------

// `"White Shark"` -> `White Shark`; no escapes, no inner quotes.
Res<std::string_view> string(std::string_view v) {
    if (v.size() >= 2 && v.front() == '"' && v.back() == '"') {
        const std::string_view s = v.substr(1, v.size() - 2);
        if (s.find('"') == std::string_view::npos) {
            return s;
        }
    }
    return std::unexpected("expected \"text\", got " + std::string(v));
}

// Bare id word: letters, digits, `-`, `_`.
Res<std::string_view> word(std::string_view v) {
    const auto ok = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_'; };
    if (std::ranges::all_of(v, ok)) {
        return v;
    }
    return std::unexpected("expected a bare word, got " + std::string(v));
}

// Value of a bare word in a fixed table, e.g. `stats-only`.
template <class V>
Res<V> lookup(Table<V> table, std::string_view v) {
    for (const auto& [w, val] : table) {
        if (w == v) {
            return val;
        }
    }
    std::string known;
    for (const auto& [w, val] : table) {
        if (!known.empty()) {
            known += ", ";
        }
        known += w;
    }
    return std::unexpected("unknown value " + std::string(v) + " (known: " + known + ")");
}

// Rust `u64::from_str_radix`: one optional `+`, then at least one digit.
std::optional<uint64_t> parse_u64(std::string_view s, int radix) {
    if (s.starts_with('+')) {
        s.remove_prefix(1);
    }
    if (s.empty()) {
        return std::nullopt;
    }
    uint64_t n = 0;
    const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), n, radix);
    if (ec != std::errc{} || ptr != s.data() + s.size()) {
        return std::nullopt;
    }
    return n;
}

// Decimal or `0x` hex number that fits `N`, e.g. `0x5B2F`, `26000`.
template <class N>
Res<N> int_(std::string_view v) {
    constexpr int HEX = 16;
    constexpr int DEC = 10;
    const auto hex = util::strip_prefix(v, HEX_PREFIX);
    const auto n = hex ? parse_u64(*hex, HEX) : parse_u64(v, DEC);
    if (!n) {
        return std::unexpected("bad number " + std::string(v));
    }
    if (*n > std::numeric_limits<N>::max()) {
        return std::unexpected("number " + std::string(v) + " out of range");
    }
    return static_cast<N>(*n);
}

// Comma list, each item parsed by `item`; no empty items.
template <class V>
Res<std::vector<V>> list(std::string_view v, Res<V> (*item)(std::string_view)) {
    std::vector<V> out;
    for (std::string_view raw : util::split(v, ',')) {
        const std::string_view part = trim(raw);
        if (part.empty()) {
            return std::unexpected(std::string("empty list item"));
        }
        auto r = item(part);
        if (!r) {
            return std::unexpected(std::move(r.error()));
        }
        out.push_back(std::move(*r));
    }
    return out;
}

using Pid = std::pair<uint16_t, std::optional<Link>>;

// `0x5B2F` or `0x5B2F receiver`.
Res<Pid> pid(std::string_view v) {
    const std::vector<std::string_view> words = split_ws(v);
    const auto id = int_<uint16_t>(words.empty() ? std::string_view{} : words[0]);
    if (!id) {
        return std::unexpected(id.error());
    }
    std::optional<Link> link;
    if (words.size() > 1) {
        const auto l = lookup<Link>(LINKS, words[1]);
        if (!l) {
            return std::unexpected(l.error());
        }
        link = *l;
    }
    if (words.size() > 2) {
        return std::unexpected("expected product id and link, got " + std::string(v));
    }
    return Pid{*id, link};
}

// `100..26000 step 50`, or a list `400, 800, 1600`.
// More slider positions than any mouse has: a typo, not a range.
constexpr uint32_t MAX_DPI_VALUES = 10'000;

Res<drivers::DpiRange> dpi(std::string_view v) {
    const auto range = split_once(v, RANGE_SEP);
    if (!range) {
        auto values = list<uint32_t>(v, int_<uint32_t>);
        if (!values) {
            return std::unexpected(std::move(values.error()));
        }
        return drivers::dpi_range::List{std::move(*values)};
    }
    const std::vector<std::string_view> words = split_ws(range->second);
    if (words.size() != 3 || words[1] != STEP_WORD) {
        return std::unexpected("expected min..max step n, got " + std::string(v));
    }

    const auto min = int_<uint32_t>(trim(range->first));
    if (!min) {
        return std::unexpected(min.error());
    }
    const auto max = int_<uint32_t>(words[0]);
    if (!max) {
        return std::unexpected(max.error());
    }
    const auto step = int_<uint32_t>(words[2]);
    if (!step) {
        return std::unexpected(step.error());
    }
    if (*min > *max || *step == 0) {
        return std::unexpected("empty range " + std::string(v));
    }
    if ((*max - *min) / *step > MAX_DPI_VALUES) {
        return std::unexpected("too many DPI values in " + std::string(v));
    }
    return drivers::dpi_range::Steps{*min, *max, *step};
}

// ---- records ----------------------------------------------------------------

// Stores `r` in `out`, or the error at the field's line as "key: msg".
template <class V, class O>
std::optional<ParseError> take(const Field& f, Res<V> r, O& out) {
    if (!r) {
        return fail(f.line, std::string(f.key) + ": " + r.error());
    }
    out = std::move(*r);
    return std::nullopt;
}

std::expected<BrandRec, ParseError> brand(const Block& block) {
    std::optional<std::string_view> id;
    std::optional<std::string_view> name;
    std::optional<T> label;
    bool in_names = false;
    std::optional<Family> family;
    std::optional<uint16_t> auto_;
    std::vector<std::string_view> verified;
    std::vector<uint16_t> receivers;

    for (const Field& f : block.fields) {
        const std::string_view v = f.value;
        std::optional<ParseError> e;
        if (f.key == "id") {
            e = take(f, word(v), id);
        } else if (f.key == "name") {
            e = take(f, string(v), name);
        } else if (f.key == "label") {
            e = take(f, lookup<T>(LABELS, v), label);
        } else if (f.key == "in_names") {
            e = take(f, lookup<bool>(BOOLS, v), in_names);
        } else if (f.key == "family") {
            e = take(f, lookup<Family>(FAMILIES, v), family);
        } else if (f.key == "auto") {
            e = take(f, int_<uint16_t>(v), auto_);
        } else if (f.key == "verified") {
            e = take(f, list<std::string_view>(v, string), verified);
        } else if (f.key == "receivers") {
            e = take(f, list<uint16_t>(v, int_<uint16_t>), receivers);
        } else {
            return std::unexpected(fail(f.line, "unknown brand key " + std::string(f.key)));
        }
        if (e) {
            return std::unexpected(std::move(*e));
        }
    }

    const auto missing = [&](std::string_view key) { return std::unexpected(fail(block.line, "[[brand]] without " + std::string(key))); };
    if (!id) {
        return missing("id");
    }
    if (!family) {
        return missing("family");
    }
    if (!name && !label) {
        return missing("name or label");
    }
    // Receivers are products of the auto entry's vendor.
    if (!auto_ && !receivers.empty()) {
        return missing("auto (receivers need it)");
    }
    return BrandRec{*id, name.value_or(""), label, in_names, *family, auto_, std::move(verified), std::move(receivers)};
}

std::expected<MouseRec, ParseError> mouse(const Block& block) {
    std::optional<std::string_view> brand;
    std::optional<std::string_view> model;
    std::optional<uint16_t> vid;
    std::optional<Support> support;
    std::optional<Layout> places;
    std::optional<std::pair<Hand, size_t>> hand;
    MouseRec m;

    for (const Field& f : block.fields) {
        const std::string_view v = f.value;
        std::optional<ParseError> e;
        if (f.key == "brand") {
            e = take(f, word(v), brand);
        } else if (f.key == "model") {
            e = take(f, string(v), model);
        } else if (f.key == "vid") {
            e = take(f, int_<uint16_t>(v), vid);
        } else if (f.key == "pids") {
            e = take(f, list<Pid>(v, pid), m.pids);
        } else if (f.key == "family") {
            e = take(f, lookup<Family>(FAMILIES, v), m.family);
        } else if (f.key == "support") {
            e = take(f, lookup<Support>(SUPPORTS, v), support);
        } else if (f.key == "dpi") {
            e = take(f, dpi(v), m.dpi);
        } else if (f.key == "rates") {
            e = take(f, list<uint32_t>(v, int_<uint32_t>), m.rates);
        } else if (f.key == "stage_dpi") {
            e = take(f, list<uint32_t>(v, int_<uint32_t>), m.stage_dpi);
        } else if (f.key == "buttons") {
            e = take(f, int_<uint8_t>(v), m.buttons);
        } else if (f.key == "layout") {
            e = take(f, layout(v), places);
        } else if (f.key == "hand") {
            e = take(f, lookup<Hand>(HANDS, v).transform([&](Hand h) { return std::pair{h, f.line}; }), hand);
        } else {
            return std::unexpected(fail(f.line, "unknown mouse key " + std::string(f.key)));
        }
        if (e) {
            return std::unexpected(std::move(*e));
        }
    }

    const auto missing = [&](std::string_view key) { return std::unexpected(fail(block.line, "[[mouse]] without " + std::string(key))); };
    if (!brand) {
        return missing("brand");
    }
    m.brand = *brand;
    if (!model) {
        return missing("model");
    }
    m.model = *model;
    if (!vid) {
        return missing("vid");
    }
    m.vid = *vid;
    if (!support) {
        return missing("support");
    }
    m.support = *support;

    // The hand belongs to a layout: alone it draws nothing.
    if (places) {
        Layout l = *places;
        if (hand) {
            l.hand = hand->first;
        }
        m.layout = l;
    } else if (hand) {
        return std::unexpected(fail(hand->second, "hand without layout"));
    }
    return m;
}

// The brand must be declared above; one model name once per brand; no
// shared receiver as a model's own id (it would name the wrong mouse).
std::optional<ParseError> check_mouse(const Data& data, const MouseRec& m, size_t line) {
    const auto b = std::ranges::find_if(data.brands, [&](const BrandRec& r) { return r.id == m.brand; });
    if (b == data.brands.end()) {
        return fail(line, "brand " + std::string(m.brand) + " is not declared above");
    }
    for (const auto& [p, link] : m.pids) {
        if (b->auto_ == m.vid && std::ranges::find(b->receivers, p) != b->receivers.end()) {
            return fail(line, util::format("%.*s%04X is a shared receiver of %.*s", static_cast<int>(HEX_PREFIX.size()), HEX_PREFIX.data(), p,
                                           static_cast<int>(m.brand.size()), m.brand.data()));
        }
    }
    const std::string id = slug(m.model);
    if (id.empty()) {
        return fail(line, "model name has no letters or digits");
    }
    if (std::ranges::any_of(data.mice, [&](const MouseRec& o) { return o.brand == m.brand && slug(o.model) == id; })) {
        return fail(line, "duplicate model " + std::string(m.brand) + "/" + id);
    }
    return std::nullopt;
}

} // namespace

// `left 2, top 1, tilt`: counted parts with their number, the others
// as bare words; `plain` alone for none.
std::expected<Layout, std::string> layout(std::string_view v) {
    Layout l = devices::layout::PLAIN;
    if (v == PLAIN_WORD) {
        return l;
    }
    const auto parts = list<std::string_view>(v, [](std::string_view p) -> Res<std::string_view> { return p; });
    if (!parts) {
        return std::unexpected(parts.error());
    }
    std::vector<std::string_view> seen;
    for (const std::string_view part : *parts) {
        const std::vector<std::string_view> words = split_ws(part);
        const std::string_view name = words.empty() ? std::string_view{} : words[0];
        const std::optional<std::string_view> number = words.size() > 1 ? std::optional(words[1]) : std::nullopt;
        if (words.size() > 2 || std::ranges::find(seen, name) != seen.end()) {
            return std::unexpected("bad or repeated layout part " + std::string(part));
        }
        seen.push_back(name);

        const auto count = [&]() -> Res<uint8_t> {
            if (!number) {
                return std::unexpected(std::string(name) + " needs a number");
            }
            const Res<uint8_t> n = int_<uint8_t>(*number);
            if (!n) {
                return n;
            }
            if (*n == 0 || *n > MAX_PART) {
                return std::unexpected(util::format("%.*s %u out of range", static_cast<int>(name.size()), name.data(), unsigned{*n}));
            }
            return n;
        };
        const auto flag = [&]() -> Res<bool> {
            if (number) {
                return std::unexpected(std::string(name) + " takes no number");
            }
            return true;
        };
        std::optional<std::string> e;
        const auto set = [&]<class V>(Res<V> r, V& out) {
            if (!r) {
                e = std::move(r.error());
                return;
            }
            out = *r;
        };
        if (name == "left") {
            set(count(), l.left);
        } else if (name == "right") {
            set(count(), l.right);
        } else if (name == "top") {
            set(count(), l.top);
        } else if (name == "edge") {
            set(count(), l.edge);
        } else if (name == "grid") {
            set(count(), l.grid);
        } else if (name == "tilt") {
            set(flag(), l.tilt);
        } else if (name == "thumbwheel") {
            set(flag(), l.thumb_wheel);
        } else if (name == "sniper") {
            set(flag(), l.sniper);
        } else {
            return std::unexpected("unknown layout part " + std::string(part));
        }
        if (e) {
            return std::unexpected(std::move(*e));
        }
    }
    return l;
}

std::string ParseError::to_string() const {
    return "line " + std::to_string(line) + ": " + msg;
}

std::expected<Data, ParseError> parse(std::string_view src) {
    Data data;
    auto all = blocks(src);
    if (!all) {
        return std::unexpected(std::move(all.error()));
    }
    for (const Block& block : *all) {
        if (block.kind == Kind::Brand) {
            auto b = brand(block);
            if (!b) {
                return std::unexpected(std::move(b.error()));
            }
            if (std::ranges::any_of(data.brands, [&](const BrandRec& o) { return o.id == b->id; })) {
                return std::unexpected(fail(block.line, "duplicate brand " + std::string(b->id)));
            }
            data.brands.push_back(std::move(*b));
            continue;
        }

        auto m = mouse(block);
        if (!m) {
            return std::unexpected(std::move(m.error()));
        }
        if (auto e = check_mouse(data, *m, block.line)) {
            return std::unexpected(std::move(*e));
        }
        data.mice.push_back(std::move(*m));
    }
    return data;
}

} // namespace devices::data

#ifdef WHISKER_TESTS
#include "test.hpp"

namespace devices::data {
namespace {

constexpr std::string_view GOOD = R"(
# comment
[[brand]]
id = acme        # trailing comment
name = "Acme #1"
family = asus
auto = 0x0B05
receivers = 0xC52B, 50504

[[mouse]]
brand = acme
model = "Rocket"
vid = 0x0B05
pids = 0x1A18 receiver, 6680 cable, 0x1A1B
support = experimental
dpi = 100..36000 step 100
rates = 125, 1000
stage_dpi = 400, 800
buttons = 14
layout = left 2, grid 12, tilt
hand = left

[[mouse]]
brand = acme
model = "Anvil"
vid = 1
family = none
support = stats-only
dpi = 400, 800
)";

TEST(layout_is_a_list_of_parts) {
    const auto l = layout("left 2, top 1, edge 2, grid 12, tilt, thumbwheel, sniper");
    CHECK(l.has_value());
    if (!l) {
        return;
    }
    CHECK((std::tuple{l->left, l->right, l->top, l->edge, l->grid} == std::tuple<uint8_t, uint8_t, uint8_t, uint8_t, uint8_t>{2, 0, 1, 2, 12}));
    CHECK(l->tilt && l->thumb_wheel && l->sniper);
    CHECK((layout("plain") == std::expected<Layout, std::string>(devices::layout::PLAIN)));
    for (const std::string_view bad : {"left", "left 0", "left 99", "tilt 2", "left 2, left 3", "wings 2", "left 2 3", "plain, tilt"}) {
        CHECK(!layout(bad).has_value());
    }
    // The hand comes with a layout, never alone.
    const auto data = parse(GOOD);
    CHECK(data.has_value());
    if (!data || data->mice.size() < 2) {
        return;
    }
    const std::optional<Layout> first = data->mice[0].layout;
    CHECK((first.transform([](const Layout& x) { return std::pair{x.grid, x.hand}; }) == std::optional(std::pair{uint8_t{12}, Hand::Left})));
    CHECK(data->mice[1].layout == std::nullopt);
    std::string without(GOOD);
    const std::string_view line = "layout = left 2, grid 12, tilt\n";
    without.erase(without.find(line), line.size());
    const auto r = parse(without);
    CHECK((r ? std::optional<size_t>{} : std::optional(r.error().line)) == std::optional<size_t>(20));
}

size_t line_of(std::string_view src) {
    const auto r = parse(src);
    return r ? 0 : r.error().line;
}

TEST(parses_good_input) {
    const auto r = parse(GOOD);
    CHECK(r.has_value());
    if (!r || r->brands.empty() || r->mice.size() < 2) {
        return;
    }
    const Data& d = *r;
    const BrandRec& b = d.brands[0];
    CHECK_EQ(b.id, "acme");
    CHECK_EQ(b.name, "Acme #1");
    CHECK(b.family == Family::Asus);
    CHECK(b.auto_ == std::optional<uint16_t>(uint16_t{0x0B05}));
    CHECK_EQ(b.in_names, false);
    CHECK((b.receivers == std::vector<uint16_t>{0xC52B, 0xC548}));

    const MouseRec& m = d.mice[0];
    CHECK_EQ(m.brand, "acme");
    CHECK_EQ(m.model, "Rocket");
    CHECK_EQ(m.vid, uint16_t{0x0B05});
    CHECK(m.support == Support::Experimental);
    CHECK((m.pids == std::vector<Pid>{{uint16_t{0x1A18}, Link::Receiver}, {uint16_t{0x1A18}, Link::Cable}, {uint16_t{0x1A1B}, std::nullopt}}));
    CHECK(m.dpi == std::optional<drivers::DpiRange>(drivers::dpi_range::Steps{100, 36000, 100}));
    CHECK((m.rates == std::vector<uint32_t>{125, 1000}));
    CHECK((m.stage_dpi == std::vector<uint32_t>{400, 800}));
    CHECK(m.buttons == std::optional<uint8_t>(uint8_t{14}));

    const MouseRec& n = d.mice[1];
    CHECK(n.family == std::optional(Family::NoDriver));
    CHECK(n.support == Support::StatsOnly);
    CHECK_EQ(n.pids.size(), size_t{0});
    CHECK(n.dpi == std::optional<drivers::DpiRange>(drivers::dpi_range::List{{400, 800}}));
}

TEST(empty_input_is_empty) {
    for (std::string_view src : {"", "\n\n", "# only a comment\n", "\xEF\xBB\xBF"}) {
        const auto d = parse(src);
        CHECK(d.has_value() && d->brands.empty() && d->mice.empty());
    }
}

TEST(bad_input_names_the_line) {
    const std::string brand = "[[brand]]\nid = a\nname = \"A\"\nfamily = asus\n";
    const auto mouse = [&](std::string_view extra) { return brand + "[[mouse]]\nbrand = a\nmodel = \"M\"\nvid = 1\nsupport = full\n" + std::string(extra); };

    // Truncated block: required keys missing, reported at its header.
    CHECK_EQ(line_of("[[brand]]\nid = a\n"), size_t{1});
    CHECK_EQ(line_of(brand + "[[mouse]]\nbrand = a\n"), size_t{5});

    // Bad values and keys at their own line (line 10 = first extra).
    CHECK_EQ(line_of(mouse("vid2 = 1")), size_t{10});
    CHECK_EQ(line_of(mouse("buttons = 300")), size_t{10});
    CHECK_EQ(line_of(mouse("pids = 0xZZ")), size_t{10});
    CHECK_EQ(line_of(mouse("pids = 0x10, ,0x11")), size_t{10});
    CHECK_EQ(line_of(mouse("pids = 0x10 dongle")), size_t{10});
    CHECK_EQ(line_of(mouse("dpi = 900..100 step 50")), size_t{10});
    CHECK_EQ(line_of(mouse("dpi = 100..900 by 50")), size_t{10});
    CHECK_EQ(line_of(mouse("family = quantum")), size_t{10});
    CHECK_EQ(line_of(mouse("support = maybe")), size_t{10});
    CHECK_EQ(line_of(mouse("rates = 99999999999999999999999")), size_t{10});
    CHECK_EQ(line_of(mouse("support = full")), size_t{10});
    CHECK_EQ(line_of(mouse("[[mouse]]\nbrand = a\nmodel = \"M\"\nvid = 1\nsupport = full")), size_t{10});

    // Structure.
    CHECK_EQ(line_of("id = a"), size_t{1});
    CHECK_EQ(line_of("\n[[brands]]"), size_t{2});
    CHECK_EQ(line_of(brand + "name"), size_t{5});
    CHECK_EQ(line_of(brand + "[[mouse]]\nbrand = b\nmodel = \"M\"\nvid = 1\nsupport = full"), size_t{5});
    CHECK_EQ(line_of("[[brand]]\nid = a\nname = \"unterminated\nfamily = asus"), size_t{3});
    CHECK_EQ(line_of("[[brand]]\nid = a b\n"), size_t{2});
}

TEST(shared_receivers_are_checked) {
    const std::string brand = "[[brand]]\nid = a\nname = \"A\"\nfamily = hidpp\nauto = 0x046D\nreceivers = 0xC52B\n";
    const auto mouse = [&](std::string_view vid, std::string_view pids) {
        return brand + "[[mouse]]\nbrand = a\nmodel = \"M\"\nvid = " + std::string(vid) + "\npids = " + std::string(pids) + "\nsupport = full\n";
    };
    CHECK(parse(mouse("0x046D", "0xC08B cable")).has_value());

    // Bad list item at its line; receivers belong to the auto vendor.
    CHECK_EQ(line_of("[[brand]]\nid = a\nname = \"A\"\nfamily = hidpp\nauto = 1\nreceivers = 0xC52B, x\n"), size_t{6});
    CHECK_EQ(line_of("[[brand]]\nid = a\nname = \"A\"\nfamily = hidpp\nreceivers = 0xC52B\n"), size_t{1});

    // A model never claims a shared receiver: the paired mouse is unknown.
    CHECK_EQ(line_of(mouse("0x046D", "0xC08B, 0xC52B receiver")), size_t{7});
    // Another vendor's product id may be equal.
    CHECK(parse(mouse("0x1532", "0xC52B")).has_value());
}

TEST(garbage_never_panics) {
    std::string bytes;
    for (uint32_t i = 0; i < 4096; i++) {
        bytes.push_back(static_cast<char>(static_cast<uint8_t>((i * 2654435761u) >> 13)));
    }
    // Rust `String::from_utf8_lossy` (here one U+FFFD per bad byte).
    const std::string text = utf8::encode(utf8::chars(bytes));
    CHECK(!parse(text).has_value());

    // Every prefix of a good file: parses or reports a line in range.
    const size_t count = lines(GOOD).size();
    for (size_t end = 0; end < GOOD.size(); end++) {
        const auto r = parse(GOOD.substr(0, end));
        if (!r && !(r.error().line >= 1 && r.error().line <= count)) {
            ::test::fail(__FILE__, __LINE__, r.error().to_string().c_str());
        }
    }
    for (std::string_view src : {"=", "[[mouse]]\n=", "[[brand]]\nname = \"", "[[brand]]\nname = \"\"\"", "[[mouse]]\ndpi = ..", "[[mouse]]\ndpi = 1.. step"}) {
        if (parse(src).has_value()) {
            ::test::fail(__FILE__, __LINE__, std::string(src).c_str());
        }
    }
}

} // namespace
} // namespace devices::data
#endif
