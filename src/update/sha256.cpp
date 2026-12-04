// SHA-256 (FIPS 180-4), enough to verify a downloaded update.
#include "update/sha256.hpp"

#include <bit>
#include <string>
#include <vector>

namespace update::sha256 {

namespace {

constexpr size_t BLOCK = 64;

constexpr std::array<uint32_t, 64> K = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

constexpr std::array<uint32_t, 8> H0 = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};

// `block` points at BLOCK bytes.
void compress(std::array<uint32_t, 8>& h, const uint8_t* block) {
    std::array<uint32_t, 64> w{};
    for (size_t i = 0; i < 16; i++) {
        const uint8_t* b = block + 4 * i;
        w[i] = uint32_t{b[0]} << 24 | uint32_t{b[1]} << 16 | uint32_t{b[2]} << 8 | uint32_t{b[3]};
    }
    for (size_t i = 16; i < 64; i++) {
        const uint32_t s0 = std::rotr(w[i - 15], 7) ^ std::rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const uint32_t s1 = std::rotr(w[i - 2], 17) ^ std::rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    auto [a, b, c, d, e, f, g, hh] = h;
    for (size_t i = 0; i < 64; i++) {
        const uint32_t s1 = std::rotr(e, 6) ^ std::rotr(e, 11) ^ std::rotr(e, 25);
        const uint32_t ch = (e & f) ^ (~e & g);
        const uint32_t t1 = hh + s1 + ch + K[i] + w[i];
        const uint32_t s0 = std::rotr(a, 2) ^ std::rotr(a, 13) ^ std::rotr(a, 22);
        const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        const uint32_t t2 = s0 + maj;
        hh = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    const std::array<uint32_t, 8> v = {a, b, c, d, e, f, g, hh};
    for (size_t i = 0; i < 8; i++) {
        h[i] += v[i];
    }
}

// Hex digit value, like `char::to_digit(16)`.
std::optional<uint8_t> nibble(uint8_t c) {
    if (c >= '0' && c <= '9') {
        return static_cast<uint8_t>(c - '0');
    }
    if (c >= 'a' && c <= 'f') {
        return static_cast<uint8_t>(c - 'a' + 10);
    }
    if (c >= 'A' && c <= 'F') {
        return static_cast<uint8_t>(c - 'A' + 10);
    }
    return std::nullopt;
}

} // namespace

std::array<uint8_t, DIGEST_LEN> digest(std::span<const uint8_t> data) {
    std::array<uint32_t, 8> h = H0;

    // Message, 0x80, zeros, then the bit length as a big-endian u64.
    const uint64_t bits = static_cast<uint64_t>(data.size()) * 8;
    std::vector<uint8_t> tail;
    tail.reserve(2 * BLOCK);
    const size_t full = data.size() - data.size() % BLOCK;
    tail.insert(tail.end(), data.begin() + static_cast<ptrdiff_t>(full), data.end());
    tail.push_back(0x80);
    while (tail.size() % BLOCK != BLOCK - 8) {
        tail.push_back(0);
    }
    for (int s = 56; s >= 0; s -= 8) {
        tail.push_back(static_cast<uint8_t>(bits >> s));
    }

    for (size_t at = 0; at < full; at += BLOCK) {
        compress(h, data.data() + at);
    }
    for (size_t at = 0; at < tail.size(); at += BLOCK) {
        compress(h, tail.data() + at);
    }

    std::array<uint8_t, DIGEST_LEN> out{};
    for (size_t i = 0; i < 8; i++) {
        out[4 * i] = static_cast<uint8_t>(h[i] >> 24);
        out[4 * i + 1] = static_cast<uint8_t>(h[i] >> 16);
        out[4 * i + 2] = static_cast<uint8_t>(h[i] >> 8);
        out[4 * i + 3] = static_cast<uint8_t>(h[i]);
    }
    return out;
}

std::optional<std::array<uint8_t, DIGEST_LEN>> parse_hex(std::string_view s) {
    if (s.size() != 2 * DIGEST_LEN) {
        return std::nullopt;
    }
    std::array<uint8_t, DIGEST_LEN> out{};
    for (size_t i = 0; i < DIGEST_LEN; i++) {
        const auto hi = nibble(static_cast<uint8_t>(s[2 * i]));
        const auto lo = nibble(static_cast<uint8_t>(s[2 * i + 1]));
        if (!hi || !lo) {
            return std::nullopt;
        }
        out[i] = static_cast<uint8_t>(*hi << 4 | *lo);
    }
    return out;
}

} // namespace update::sha256

#ifdef WHISKER_TESTS
#include "test.hpp"

namespace {

using update::sha256::digest;
using update::sha256::DIGEST_LEN;
using update::sha256::parse_hex;

std::string hex(const std::array<uint8_t, DIGEST_LEN>& d) {
    std::string out;
    for (uint8_t b : d) {
        char buf[3];
        std::snprintf(buf, sizeof buf, "%02x", b);
        out += buf;
    }
    return out;
}

std::span<const uint8_t> bytes(std::string_view s) {
    return {reinterpret_cast<const uint8_t*>(s.data()), s.size()};
}

} // namespace

// NIST FIPS 180-4 examples (SHA256.pdf, SHA2_Additional.pdf).
TEST_CASE("nist_vectors") {
    CHECK_EQ(hex(digest(bytes("abc"))), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK_EQ(hex(digest(bytes(""))), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    const std::string_view two_blocks = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    CHECK_EQ(hex(digest(bytes(two_blocks))), "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    const std::vector<uint8_t> million(1'000'000, 'a');
    CHECK_EQ(hex(digest(million)), "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}

TEST_CASE("padding_edges") {
    // 55 bytes fit one block with the length; 56 and 64 need two.
    CHECK_EQ(hex(digest(std::array<uint8_t, 55>{})), "02779466cdec163811d078815c633f21901413081449002f24aa3e80f0b88ef7");
    CHECK_EQ(hex(digest(std::array<uint8_t, 56>{})), "d4817aa5497628e7c77e6b606107042bbba3130888c5f47a375e6179be789fbb");
    CHECK_EQ(hex(digest(std::array<uint8_t, 64>{})), "f5a5fd42d16a20302798ef6ed309979b43003d2320d9f0e8ea9831a92759fb4b");
}

TEST_CASE("hex_parsing") {
    const std::string_view h = "BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD";
    CHECK(parse_hex(h) == digest(bytes("abc")));
    CHECK(parse_hex(h.substr(2)) == std::nullopt);
    CHECK(parse_hex(std::string(h.substr(2)) + "zz") == std::nullopt);
    CHECK(parse_hex(std::string(h.substr(1, 62)) + "\xC3\xA9") == std::nullopt);
}
#endif
