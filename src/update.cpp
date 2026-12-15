// Update service: asks the release channel for a newer version,
// downloads it, verifies its SHA-256 and swaps it in for the running exe.
// The app's only network traffic: plain HTTPS GETs with a generic
// `Whisker/<version>` User-Agent, nothing about the user or the mouse.
// See update.hpp for the channels and the manifest format.
#include "update.hpp"

#include "edition.hpp"
#include "platform/platform.hpp"
#include "update/json.hpp"
#include "update/sha256.hpp"
#include "update/sig.hpp"
#include "util.hpp"

#include <charconv>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <thread>

namespace update {

namespace {

namespace fs = std::filesystem;
using json::Json;

constexpr std::string_view MANIFEST_URL = "https://dl.emlynix.com/whisker/stable/latest.json";
// The open app in the signed statement.
constexpr std::string_view PRODUCT = "whisker";
constexpr std::string_view GITHUB_URL = "https://api.github.com/repos/Emlynix/whisker/releases/latest";
constexpr std::string_view AGENT = "Whisker/" WHISKER_VERSION;

constexpr size_t JSON_MAX = 64 * 1024;
constexpr size_t BINARY_MAX = 20 * 1024 * 1024;
constexpr std::chrono::milliseconds JSON_TIMEOUT{20'000};
constexpr std::chrono::milliseconds BINARY_TIMEOUT{180'000};
constexpr size_t MAX_REDIRECTS = 5;
// Changelog characters kept; the dialog shows fewer.
constexpr size_t NOTES_MAX = 4000;
// `YYYY-MM-DD`.
constexpr size_t DATE_LEN = 10;
constexpr std::string_view DIGEST_PREFIX = "sha256:";
// GitHub asset holding the signature of `<asset>`.
constexpr std::string_view SIG_SUFFIX = ".sig";

constexpr uint16_t HTTP_OK = 200;
constexpr uint16_t HTTP_NOT_FOUND = 404;
constexpr std::array<uint16_t, 5> HTTP_REDIRECTS = {301, 302, 303, 307, 308};

// Hosts the manifests may come from (redirects included).
constexpr std::array<std::string_view, 3> MANIFEST_HOSTS = {"whisker.emlynix.com", "dl.emlynix.com", "api.github.com"};
// Hosts a binary may be downloaded from (redirects included):
// dl.emlynix.com mirrors the GitHub release files.
constexpr std::array<std::string_view, 4> DOWNLOAD_HOSTS = {
    "dl.emlynix.com", "github.com", "objects.githubusercontent.com", "release-assets.githubusercontent.com"};

// Suffixes of the files next to the exe during a swap.
constexpr std::string_view NEW_SUFFIX = ".new";
constexpr std::string_view OLD_SUFFIX = ".old";

// How this build is named in the channels.
struct Target {
    // Key under `assets` in latest.json.
    std::string_view key;
    // Asset name of a GitHub release.
    std::string_view asset;
};

#if defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))
constexpr std::optional<Target> TARGET = Target{"windows-x86_64", "whisker-windows-x86_64.exe"};
#elif defined(__linux__) && defined(__x86_64__)
constexpr std::optional<Target> TARGET = Target{"linux-x86_64", "whisker-linux-x86_64"};
#else
constexpr std::optional<Target> TARGET = std::nullopt;
#endif

bool is_digit(uint8_t b) {
    return b >= '0' && b <= '9';
}

bool is_alnum(uint8_t b) {
    return is_digit(b) || (b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z');
}

// ---- Version ----------------------------------------------------------------

// `"0.9.1"` or `"v0.9.1"`; pre-release suffixes and others are `None`.
std::optional<Version> parse_version(std::string_view s) {
    constexpr size_t MAX_DIGITS = 9;
    s = util::trim(s);
    s = util::strip_prefix(s, "v").value_or(s);

    Version out;
    const std::vector<std::string_view> parts = util::split(s, '.');
    if (parts.size() < out._0.size()) {
        return std::nullopt;
    }
    for (size_t i = 0; i < out._0.size(); i++) {
        const std::string_view p = parts[i];
        if (p.empty() || p.size() > MAX_DIGITS || !std::ranges::all_of(p, [](char b) { return is_digit(static_cast<uint8_t>(b)); })) {
            return std::nullopt;
        }
        const auto [ptr, ec] = std::from_chars(p.data(), p.data() + p.size(), out._0[i]);
        if (ec != std::errc{} || ptr != p.data() + p.size()) {
            return std::nullopt;
        }
    }
    if (parts.size() != out._0.size()) {
        return std::nullopt;
    }
    return out;
}

// This build; unreadable means "never older", so nothing is offered.
Version current_version() {
    constexpr uint32_t MAX = std::numeric_limits<uint32_t>::max();
    return parse_version(WHISKER_VERSION).value_or(Version{{MAX, MAX, MAX}});
}

// ---- Url --------------------------------------------------------------------

// `https://host/path?query`, port 443, no user info.
struct Url {
    std::string host;
    // Path and query, starts with `/`.
    std::string path;

    bool operator==(const Url&) const = default;
};

bool host_ok(std::string_view h) {
    for (std::string_view l : util::split(h, '.')) {
        if (l.empty() || !std::ranges::all_of(l, [](char b) { return is_alnum(static_cast<uint8_t>(b)) || b == '-'; })) {
            return false;
        }
    }
    return true;
}

// Rust `u8::is_ascii_graphic`: `!` to `~`.
bool is_graphic(uint8_t b) {
    return b >= 0x21 && b <= 0x7E;
}

std::optional<Url> parse_url(std::string_view s) {
    constexpr std::string_view SCHEME = "https://";
    if (s.size() < SCHEME.size() || util::ascii_lower(s.substr(0, SCHEME.size())) != SCHEME) {
        return std::nullopt;
    }
    const std::string_view rest = s.substr(SCHEME.size());
    const size_t end = std::min(rest.find_first_of("/?#"), rest.size());
    std::string host = util::ascii_lower(rest.substr(0, end));
    if (!host_ok(host)) {
        return std::nullopt;
    }

    // Fragments never reach the server.
    const std::string_view tail = util::split(rest.substr(end), '#')[0];
    std::string path = tail.starts_with('/') ? std::string(tail) : "/" + std::string(tail);
    // Printable ASCII only: no spaces, controls or backslashes.
    if (!std::ranges::all_of(path, [](char b) { return is_graphic(static_cast<uint8_t>(b)) && b != '\\'; })) {
        return std::nullopt;
    }
    return Url{std::move(host), std::move(path)};
}

// Target of a `Location` header: absolute, or a path on this host.
std::optional<Url> join(const Url& base, std::string_view location) {
    if (location.starts_with('/') && !location.starts_with("//")) {
        return parse_url("https://" + base.host + std::string(location));
    }
    return parse_url(location);
}

// ---- Purpose ----------------------------------------------------------------

// What a request is for; decides size, time and allowed hosts.
enum class Purpose {
    Manifest,
    Binary,
    // The `.sig` file of a binary: same hosts, tiny limit.
    Signature,
};

std::span<const std::string_view> hosts(Purpose p) {
    if (p == Purpose::Manifest) {
        return MANIFEST_HOSTS;
    }
    return DOWNLOAD_HOSTS;
}

bool allows(Purpose p, const Url& u) {
    return std::ranges::find(hosts(p), std::string_view(u.host)) != hosts(p).end();
}

// ---- Signature, Manifest ------------------------------------------------------

// Where the release key's signature of the file comes from.
namespace signature {
// latest.json: DER bytes (base64 in the file).
struct Inline {
    std::vector<uint8_t> _0;
    bool operator==(const Inline&) const = default;
};
// GitHub: the `<asset>.sig` file.
struct File {
    Url _0;
    bool operator==(const File&) const = default;
};
struct Missing {
    bool operator==(const Missing&) const = default;
};
} // namespace signature

struct Signature : std::variant<signature::Inline, signature::File, signature::Missing> {
    using variant::variant;
    bool operator==(const Signature&) const = default;
};

} // namespace

struct Asset {
    Url url;
    std::array<uint8_t, sha256::DIGEST_LEN> sha256{};
    Signature sig = signature::Missing{};

    bool operator==(const Asset&) const = default;
};

namespace {

// A release as one channel describes it.
struct Manifest {
    Version version;
    std::string date;
    std::string notes;
    // `None` when this platform's file is missing or malformed.
    std::optional<Asset> asset;

    bool operator==(const Manifest&) const = default;
};

// The newest release that is strictly newer than `current`, has a file
// for this platform and is dated within the source's last day.
//
//   until 2027-11-13:   1.2.0 (2028-01-05)  skipped
//                       1.1.0 (2027-10-01)  offered
//                       1.0.0 (2026-11-20)  older
Check pick(std::vector<Manifest> list, Version current, const Source& src) {
    // An undated release can't be shown to be within the day.
    const auto within = [&](const Manifest& m) { return !src.until || (!m.date.empty() && m.date <= *src.until); };
    // Rust `max_by_key`: the last of equal maxima wins.
    Manifest* newest = nullptr;
    for (Manifest& m : list) {
        if (!(m.version > current && m.asset && within(m))) {
            continue;
        }
        if (newest == nullptr || m.version >= newest->version) {
            newest = &m;
        }
    }

    if (newest == nullptr || !newest->asset) {
        return check_::Current{};
    }
    Manifest& m = *newest;
    return check_::Newer{Release{m.version, std::move(m.date), std::move(m.notes), std::make_shared<const Asset>(std::move(*m.asset)),
                                 src.product, src.key, src.dated}};
}

// GET with checked redirects; `None` on 404.
std::expected<std::optional<std::vector<uint8_t>>, Fail> fetch(const Url& start, Purpose purpose) {
    size_t limit = JSON_MAX;
    std::chrono::milliseconds timeout = JSON_TIMEOUT;
    if (purpose == Purpose::Binary) {
        limit = BINARY_MAX;
        timeout = BINARY_TIMEOUT;
    } else if (purpose == Purpose::Signature) {
        limit = sig::SIG_MAX;
    }

    Url url = start;
    for (size_t hop = 0; hop <= MAX_REDIRECTS; hop++) {
        if (!allows(purpose, url)) {
            return std::unexpected(Fail::Refused);
        }
        const platform::Fetch req{url.host, url.path, AGENT, limit, timeout};
        auto reply = platform::net::get(req);
        if (!reply) {
            return std::unexpected(reply.error() == platform::NetError::TooLarge ? Fail::Refused : Fail::Network);
        }

        const uint16_t s = reply->status;
        if (s == HTTP_OK) {
            return std::optional(std::move(reply->body));
        }
        if (s == HTTP_NOT_FOUND) {
            return std::optional<std::vector<uint8_t>>{};
        }
        if (std::ranges::find(HTTP_REDIRECTS, s) == HTTP_REDIRECTS.end()) {
            return std::unexpected(Fail::Network);
        }
        auto next = reply->location ? join(url, *reply->location) : std::nullopt;
        if (!next) {
            return std::unexpected(Fail::Refused);
        }
        url = std::move(*next);
    }
    return std::unexpected(Fail::Refused);
}

bool valid_utf8(std::string_view s);

template <class P>
std::expected<std::optional<std::vector<Manifest>>, Fail> read_manifest(std::string_view url, P parse) {
    const auto u = parse_url(url);
    if (!u) {
        return std::unexpected(Fail::Refused);
    }
    auto body = fetch(*u, Purpose::Manifest);
    if (!body) {
        return std::unexpected(body.error());
    }
    if (!*body) {
        return std::optional<std::vector<Manifest>>{};
    }
    const std::string_view text(reinterpret_cast<const char*>((*body)->data()), (*body)->size());
    if (!valid_utf8(text)) {
        return std::unexpected(Fail::Refused);
    }
    auto m = parse(text);
    if (!m) {
        return std::unexpected(Fail::Refused);
    }
    return std::optional(std::move(*m));
}

// Rust `std::str::from_utf8(..).is_ok()`: `json::parse` checks its strings,
// but a body that is not UTF-8 is refused before parsing, as in Rust.
bool valid_utf8(std::string_view s) {
    for (size_t i = 0; i < s.size();) {
        const uint8_t b0 = static_cast<uint8_t>(s[i]);
        if (b0 < 0x80) {
            i += 1;
            continue;
        }
        const size_t len = (b0 & 0xE0) == 0xC0 ? 2 : (b0 & 0xF0) == 0xE0 ? 3 : (b0 & 0xF8) == 0xF0 ? 4 : 0;
        if (len == 0 || len > s.size() - i) {
            return false;
        }
        uint32_t cp = b0 & (0xFFu >> (len + 1));
        for (size_t k = 1; k < len; k++) {
            const uint8_t b = static_cast<uint8_t>(s[i + k]);
            if ((b & 0xC0) != 0x80) {
                return false;
            }
            cp = cp << 6 | (b & 0x3Fu);
        }
        constexpr std::array<uint32_t, 5> MIN = {0, 0, 0x80, 0x800, 0x10000};
        if (cp < MIN[len] || cp > 0x10FFFF || (cp >= 0xD800 && cp < 0xE000)) {
            return false;
        }
        i += len;
    }
    return true;
}

// Rust `char::is_control`: general category Cc.
bool is_control(char32_t c) {
    return c <= 0x1F || (c >= 0x7F && c <= 0x9F);
}

// Bidi overrides, zero-width and line/paragraph separators hide or
// reorder text.
bool hidden(char32_t c) {
    return (c >= 0x202A && c <= 0x202E) || (c >= 0x2066 && c <= 0x2069) || (c >= 0x200B && c <= 0x200F) || c == 0x2028 || c == 0x2029 ||
           c == 0x2060 || c == 0xFEFF;
}

// Plain text for the dialog: no controls (but newlines), no bidi
// overrides, at most `NOTES_MAX` characters.
std::string clean_notes(std::string_view s) {
    std::string flat;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '\r' && i + 1 < s.size() && s[i + 1] == '\n') {
            continue;
        }
        flat.push_back(s[i] == '\t' ? ' ' : s[i]);
    }

    std::string out;
    size_t kept = 0;
    for (size_t i = 0; i < flat.size() && kept < NOTES_MAX;) {
        const char32_t c = utf8::next(flat, i);
        if (c != '\n' && (is_control(c) || hidden(c))) {
            continue;
        }
        utf8::push(out, c);
        kept += 1;
    }
    return out;
}

// `2026-11-20` (also the start of `2026-11-20T10:00:00Z`), else empty.
std::string clean_date(std::string_view s) {
    if (s.size() < DATE_LEN) {
        return {};
    }
    const std::string_view d = s.substr(0, DATE_LEN);
    for (size_t i = 0; i < d.size(); i++) {
        const uint8_t b = static_cast<uint8_t>(d[i]);
        const bool ok = i == 4 || i == 7 ? b == '-' : is_digit(b);
        if (!ok) {
            return {};
        }
    }
    return std::string(d);
}

std::optional<Asset> asset_of(std::optional<std::string_view> url, std::optional<std::string_view> hex, Signature sig) {
    if (!url) {
        return std::nullopt;
    }
    auto u = util::filter(parse_url(*url), [](const Url& v) { return allows(Purpose::Binary, v); });
    if (!u || !hex) {
        return std::nullopt;
    }
    const auto sha = sha256::parse_hex(*hex);
    if (!sha) {
        return std::nullopt;
    }
    return Asset{std::move(*u), *sha, std::move(sig)};
}

// Rust `j.get(key).and_then(Json::str)`.
std::optional<std::string_view> str_of(const Json* j, std::string_view key) {
    if (j == nullptr) {
        return std::nullopt;
    }
    const Json* v = j->get(key);
    if (v == nullptr) {
        return std::nullopt;
    }
    return v->str();
}

// One release of a manifest.
std::optional<Manifest> release_of(const Json& j, std::string_view key) {
    const auto ver = str_of(&j, "version");
    const auto version = ver ? parse_version(*ver) : std::nullopt;
    if (!version) {
        return std::nullopt;
    }

    const Json* assets = j.get("assets");
    const Json* a = assets != nullptr ? assets->get(key) : nullptr;
    std::optional<Asset> asset;
    if (a != nullptr) {
        const auto b64 = str_of(a, "sig");
        auto der = b64 ? sig::base64(*b64) : std::nullopt;
        Signature s = der ? Signature(signature::Inline{std::move(*der)}) : Signature(signature::Missing{});
        asset = asset_of(str_of(a, "url"), str_of(a, "sha256"), std::move(s));
    }

    return Manifest{
        *version,
        str_of(&j, "date").transform(clean_date).value_or(""),
        str_of(&j, "notes").transform(clean_notes).value_or(""),
        std::move(asset),
    };
}

// latest.json with the releases before it, newest first:
// `"older": [{ "version": …, "date": …, "notes": …, "assets": … }]`.
// A malformed older entry is skipped.
std::optional<std::vector<Manifest>> parse_channel(std::string_view text, std::string_view key) {
    const auto j = json::parse(text);
    if (!j) {
        return std::nullopt;
    }
    auto first = release_of(*j, key);
    if (!first) {
        return std::nullopt;
    }
    std::vector<Manifest> list;
    list.push_back(std::move(*first));
    if (const Json* older = j->get("older")) {
        for (const Json& o : older->items()) {
            if (auto m = release_of(o, key)) {
                list.push_back(std::move(*m));
            }
        }
    }
    return list;
}

#ifdef WHISKER_TESTS
// latest.json; `key` picks this platform's asset.
std::optional<Manifest> parse_manifest(std::string_view text, std::string_view key) {
    const auto j = json::parse(text);
    if (!j) {
        return std::nullopt;
    }
    return release_of(*j, key);
}
#endif

// GitHub `releases/latest`; `name` picks this platform's asset.
std::optional<Manifest> parse_github(std::string_view text, std::string_view name) {
    const auto j = json::parse(text);
    if (!j) {
        return std::nullopt;
    }
    const auto tag = str_of(&*j, "tag_name");
    const auto version = tag ? parse_version(*tag) : std::nullopt;
    if (!version) {
        return std::nullopt;
    }
    const Json* list = j->get("assets");
    if (list == nullptr) {
        return std::nullopt;
    }
    const std::span<const Json> assets = list->items();

    const auto named = [&](std::string_view n) -> const Json* {
        for (const Json& a : assets) {
            if (str_of(&a, "name") == n) {
                return &a;
            }
        }
        return nullptr;
    };
    const Json* a = named(name);
    const std::string sig_name = std::string(name) + std::string(SIG_SUFFIX);
    const auto sig_str = str_of(named(sig_name), "browser_download_url");
    auto sig_url = util::filter(sig_str ? parse_url(*sig_str) : std::nullopt, [](const Url& u) { return allows(Purpose::Binary, u); });
    Signature s = sig_url ? Signature(signature::File{std::move(*sig_url)}) : Signature(signature::Missing{});

    std::optional<Asset> asset;
    if (a != nullptr) {
        const auto digest = str_of(a, "digest");
        const auto hex = digest ? util::strip_prefix(*digest, DIGEST_PREFIX) : std::nullopt;
        asset = asset_of(str_of(a, "browser_download_url"), hex, std::move(s));
    }

    return Manifest{
        *version,
        str_of(&*j, "published_at").transform(clean_date).value_or(""),
        str_of(&*j, "body").transform(clean_notes).value_or(""),
        std::move(asset),
    };
}

// ---- files ------------------------------------------------------------------

// `C:\…\Whisker.exe` -> `C:\…\Whisker.exe.new`.
fs::path sibling(const fs::path& exe, std::string_view suffix) {
    fs::path name = exe;
    name += std::string(suffix);
    return name;
}

void remove_file(const fs::path& p) {
    std::error_code ec;
    fs::remove(p, ec);
}

bool move_file(const fs::path& from, const fs::path& to) {
    std::error_code ec;
    fs::rename(from, to, ec);
    return !ec;
}

bool present(const fs::path& p) {
    std::error_code ec;
    return fs::exists(p, ec);
}

// `fopen` on a path; wide on Windows so any file name works.
FILE* open_file(const fs::path& p, const char* mode) {
#ifdef _WIN32
    const std::wstring wmode(mode, mode + std::char_traits<char>::length(mode));
    return _wfopen(p.c_str(), wmode.c_str());
#else
    // "e": close-on-exec, so a child process never inherits the file.
    return std::fopen(p.c_str(), (std::string(mode) + "e").c_str());
#endif
}

// Rust `std::fs::read`.
std::optional<std::vector<uint8_t>> read_file(const fs::path& p) {
    FILE* f = open_file(p, "rb");
    if (f == nullptr) {
        return std::nullopt;
    }
    std::vector<uint8_t> out;
    std::array<uint8_t, 64 * 1024> buf{};
    while (true) {
        const size_t n = std::fread(buf.data(), 1, buf.size(), f);
        out.insert(out.end(), buf.begin(), buf.begin() + static_cast<ptrdiff_t>(n));
        if (n < buf.size()) {
            break;
        }
    }
    const bool failed = std::ferror(f) != 0;
    std::fclose(f);
    if (failed) {
        return std::nullopt;
    }
    return out;
}

// Rust `OpenOptions::new().write(true).create_new(true)` + `write_all` +
// `sync_all`. `create_new` (`"x"`): never write through a file or link
// planted there.
bool write_new(const fs::path& p, std::span<const uint8_t> bytes) {
    return platform::write_new(p, bytes);
}

// `exe.new` written and verified on disk, `exe` -> `exe.old`, `exe.new` -> `exe`.
std::expected<void, Fail> swap(const fs::path& exe, std::span<const uint8_t> bytes, const std::array<uint8_t, sha256::DIGEST_LEN>& sha) {
    const fs::path new_ = sibling(exe, NEW_SUFFIX);
    const fs::path old = sibling(exe, OLD_SUFFIX);
    remove_file(new_);

    if (!write_new(new_, bytes)) {
        remove_file(new_);
        return std::unexpected(Fail::Replace);
    }
    const auto back = read_file(new_);
    if (!back || sha256::digest(*back) != sha) {
        remove_file(new_);
        return std::unexpected(Fail::Mismatch);
    }

    remove_file(old);
    if (!move_file(exe, old)) {
        remove_file(new_);
        return std::unexpected(Fail::Replace);
    }
    if (!move_file(new_, exe)) {
        move_file(old, exe);
        remove_file(new_);
        return std::unexpected(Fail::Replace);
    }
    return {};
}

} // namespace

// ---- public -----------------------------------------------------------------

Source Source::open() {
    return Source{std::string(PRODUCT), std::string(MANIFEST_URL), GITHUB_URL, sig::RELEASE_KEY, std::nullopt, Dated::No};
}

Source Source::of(edition::Channel c) {
    return Source{c.product, c.manifest, std::nullopt, c.key, std::move(c.until), Dated::Yes};
}

std::string Version::to_string() const {
    return util::format("%u.%u.%u", _0[0], _0[1], _0[2]);
}

bool Release::operator==(const Release& o) const {
    if (version != o.version || date != o.date || notes != o.notes || product != o.product || key != o.key || dated != o.dated) {
        return false;
    }
    if (asset == nullptr || o.asset == nullptr) {
        return asset == o.asset;
    }
    return *asset == *o.asset;
}

std::expected<Check, Fail> check(const Source& src) {
    if (!TARGET) {
        return check_::NoInfo{};
    }
    const Target target = *TARGET;
    const Version current = current_version();

    // `Ok(())`: the primary channel has no manifest (404).
    std::expected<void, Fail> primary;
    auto web = read_manifest(src.manifest, [&](std::string_view t) { return parse_channel(t, target.key); });
    if (web && *web) {
        return pick(std::move(**web), current, src);
    }
    if (!web) {
        primary = std::unexpected(web.error());
    }
    if (!src.github) {
        if (!primary) {
            return std::unexpected(primary.error());
        }
        return check_::NoInfo{};
    }

    auto github = read_manifest(*src.github, [&](std::string_view t) {
        return parse_github(t, target.asset).transform([](Manifest m) {
            std::vector<Manifest> one;
            one.push_back(std::move(m));
            return one;
        });
    });
    if (github && *github) {
        return pick(std::move(**github), current, src);
    }
    if (!primary) {
        return std::unexpected(primary.error());
    }
    if (!github) {
        return std::unexpected(github.error());
    }
    return check_::NoInfo{};
}

std::expected<std::vector<uint8_t>, Fail> download(const Release& r) {
    const Asset& asset = util::must(r.asset.get());
    auto fetched = fetch(asset.url, Purpose::Binary);
    if (!fetched) {
        return std::unexpected(fetched.error());
    }
    if (!*fetched) {
        return std::unexpected(Fail::Network);
    }
    std::vector<uint8_t> body = std::move(**fetched);

    const auto digest = sha256::digest(body);
    if (digest != asset.sha256) {
        return std::unexpected(Fail::Mismatch);
    }

    std::vector<uint8_t> der;
    if (const auto* in = std::get_if<signature::Inline>(&asset.sig)) {
        der = in->_0;
    } else if (const auto* file = std::get_if<signature::File>(&asset.sig)) {
        auto got = fetch(file->_0, Purpose::Signature);
        if (!got) {
            return std::unexpected(got.error());
        }
        if (!*got) {
            return std::unexpected(Fail::Unsigned);
        }
        der = std::move(**got);
    } else {
        return std::unexpected(Fail::Unsigned);
    }

    if (!TARGET) {
        return std::unexpected(Fail::Unsigned);
    }
    std::optional<std::string_view> day;
    if (r.dated == Dated::Yes) {
        day = r.date;
    }
    if (!sig::verify(r.key, sig::statement(r.product, TARGET->key, r.version.to_string(), day, digest), der)) {
        return std::unexpected(Fail::Unsigned);
    }
    return body;
}

std::expected<void, Fail> install(const Release& r, std::span<const uint8_t> bytes) {
    const auto exe = platform::current_exe();
    if (!exe) {
        return std::unexpected(Fail::Replace);
    }
    const auto swapped = swap(*exe, bytes, util::must(r.asset.get()).sha256);
    if (!swapped) {
        return swapped;
    }
    if (!platform::spawn(*exe, platform::UPDATED_ARG)) {
        // The new file stays as `.new` for nothing: back to the old exe.
        move_file(*exe, sibling(*exe, NEW_SUFFIX));
        move_file(sibling(*exe, OLD_SUFFIX), *exe);
        return std::unexpected(Fail::Replace);
    }
    return {};
}

void cleanup() {
    constexpr uint32_t TRIES = 20;
    constexpr std::chrono::milliseconds GAP{500};
    const auto exe = platform::current_exe();
    if (!exe) {
        return;
    }
    std::array<fs::path, 2> leftovers = {sibling(*exe, OLD_SUFFIX), sibling(*exe, NEW_SUFFIX)};
    const auto any_left = [](const std::array<fs::path, 2>& l) { return std::ranges::any_of(l, [](const fs::path& p) { return present(p); }); };
    if (!any_left(leftovers)) {
        return;
    }
    std::thread([leftovers = std::move(leftovers), any_left, GAP] {
        for (uint32_t t = 0; t < TRIES; t++) {
            for (const fs::path& p : leftovers) {
                remove_file(p);
            }
            if (!any_left(leftovers)) {
                return;
            }
            std::this_thread::sleep_for(GAP);
        }
    }).detach();
}

} // namespace update

#ifdef WHISKER_TESTS
#include "test.hpp"

namespace update {
namespace {

constexpr std::string_view HEX = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";

Version v(std::string_view s) {
    return util::must(parse_version(s));
}

std::span<const uint8_t> bytes(std::string_view s) {
    return {reinterpret_cast<const uint8_t*>(s.data()), s.size()};
}

std::vector<uint8_t> vec(std::string_view s) {
    return {s.begin(), s.end()};
}

// Rust `str::replace` / `str::replacen(.., 1)`.
std::string replace(std::string_view s, std::string_view from, std::string_view to, size_t max = SIZE_MAX) {
    std::string out;
    size_t at = 0;
    for (size_t n = 0; n < max; n++) {
        const size_t hit = s.find(from, at);
        if (hit == std::string_view::npos) {
            break;
        }
        out += s.substr(at, hit - at);
        out += to;
        at = hit + from.size();
    }
    out += s.substr(at);
    return out;
}

TEST_CASE("versions_compare_numerically") {
    CHECK(v("0.10.0") > v("0.9.9"));
    CHECK(v("v1.0.0") > v("0.99.99"));
    CHECK(v("0.9.1") > v("0.9.0"));
    CHECK(v("v0.9.0") == v("0.9.0"));
    CHECK_EQ(v("0.9.1").to_string(), "0.9.1");
    for (std::string_view bad : {"", "0.9", "0.9.1.2", "0.9.x", "0.9.1-beta", "0..1", "+1.0.0", "9999999999.0.0", "v", "0.9.1\n2"}) {
        if (parse_version(bad) != std::nullopt) {
            FAIL_CHECK(std::string(bad));
        }
    }
    constexpr uint32_t MAX = std::numeric_limits<uint32_t>::max();
    CHECK(current_version() < (Version{{MAX, MAX, MAX}}));
}

TEST_CASE("only_newer_versions_are_offered") {
    const std::optional<Asset> asset = Asset{util::must(parse_url("https://github.com/a")), {}, signature::Missing{}};
    const auto m = [](std::string_view ver, std::optional<Asset> a) { return Manifest{v(ver), "", "", std::move(a)}; };
    const auto judge = [](Manifest m, Version current) {
        std::vector<Manifest> one;
        one.push_back(std::move(m));
        return pick(std::move(one), current, Source::open());
    };
    CHECK(std::holds_alternative<check_::Newer>(judge(m("0.9.1", asset), v("0.9.0"))));
    CHECK(judge(m("0.9.0", asset), v("0.9.0")) == Check(check_::Current{}));
    CHECK(judge(m("0.8.9", asset), v("0.9.0")) == Check(check_::Current{}));
    // Newer, but nothing to download for this platform.
    CHECK(judge(m("1.0.0", std::nullopt), v("0.9.0")) == Check(check_::Current{}));
}

constexpr std::string_view DL = "https://dl.emlynix.com/whisker-pro/stable";

Source channel(std::optional<std::string_view> until) {
    constexpr std::string_view manifest = "https://dl.emlynix.com/whisker-pro/stable/latest.json";
    std::array<uint8_t, 64> key{};
    key.fill(7);
    return Source::of(edition::Channel{"whisker-pro", std::string(manifest), key, "", until.transform([](std::string_view d) { return std::string(d); })});
}

std::vector<Manifest> history() {
    const auto entry = [](std::string_view ver, std::string_view date) {
        const std::string v(ver);
        return R"({"version":")" + v + R"(","date":")" + std::string(date) + R"(","assets":{"k":{"url":")" + std::string(DL) + "/" + v +
               R"(/w","sha256":")" + std::string(HEX) + R"("}}})";
    };
    const std::string newest = entry("1.2.0", "2028-01-05");
    const std::string_view open = std::string_view(newest).substr(0, newest.size() - 1);
    const std::array<std::string, 4> older = {entry("1.1.0", "2027-10-01"), entry("1.0.5", ""), R"({"version":"bad"})", entry("1.0.0", "2026-11-20")};
    std::string joined;
    for (const std::string& o : older) {
        joined += (joined.empty() ? "" : ",") + o;
    }
    return util::must(parse_channel(std::string(open) + R"(,"older":[)" + joined + "]}", "k"));
}

std::optional<std::string> offered(const Check& c) {
    if (const auto* n = std::get_if<check_::Newer>(&c)) {
        return n->_0.version.to_string();
    }
    return std::nullopt;
}

TEST_CASE("an_edition_gets_the_newest_release_within_its_day") {
    CHECK_EQ(history().size(), size_t{4});
    CHECK(offered(pick(history(), v("1.0.0"), channel(std::nullopt))) == std::optional<std::string>("1.2.0"));
    // Updates ended before 1.2.0 came out: 1.1.0 is the last one.
    CHECK(offered(pick(history(), v("1.0.0"), channel("2027-11-13"))) == std::optional<std::string>("1.1.0"));
    CHECK(offered(pick(history(), v("1.0.0"), channel("2027-10-01"))) == std::optional<std::string>("1.1.0"));
    CHECK(offered(pick(history(), v("1.1.0"), channel("2027-11-13"))) == std::nullopt);
    // The undated 1.0.5 is never within a day.
    CHECK(offered(pick(history(), v("1.0.0"), channel("2027-09-30"))) == std::nullopt);
}

TEST_CASE("an_edition_file_carries_its_own_signer") {
    const Check c = pick(history(), v("1.0.0"), channel(std::nullopt));
    const auto* r = std::get_if<check_::Newer>(&c);
    CHECK(r != nullptr);
    if (r == nullptr) {
        return;
    }
    std::array<uint8_t, 64> sevens{};
    sevens.fill(7);
    CHECK((r->_0.product == "whisker-pro" && r->_0.key == sevens && r->_0.dated == Dated::Yes));
    const Check co = pick(history(), v("1.0.0"), Source::open());
    const auto* open = std::get_if<check_::Newer>(&co);
    CHECK(open != nullptr);
    if (open == nullptr) {
        return;
    }
    CHECK((open->_0.product == PRODUCT && open->_0.key == sig::RELEASE_KEY && open->_0.dated == Dated::No));
    // Its manifest is not looked for on GitHub.
    CHECK(channel(std::nullopt).github == std::nullopt);
}

TEST_CASE("urls_are_https_only") {
    const Url u = util::must(parse_url("HTTPS://Whisker.Emlynix.com/latest.json?x=1#frag"));
    CHECK_EQ(u.host, "whisker.emlynix.com");
    CHECK_EQ(u.path, "/latest.json?x=1");
    CHECK_EQ(util::must(parse_url("https://github.com")).path, "/");
    for (std::string_view bad : {
             "http://whisker.emlynix.com/a",
             "ftp://x/y",
             "https://user@github.com/a",
             "https://github.com:8443/a",
             "https://github.com/a b",
             "https://github.com/a\\b",
             "https://git hub.com/",
             "https://github..com/",
             "https:///a",
             "https://github.com/\xC3\xA9",
             "javascript:alert(1)",
             "",
         }) {
        if (parse_url(bad) != std::nullopt) {
            FAIL_CHECK(std::string(bad));
        }
    }
}

TEST_CASE("redirects_never_downgrade_or_leave_the_allowlist") {
    const Url base = util::must(parse_url("https://github.com/Emlynix/whisker/releases/download/v1/w.exe"));
    const Url hop = util::must(join(base, "https://release-assets.githubusercontent.com/x?sig=1&a=%2F"));
    CHECK(allows(Purpose::Binary, hop));
    CHECK_EQ(util::must(join(base, "/other")).host, "github.com");
    CHECK(join(base, "http://objects.githubusercontent.com/x") == std::nullopt);
    CHECK(join(base, "//evil.example/x") == std::nullopt);
    const Url evil = util::must(join(base, "https://evil.example/w.exe"));
    CHECK(!allows(Purpose::Binary, evil));
    // Look-alike hosts are not on the list.
    for (std::string_view h : {"https://github.com.evil.example/", "https://evilgithub.com/", "https://api.github.com/x"}) {
        if (allows(Purpose::Binary, util::must(parse_url(h)))) {
            FAIL_CHECK(std::string(h));
        }
    }
    CHECK(!allows(Purpose::Manifest, util::must(parse_url("https://objects.githubusercontent.com/x"))));
}

TEST_CASE("binaries_come_from_the_download_server") {
    // Manifest on the web, files on dl.emlynix.com (mirror of GitHub).
    const Url dl = util::must(parse_url("https://dl.emlynix.com/whisker/0.9.1/whisker-windows-x86_64.exe"));
    CHECK((allows(Purpose::Binary, dl) && allows(Purpose::Signature, dl)));
    // An edition's manifest lives there too.
    CHECK(allows(Purpose::Manifest, dl));
    CHECK(!allows(Purpose::Binary, util::must(parse_url("https://whisker.emlynix.com/w.exe"))));
}

TEST_CASE("latest_json_is_read") {
    const std::string text = R"({"version":"0.9.1","date":"2026-11-20","notes":"Fixes.\r\n- a\u0007b\u202e","assets":{
                "windows-x86_64":{"url":"https://dl.emlynix.com/whisker/0.9.1/whisker.exe","sha256":")" +
                             std::string(HEX) + R"("},
                "linux-x86_64":{"url":"https://evil.example/w","sha256":")" +
                             std::string(HEX) + R"("}}})";
    const Manifest m = util::must(parse_manifest(text, "windows-x86_64"));
    CHECK(m.version == v("0.9.1"));
    CHECK_EQ(m.date, "2026-11-20");
    CHECK_EQ(m.notes, "Fixes.\n- ab");
    CHECK_EQ(util::must(m.asset).url.host, "dl.emlynix.com");
    // A base64 signature next to the hash; unsigned when absent.
    const std::string signed_ = replace(text, R"("sha256":)", R"("sig":"aGVsbG8=","sha256":)", 1);
    CHECK(util::must(util::must(parse_manifest(signed_, "windows-x86_64")).asset).sig == Signature(signature::Inline{vec("hello")}));
    CHECK(util::must(util::must(parse_manifest(text, "windows-x86_64")).asset).sig == Signature(signature::Missing{}));
    // Disallowed host or missing platform: release known, nothing to download.
    CHECK(util::must(parse_manifest(text, "linux-x86_64")).asset == std::nullopt);
    CHECK(util::must(parse_manifest(text, "linux-x86_64")).asset == std::nullopt);
    // Bad hash or version.
    CHECK(util::must(parse_manifest(replace(text, HEX, "abc"), "windows-x86_64")).asset == std::nullopt);
    CHECK(parse_manifest(replace(text, "0.9.1", "0.9.1-rc1"), "windows-x86_64") == std::nullopt);
    CHECK(parse_manifest(R"({"version":1})", "windows-x86_64") == std::nullopt);
    CHECK(parse_manifest("<html>", "windows-x86_64") == std::nullopt);
}

TEST_CASE("github_release_is_read") {
    const std::string text = R"({"tag_name":"v0.9.2","published_at":"2026-11-21T08:00:00Z","body":"Notes","assets":[
                {"name":"other.zip","browser_download_url":"https://github.com/o","digest":"sha256:)" +
                             std::string(HEX) + R"("},
                {"name":"whisker-windows-x86_64.exe","browser_download_url":"https://github.com/Emlynix/whisker/releases/download/v0.9.2/whisker-windows-x86_64.exe","digest":"sha256:)" +
                             std::string(HEX) + R"("}]})";
    const Manifest m = util::must(parse_github(text, "whisker-windows-x86_64.exe"));
    CHECK(m.version == v("0.9.2"));
    CHECK_EQ(m.date, "2026-11-21");
    CHECK_EQ(m.notes, "Notes");
    const Asset asset = util::must(m.asset);
    CHECK(asset.sha256 == util::must(sha256::parse_hex(HEX)));
    CHECK(asset.sig == Signature(signature::Missing{}));
    // The `.sig` file next to the exe.
    const std::string_view sig_asset = R"({"name":"whisker-windows-x86_64.exe.sig","browser_download_url":"https://github.com/s.sig"},)";
    const std::string signed_ = replace(text, R"({"name":"other.zip")", std::string(sig_asset) + R"({"name":"other.zip")", 1);
    const Signature s = util::must(util::must(parse_github(signed_, "whisker-windows-x86_64.exe")).asset).sig;
    CHECK(s == Signature(signature::File{util::must(parse_url("https://github.com/s.sig"))}));
    // No digest: can't be verified, so nothing to download.
    const std::string undigested = replace(text, "\"digest\"", "\"x\"");
    CHECK(util::must(parse_github(undigested, "whisker-windows-x86_64.exe")).asset == std::nullopt);
    CHECK(parse_github(R"({"message":"Not Found"})", "x") == std::nullopt);
}

TEST_CASE("notes_and_dates_are_cleaned") {
    CHECK_EQ(clean_date("2026-11-20T10:00:00Z"), "2026-11-20");
    CHECK_EQ(clean_date("20261120"), "");
    CHECK_EQ(clean_date("2026-1x-20"), "");
    CHECK_EQ(clean_notes("a\tb\x1b[31m\xE2\x81\xA6"
                         "c"),
             "a b[31mc");
    CHECK_EQ(clean_notes("x\xE2\x80\x8By\xE2\x80\xA8z\xEF\xBB\xBF"), "xyz");
    std::string many;
    for (size_t i = 0; i < NOTES_MAX + 10; i++) {
        many += "\xC3\xA9";
    }
    CHECK_EQ(utf8::count(clean_notes(many)), NOTES_MAX);
}

// Live network: `whisker_tests --no-skip --test-case=live_*`.
TEST_CASE("live_check_and_redirected_download" * doctest::skip()) {
    const auto c = check(Source::open());
    std::printf("check: %s\n", c ? "ok" : "err");
    constexpr std::string_view SMALL_ASSET = "https://github.com/BurntSushi/ripgrep/releases/download/14.1.1/ripgrep-14.1.1-x86_64-pc-windows-msvc.zip.sha256";
    const auto body = fetch(util::must(parse_url(SMALL_ASSET)), Purpose::Binary);
    CHECK((body.has_value() && body->has_value()));
    if (!body || !*body) {
        return;
    }
    std::printf("asset: %.*s\n", static_cast<int>((*body)->size()), reinterpret_cast<const char*>((*body)->data()));
    CHECK(!(*body)->empty());
}

fs::path temp_exe(std::string_view name) {
    std::error_code ec;
    // Rust uses the process id; a clock tick keeps parallel runs apart too.
    const auto tick = static_cast<long long>(std::chrono::steady_clock::now().time_since_epoch().count());
    const fs::path dir = fs::temp_directory_path(ec) / util::format("whisker-update-test-%.*s-%lld", static_cast<int>(name.size()), name.data(), tick);
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    CHECK(!ec);
    const fs::path exe = dir / "Whisker.exe";
    CHECK(write_new(exe, bytes("old")));
    return exe;
}

TEST_CASE("swap_replaces_and_keeps_old") {
    const fs::path exe = temp_exe("ok");
    CHECK(swap(exe, bytes("abc"), sha256::digest(bytes("abc"))).has_value());
    CHECK(read_file(exe) == std::optional(vec("abc")));
    CHECK(read_file(sibling(exe, OLD_SUFFIX)) == std::optional(vec("old")));
    CHECK(!present(sibling(exe, NEW_SUFFIX)));
    std::error_code ec;
    fs::remove_all(exe.parent_path(), ec);
}

TEST_CASE("swap_refuses_unverified_bytes") {
    const fs::path exe = temp_exe("bad");
    CHECK((swap(exe, bytes("evil"), sha256::digest(bytes("abc"))) == std::expected<void, Fail>(std::unexpected(Fail::Mismatch))));
    CHECK(read_file(exe) == std::optional(vec("old")));
    CHECK(!present(sibling(exe, NEW_SUFFIX)));
    CHECK(!present(sibling(exe, OLD_SUFFIX)));
    std::error_code ec;
    fs::remove_all(exe.parent_path(), ec);
}

} // namespace
} // namespace update
#endif
