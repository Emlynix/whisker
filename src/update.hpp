// Update service: asks the release channel for a newer version,
// downloads it, verifies its SHA-256 and swaps it in for the running exe.
// The app's only network traffic: plain HTTPS GETs with a generic
// `Whisker/<version>` User-Agent, nothing about the user or the mouse.
//
//     check():    latest.json (whisker.emlynix.com) ──404/error──> GitHub releases/latest
//                      └── newer than this build + asset for this platform? -> Newer
//     download(): asset url (allowlisted host) -> bytes, SHA-256 must match
//     install():  exe.new (verified again on disk) -> exe -> exe.old,
//                 exe.new -> exe, start it with UPDATED_ARG; cleanup() drops exe.old
//
// Primary channel, `latest.json`:
//
//   {
//     "version": "0.9.1",                    major.minor.patch, optional "v"
//     "date": "2026-11-20",                  YYYY-MM-DD
//     "notes": "plain text changelog",       shown as plain text, capped
//     "assets": {
//       "windows-x86_64": { "url": "https://…/whisker.exe", "sha256": "<64 hex>" },
//       "linux-x86_64":   { "url": "https://…/whisker-linux", "sha256": "<64 hex>" }
//     }
//   }
//
// GitHub fallback: `tag_name` ("v0.9.1"), `published_at`, `body` (notes),
// the asset named `Target::asset` with `browser_download_url` and
// `digest` ("sha256:<hex>"). A private repository answers 404: no info.
//
// Every request is HTTPS to port 443; redirects are followed here (at most
// `MAX_REDIRECTS`), each hop again HTTPS and on the purpose's host list.
#pragma once

#include <array>
#include <compare>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace edition {
struct Channel;
}

namespace update {

// Whether a channel's signatures cover the day of the release. Where
// the day decides what is offered they must: a manifest with a changed
// day would otherwise pass a later release off as an earlier one.
// Private in Rust; here because `Source` and `Release` hold it.
enum class Dated {
    Yes,
    No,
};

// A release channel and who signs its files. The fields are private in
// Rust (built only by `open` and `of`); public here so update.cpp's free
// functions read them, as `Release::asset` is.
struct Source {
    // First field of the signed statement. Owned: a check runs on
    // its own thread with a copy of the source.
    std::string product;
    std::string manifest;
    // Asked when the manifest is missing.
    std::optional<std::string_view> github;
    std::array<uint8_t, 64> key{};
    // Last release day offered; `None` = all.
    std::optional<std::string> until;
    // The signed statement names the release day.
    Dated dated = Dated::No;

    bool operator==(const Source&) const = default;

    // The open app's own channel.
    static Source open();

    // The channel of an attached edition.
    static Source of(edition::Channel c);
};

// `major.minor.patch`; ordered.
// (Private `parse` / `current` live in update.cpp as free functions.)
struct Version {
    // private in Rust (tuple field)
    std::array<uint32_t, 3> _0{};

    bool operator==(const Version&) const = default;
    auto operator<=>(const Version&) const = default;

    // Rust `Display`: "a.b.c".
    std::string to_string() const;
};

// Private: url, SHA-256 and signature source of the release file.
// Defined in update.cpp.
struct Asset;

// A newer release with a verified-downloadable file for this platform.
struct Release {
    Version version;
    // `YYYY-MM-DD`, may be empty.
    std::string date;
    // Plain text, control characters removed.
    std::string notes;
    // private in Rust: held by value there; shared and immutable here so
    // `Asset` stays out of the header. Never null in a built `Release`.
    std::shared_ptr<const Asset> asset;
    // Whose statement signs the file (private in Rust).
    std::string product;
    std::array<uint8_t, 64> key{};
    Dated dated = Dated::No;

    // Rust derive: compares the asset's contents, not the pointer.
    bool operator==(const Release& o) const;
};

// `check_`: `check` is taken by the function below.
namespace check_ {
struct Newer {
    Release _0;
    bool operator==(const Newer&) const = default;
};
struct Current {
    bool operator==(const Current&) const = default;
};
// No channel answered with a manifest (e.g. both 404).
struct NoInfo {
    bool operator==(const NoInfo&) const = default;
};
} // namespace check_

struct Check : std::variant<check_::Newer, check_::Current, check_::NoInfo> {
    using variant::variant;
    bool operator==(const Check&) const = default;
};

enum class Fail {
    Network,
    // Bad manifest, wrong host, too large.
    Refused,
    // Download differs from the published SHA-256.
    Mismatch,
    // No valid release-key signature.
    Unsigned,
    // The exe's folder can't be written, or the swap failed.
    Replace,
};

// Asks the channels of `src` for the newest release (blocking; call off
// the UI thread).
std::expected<Check, Fail> check(const Source& src);

// Downloads the release file; only bytes matching its SHA-256 and signed
// with the release key come back.
std::expected<std::vector<uint8_t>, Fail> download(const Release& r);

// Swaps verified `bytes` in for the running exe and starts it; the caller
// quits right after `Ok`. Everything is put back on failure.
std::expected<void, Fail> install(const Release& r, std::span<const uint8_t> bytes);

// Removes what a finished or failed swap left next to the exe; the old
// exe stays locked until its process ends, so this retries a while.
void cleanup();

} // namespace update
