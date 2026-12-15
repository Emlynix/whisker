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
#include "feedback.hpp"

#include <chrono>
#include <optional>
#include <span>
#include <string>

#include "platform/platform.hpp"
#include "util.hpp"

namespace feedback {

namespace {

using platform::Fetch;
using platform::NetError;
namespace net = platform::net;

constexpr std::string_view HOST = "reports.emlynix.com";
constexpr std::string_view PATH = "/report/whisker";
constexpr std::string_view AGENT = "Whisker/" WHISKER_VERSION;
// The service refuses more; the texts sent are far smaller.
constexpr size_t BODY_MAX = 128 * 1024;
// Room for an error page, so its status is still read.
constexpr size_t REPLY_MAX = 64 * 1024;
constexpr std::chrono::milliseconds TIMEOUT{20'000};
// `ID_LEN = 4..=32`.
constexpr size_t ID_LEN_MIN = 4;
constexpr size_t ID_LEN_MAX = 32;
constexpr uint16_t HTTP_OK = 200;
constexpr uint16_t HTTP_CREATED = 201;

std::string path_of(Kind kind) {
    const std::string_view k = kind == Kind::Mouse ? "mouse" : "log";
    return std::string(PATH) + "?kind=" + std::string(k);
}

// Rust `char::is_whitespace` (Unicode White_Space).
bool is_whitespace(char32_t c) {
    return (c >= 0x09 && c <= 0x0D) || c == 0x20 || c == 0x85 || c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) || c == 0x2028 ||
           c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000;
}

// The id in a reply: shown to the user, so nothing but plain letters,
// digits and dashes is taken from the network.
std::optional<std::string> report_id(std::span<const uint8_t> body) {
    const std::string_view text(reinterpret_cast<const char*>(body.data()), body.size());

    // `from_utf8(..).ok()?.trim()`: a character is valid UTF-8 when it
    // encodes back to the same bytes (no overlong forms, no stray bytes).
    std::u32string id;
    for (size_t i = 0; i < text.size();) {
        const size_t at = i;
        const char32_t c = utf8::next(text, i);
        std::string again;
        utf8::push(again, c);
        if (text.substr(at, i - at) != again) {
            return std::nullopt;
        }
        id.push_back(c);
    }
    while (!id.empty() && is_whitespace(id.front())) {
        id.erase(id.begin());
    }
    while (!id.empty() && is_whitespace(id.back())) {
        id.pop_back();
    }

    std::string out;
    for (const char32_t c : id) {
        const bool plain = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
        if (!plain) {
            return std::nullopt;
        }
        out.push_back(static_cast<char>(c));
    }
    if (out.size() < ID_LEN_MIN || out.size() > ID_LEN_MAX) {
        return std::nullopt;
    }
    return out;
}

} // namespace

// Sends `text`; the report id on success. Blocking.
std::expected<std::string, Fail> send(Kind kind, std::string_view text) {
    if (text.size() > BODY_MAX) {
        return std::unexpected(fail::TooLarge{});
    }
    const std::string path = path_of(kind);
    const Fetch req{HOST, path, AGENT, REPLY_MAX, TIMEOUT};
    const auto body = std::span(reinterpret_cast<const uint8_t*>(text.data()), text.size());
    const auto reply = net::post(req, body);
    if (!reply) {
        if (reply.error() == NetError::Failed) {
            return std::unexpected(fail::Network{});
        }
        return std::unexpected(fail::BadReply{});
    }

    if (reply->status != HTTP_OK && reply->status != HTTP_CREATED) {
        return std::unexpected(fail::Refused{reply->status});
    }
    const std::optional<std::string> id = report_id(reply->body);
    if (!id) {
        return std::unexpected(fail::BadReply{});
    }
    return *id;
}

} // namespace feedback

#ifdef WHISKER_TESTS
#include <array>
#include <cstdio>
#include <vector>

#include "test.hpp"

namespace feedback {
namespace {

std::optional<std::string> id_of(std::string_view s) {
    return report_id(std::span(reinterpret_cast<const uint8_t*>(s.data()), s.size()));
}

TEST_CASE("only_a_plain_id_is_taken_from_the_reply") {
    CHECK(id_of("WR-7K3F9Q\n") == std::optional<std::string>("WR-7K3F9Q"));
    CHECK(id_of("abc") == std::nullopt);
    CHECK(id_of("<html>Not found</html>") == std::nullopt);
    CHECK(id_of("WR 7K3F9Q") == std::nullopt);
    CHECK(report_id(std::vector<uint8_t>(33, 'A')) == std::nullopt);
    CHECK(report_id(std::array<uint8_t, 4>{0xFF, 0xFE, 0x41, 0x42}) == std::nullopt);
}

// Live request to the service: `whisker_tests --no-skip --test-case=live_send*`.
TEST_CASE("live_send" * doctest::skip()) {
    const auto r = send(Kind::Log, "test from the Whisker test suite");
    if (r) {
        std::printf("Ok(\"%s\")\n", r->c_str());
        return;
    }
    std::printf("Err(%zu)\n", r.error().index());
}

TEST_CASE("kind_goes_into_the_query") {
    CHECK_EQ(path_of(Kind::Mouse), "/report/whisker?kind=mouse");
    CHECK_EQ(path_of(Kind::Log), "/report/whisker?kind=log");
}

TEST_CASE("oversized_text_is_never_sent") {
    const std::string text(BODY_MAX + 1, 'x');
    CHECK((send(Kind::Log, text) == std::expected<std::string, Fail>(std::unexpected(fail::TooLarge{}))));
}

} // namespace
} // namespace feedback
#endif
