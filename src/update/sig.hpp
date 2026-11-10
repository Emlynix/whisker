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
//
// Rust `pub(super)`: for update.cpp only.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace update::sig {

// A DER P-256 signature is at most 72 bytes; more is not a signature.
inline constexpr size_t SIG_MAX = 128;

// What a release signature covers.
std::string statement(std::string_view target, std::string_view version, const std::array<uint8_t, 32>& sha);

// True when `der` is the release key's signature of `statement`.
bool verify(std::string_view statement, std::span<const uint8_t> der);

// Standard base64 (with padding), whitespace ignored.
std::optional<std::vector<uint8_t>> base64(std::string_view s);

} // namespace update::sig
