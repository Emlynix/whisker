// Release signatures: ECDSA P-256 (DER) over a statement naming the
// platform, version and file hash, so an old signed file can't be passed
// off as a newer version:
//
//   printf 'whisker|windows-x86_64|0.9.1|<sha256 hex>' |
//       openssl dgst -sha256 -sign whisker-release-private.pem -out f.sig
//
// latest.json carries it as base64, a GitHub release as the `<asset>.sig`
// file. Only the private key's owner can make one, so a swapped file or
// version on the web or on GitHub is refused.
#include "update/sig.hpp"

#include "platform/platform.hpp"
#include "update/sha256.hpp"
#include "util.hpp"

#include <algorithm>
#include <cstdio>

namespace update::sig {

// Public half of the release key (x || y, P-256). The private key is kept
// outside the repository.
const std::array<uint8_t, 64> RELEASE_KEY = {
    0x88, 0xee, 0x18, 0x58, 0xb1, 0x67, 0x48, 0xcd, 0x58, 0xe0, 0xd8, 0x38, 0x06, 0xc2, 0xe5, 0x75,
    0x52, 0x2a, 0xbc, 0x0b, 0x27, 0x76, 0x68, 0x0e, 0x71, 0x7b, 0x40, 0x3d, 0x17, 0xa4, 0x68, 0x27,
    0x77, 0xb2, 0x91, 0xf7, 0x3e, 0x7a, 0x43, 0x5b, 0x6a, 0xeb, 0xa2, 0x9c, 0xc2, 0xf3, 0x39, 0x79,
    0x20, 0xc4, 0xbd, 0xb6, 0x80, 0xf7, 0x52, 0xc8, 0x64, 0x87, 0x9a, 0xcf, 0xbb, 0x55, 0x67, 0x2b,
};

namespace {

constexpr size_t INT_LEN = 32;
constexpr uint8_t DER_SEQUENCE = 0x30;
constexpr uint8_t DER_INTEGER = 0x02;

using Bytes = std::span<const uint8_t>;

// One INTEGER and the rest of the input.
struct DerInt {
    Bytes int_;
    Bytes rest;
};

// One positive INTEGER, its leading zero dropped; rest of the input.
std::optional<DerInt> der_int(Bytes b) {
    if (b.size() < 2) {
        return std::nullopt;
    }
    const uint8_t tag = b[0];
    const size_t len = b[1];
    Bytes rest = b.subspan(2);
    if (tag != DER_INTEGER || len == 0 || len > rest.size()) {
        return std::nullopt;
    }
    Bytes int_ = rest.first(len);
    rest = rest.subspan(len);

    // A set top bit means negative: never a signature value.
    if ((int_[0] & 0x80) != 0) {
        return std::nullopt;
    }
    if (int_[0] == 0 && int_.size() > 1) {
        int_ = int_.subspan(1);
    }
    if (int_.size() > INT_LEN) {
        return std::nullopt;
    }
    return DerInt{int_, rest};
}

// DER `SEQUENCE { INTEGER r, INTEGER s }` -> r || s, each 32 bytes.
std::optional<std::array<uint8_t, 64>> der_to_raw(Bytes der) {
    if (der.size() < 2) {
        return std::nullopt;
    }
    const uint8_t tag = der[0];
    const size_t len = der[1];
    const Bytes body = der.subspan(2);
    if (tag != DER_SEQUENCE || len != body.size() || der.size() > SIG_MAX) {
        return std::nullopt;
    }

    const auto r = der_int(body);
    if (!r) {
        return std::nullopt;
    }
    const auto s = der_int(r->rest);
    if (!s || !s->rest.empty()) {
        return std::nullopt;
    }

    // der_int caps both at INT_LEN, so the copies stay inside `out`.
    std::array<uint8_t, 64> out{};
    std::copy(r->int_.begin(), r->int_.end(), out.begin() + static_cast<ptrdiff_t>(INT_LEN - r->int_.size()));
    std::copy(s->int_.begin(), s->int_.end(), out.begin() + static_cast<ptrdiff_t>(2 * INT_LEN - s->int_.size()));
    return out;
}

bool verify_with(const std::array<uint8_t, 64>& key, const std::array<uint8_t, 32>& digest, Bytes der) {
    const auto raw = der_to_raw(der);
    if (!raw) {
        return false;
    }
    return platform::sign::verify_p256(key, digest, *raw);
}

// Rust `u8::is_ascii_whitespace`.
bool is_ascii_ws(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\x0C' || c == '\r';
}

} // namespace

std::string statement(std::string_view product, std::string_view target, std::string_view version, std::optional<std::string_view> day,
                      const std::array<uint8_t, 32>& sha) {
    std::string hex;
    for (uint8_t b : sha) {
        char buf[3];
        std::snprintf(buf, sizeof buf, "%02x", b);
        hex += buf;
    }
    std::string out = std::string(product) + "|" + std::string(target) + "|" + std::string(version) + "|";
    if (day) {
        out += std::string(*day) + "|";
    }
    return out + hex;
}

bool verify(const std::array<uint8_t, 64>& key, std::string_view statement, std::span<const uint8_t> der) {
    const Bytes bytes(reinterpret_cast<const uint8_t*>(statement.data()), statement.size());
    return verify_with(key, sha256::digest(bytes), der);
}

std::optional<std::vector<uint8_t>> base64(std::string_view s) {
    std::vector<uint8_t> out;
    uint32_t acc = 0;
    uint32_t bits = 0;
    while (!s.empty() && (s.back() == '=' || is_ascii_ws(s.back()))) {
        s.remove_suffix(1);
    }
    for (char ch : s) {
        if (is_ascii_ws(ch)) {
            continue;
        }
        const uint8_t c = static_cast<uint8_t>(ch);
        uint8_t v = 0;
        if (c >= 'A' && c <= 'Z') {
            v = static_cast<uint8_t>(c - 'A');
        } else if (c >= 'a' && c <= 'z') {
            v = static_cast<uint8_t>(c - 'a' + 26);
        } else if (c >= '0' && c <= '9') {
            v = static_cast<uint8_t>(c - '0' + 52);
        } else if (c == '+') {
            v = 62;
        } else if (c == '/') {
            v = 63;
        } else {
            return std::nullopt;
        }
        acc = (acc << 6) | v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<uint8_t>(acc >> bits));
            acc &= (1u << bits) - 1;
        }
    }
    return out;
}

} // namespace update::sig

#ifdef WHISKER_TESTS
#include "test.hpp"

namespace {

using namespace update::sig;

// Test key and a signature of "whisker test payload" made with openssl.
[[maybe_unused]] constexpr std::array<uint8_t, 64> TEST_KEY = {
    0x32, 0xa6, 0x24, 0x67, 0x94, 0x17, 0x5e, 0xdf, 0x0e, 0x25, 0x6f, 0xd2, 0x2a, 0x29, 0x03, 0x0c,
    0x03, 0xf1, 0x0c, 0x48, 0x5a, 0xd0, 0xb9, 0xd6, 0xa2, 0xf3, 0x06, 0x5d, 0xcf, 0x8a, 0xa9, 0x10,
    0x18, 0x6a, 0xd9, 0xba, 0x7f, 0x8d, 0xe0, 0xab, 0x2a, 0xd8, 0x72, 0xe5, 0x31, 0x5b, 0x48, 0xb2,
    0x50, 0x27, 0x26, 0x2d, 0xdd, 0x71, 0xf9, 0x63, 0x7a, 0xd9, 0x2f, 0xbb, 0x2e, 0x5e, 0x30, 0x21,
};
constexpr std::string_view TEST_SIG = "MEUCIGdZlc+Vw9U8CYV4/3hjjgjs5ZyDTpMtFGMWtYZ+XY5cAiEAsYeX9TzIO4PDYWbH7sDUlycvZpAXstm83VeFtMy+HjU=";
[[maybe_unused]] constexpr std::string_view PAYLOAD = "whisker test payload";
[[maybe_unused]] constexpr std::string_view PRODUCT = "whisker";
// The test key's signature of the payload's release statement (0.9.1).
[[maybe_unused]] constexpr std::string_view TEST_STATEMENT_SIG = "MEUCIQCQbb9aS1bSy6DJIpt6D+LS+jnnPswWQiyLItt0ie3RcgIgKEj6s/eqgUZnp6v4uqcXTH1F+vfpqamaL4c5VNO9Ohc=";

[[maybe_unused]] std::span<const uint8_t> bytes(std::string_view s) {
    return {reinterpret_cast<const uint8_t*>(s.data()), s.size()};
}

std::vector<uint8_t> vec(std::string_view s) {
    return {s.begin(), s.end()};
}

} // namespace

TEST_CASE("base64_decodes") {
    CHECK(util::must(base64("aGVsbG8=")) == vec("hello"));
    CHECK(util::must(base64("aGVs\nbG8")) == vec("hello"));
    CHECK(util::must(base64("")) == vec(""));
    CHECK(!base64("a-b").has_value());
}

TEST_CASE("der_signature_becomes_raw") {
    const auto der = util::must(base64(TEST_SIG));
    const auto raw = util::must(update::sig::der_to_raw(der));
    // s had a leading zero byte (0x21 = 33 long): dropped.
    CHECK_EQ(raw[32], uint8_t{0xb1});
    CHECK(!update::sig::der_to_raw(std::span(der).first(der.size() - 1)).has_value());
    CHECK(!update::sig::der_to_raw({}).has_value());
    const std::array<uint8_t, 2> empty_seq = {update::sig::DER_SEQUENCE, 0};
    CHECK(!update::sig::der_to_raw(empty_seq).has_value());
}

#ifdef _WIN32
TEST_CASE("signatures_verify_only_for_their_key_and_data") {
    const auto der = util::must(base64(TEST_SIG));
    const auto digest = update::sha256::digest(bytes(PAYLOAD));
    CHECK(update::sig::verify_with(TEST_KEY, digest, der));

    const auto other = update::sha256::digest(bytes("whisker test payloaD"));
    CHECK(!update::sig::verify_with(TEST_KEY, other, der));
    // Signed by the test key, not the release key.
    CHECK(!verify(RELEASE_KEY, statement(PRODUCT, "windows-x86_64", "0.9.1", std::nullopt, digest), der));
    auto bad = der;
    bad[10] ^= 1;
    CHECK(!update::sig::verify_with(TEST_KEY, digest, bad));
}

TEST_CASE("signature_binds_version_and_platform") {
    const auto der = util::must(base64(TEST_STATEMENT_SIG));
    const auto sha = update::sha256::digest(bytes(PAYLOAD));
    const auto check = [&](std::string_view product, std::string_view target, std::string_view version) {
        return verify(TEST_KEY, statement(product, target, version, std::nullopt, sha), der);
    };
    CHECK(check(PRODUCT, "windows-x86_64", "0.9.1"));
    // The same file claimed as another version, platform or edition:
    // refused.
    CHECK(!check(PRODUCT, "windows-x86_64", "99.0.0"));
    CHECK(!check(PRODUCT, "linux-x86_64", "0.9.1"));
    CHECK(!check("whisker-pro", "windows-x86_64", "0.9.1"));
    // Nor with a day added: another day is another statement.
    const auto dated = [&](std::string_view day) { return statement(PRODUCT, "windows-x86_64", "0.9.1", day, sha); };
    CHECK(!verify(TEST_KEY, dated("2026-11-20"), der));
    CHECK_NE(dated("2026-11-20"), dated("2026-11-21"));
    std::array<uint8_t, 32> ab{};
    ab.fill(0xab);
    std::string want = "p|t|1.0.0|2026-11-20|";
    for (int i = 0; i < 32; i++) {
        want += "ab";
    }
    CHECK_EQ(statement("p", "t", "1.0.0", "2026-11-20", ab), want);
}
#endif
#endif
