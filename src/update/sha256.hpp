// SHA-256 (FIPS 180-4), enough to verify a downloaded update.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace update::sha256 {

inline constexpr size_t DIGEST_LEN = 32;

// Digest of `data`, e.g. `digest(b"abc")` -> `ba7816bf…`.
std::array<uint8_t, DIGEST_LEN> digest(std::span<const uint8_t> data);

// 64 hex digits (either case) -> digest; anything else is `None`.
std::optional<std::array<uint8_t, DIGEST_LEN>> parse_hex(std::string_view s);

} // namespace update::sha256
