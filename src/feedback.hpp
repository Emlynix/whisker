// Sends a report to the developers, only when the user clicks "Send"
// on a text they see in full (a mouse report or the diagnostic log).
//
//   POST https://reports.emlynix.com/report/whisker?kind=mouse|log
//   Content-Type: text/plain; charset=utf-8
//   body: the text as shown, at most 128 KB
//
//   200 or 201, body: the report id as plain text, e.g. WR-7K3F9Q
//   (4 to 32 characters: A-Z, a-z, 0-9, '-')
//
// The id is what the user quotes in a GitHub issue. Any other status,
// a redirect, or a reply that is no id counts as not sent.
#pragma once

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <variant>

namespace feedback {

// What is being sent.
enum class Kind {
    // "Help add your mouse" report.
    Mouse,
    // Diagnostic log after a crash or hang.
    Log,
};

namespace fail {
struct TooLarge {
    bool operator==(const TooLarge&) const = default;
};
// No connection, TLS error, timeout.
struct Network {
    bool operator==(const Network&) const = default;
};
// The service answered with this status.
struct Refused {
    uint16_t _0 = 0;
    bool operator==(const Refused&) const = default;
};
// Accepted, but the reply is no report id.
struct BadReply {
    bool operator==(const BadReply&) const = default;
};
} // namespace fail

struct Fail : std::variant<fail::TooLarge, fail::Network, fail::Refused, fail::BadReply> {
    using variant::variant;
    bool operator==(const Fail&) const = default;
};

// Sends `text`; the report id on success. Blocking.
std::expected<std::string, Fail> send(Kind kind, std::string_view text);

} // namespace feedback
