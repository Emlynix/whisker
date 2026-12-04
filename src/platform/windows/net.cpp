// HTTPS GET and POST over WinHTTP: system proxy settings, system certificate
// store, TLS checked by Windows. Redirects, cookies and automatic
// credentials are switched off; the caller follows redirects itself.
#include "platform/platform.hpp"

#include "platform/windows/internal.hpp"

#include <winhttp.h>

#include <algorithm>

namespace platform::net {

namespace {

using win::wide;
using Clock = std::chrono::steady_clock;

constexpr std::string_view GET = "GET";
constexpr std::string_view POST = "POST";
constexpr size_t CHUNK = 16 * 1024;
// Longest `Location` header read, in UTF-16 units.
constexpr size_t LOCATION_MAX = 8 * 1024;

// WinHTTP handle, closed on drop.
class Handle {
public:
    explicit Handle(HINTERNET h) : h_(h) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() {
        if (h_ != nullptr) {
            WinHttpCloseHandle(h_);
        }
    }

    // Rust `Handle::new`: a null handle is a failed request.
    bool ok() const {
        return h_ != nullptr;
    }

    HINTERNET get() const {
        return h_;
    }

private:
    HINTERNET h_;
};

std::expected<uint16_t, NetError> status_of(const Handle& request) {
    DWORD code = 0;
    DWORD size = sizeof(DWORD);
    const DWORD level = WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER;
    const BOOL ok = WinHttpQueryHeaders(request.get(), level, WINHTTP_HEADER_NAME_BY_INDEX, &code, &size, WINHTTP_NO_HEADER_INDEX);
    if (ok == 0) {
        return std::unexpected(NetError::Failed);
    }
    // Rust `u16::try_from`.
    if (code > 0xFFFF) {
        return std::unexpected(NetError::Failed);
    }
    return static_cast<uint16_t>(code);
}

std::optional<std::string> location_of(const Handle& request) {
    std::vector<wchar_t> buf(LOCATION_MAX, L'\0');
    DWORD size = static_cast<DWORD>(LOCATION_MAX * sizeof(wchar_t));
    const BOOL ok = WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX, buf.data(), &size, WINHTTP_NO_HEADER_INDEX);
    if (ok == 0) {
        return std::nullopt;
    }
    const size_t len = std::min(static_cast<size_t>(size) / sizeof(wchar_t), LOCATION_MAX);
    if (len == 0) {
        return std::string();
    }

    // Rust `String::from_utf16`: invalid UTF-16 is no location at all.
    const int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, buf.data(), static_cast<int>(len), nullptr, 0, nullptr, nullptr);
    if (n <= 0) {
        return std::nullopt;
    }
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, buf.data(), static_cast<int>(len), out.data(), n, nullptr, nullptr);
    return out;
}

// A POST body and its kind.
struct Body {
    std::span<const uint8_t> bytes;
    Content content;
};

// One request; with a body it is a POST of plain text.
std::expected<Reply, NetError> send(const Fetch& req, std::optional<Body> body) {
    const auto start = Clock::now();
    const std::wstring agent = wide(req.agent);
    const Handle session(WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session.ok()) {
        return std::unexpected(NetError::Failed);
    }
    const int ms = static_cast<int>(std::clamp<long long>(req.timeout.count(), 0, 0x7FFF'FFFF));
    WinHttpSetTimeouts(session.get(), ms, ms, ms, ms);

    const std::wstring host = wide(req.host);
    const Handle connect(WinHttpConnect(session.get(), host.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0));
    if (!connect.ok()) {
        return std::unexpected(NetError::Failed);
    }
    const std::wstring verb = wide(body ? POST : GET), path = wide(req.path);
    const Handle request(WinHttpOpenRequest(connect.get(), verb.c_str(), path.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                            WINHTTP_FLAG_SECURE));
    if (!request.ok()) {
        return std::unexpected(NetError::Failed);
    }
    DWORD off = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_AUTHENTICATION;
    const BOOL set = WinHttpSetOption(request.get(), WINHTTP_OPTION_DISABLE_FEATURE, &off, sizeof(DWORD));
    // Revoked server certificates count as a failed connection.
    DWORD revocation = WINHTTP_ENABLE_SSL_REVOCATION;
    const BOOL checked = WinHttpSetOption(request.get(), WINHTTP_OPTION_ENABLE_FEATURE, &revocation, sizeof(DWORD));
    if (set == 0 || checked == 0) {
        return std::unexpected(NetError::Failed);
    }

    BOOL sent = 0;
    if (!body) {
        sent = WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
    } else {
        const std::wstring header = wide(content::header(body->content));
        // Rust `u32::try_from`.
        if (body->bytes.size() > 0xFFFF'FFFF) {
            return std::unexpected(NetError::TooLarge);
        }
        const DWORD len = static_cast<DWORD>(body->bytes.size());
        // Header length in characters, without the final NUL.
        const DWORD chars = static_cast<DWORD>(header.size());
        sent = WinHttpSendRequest(request.get(), header.c_str(), chars, const_cast<uint8_t*>(body->bytes.data()), len, len, 0);
    }
    // The timeouts are per phase: the whole request is bounded here.
    if (sent == 0 || Clock::now() - start > req.timeout) {
        return std::unexpected(NetError::Failed);
    }
    if (WinHttpReceiveResponse(request.get(), nullptr) == 0 || Clock::now() - start > req.timeout) {
        return std::unexpected(NetError::Failed);
    }
    const auto status = status_of(request);
    if (!status) {
        return std::unexpected(status.error());
    }
    std::optional<std::string> location = location_of(request);

    // The receive timeout is per read: the whole body is bounded here.
    std::vector<uint8_t> data;
    std::vector<uint8_t> buf(CHUNK, 0);
    while (true) {
        if (Clock::now() - start > req.timeout) {
            return std::unexpected(NetError::Failed);
        }
        DWORD read = 0;
        if (WinHttpReadData(request.get(), buf.data(), static_cast<DWORD>(CHUNK), &read) == 0) {
            return std::unexpected(NetError::Failed);
        }
        if (read == 0) {
            break;
        }
        // `read` never exceeds CHUNK, the size handed in.
        const size_t got = std::min(static_cast<size_t>(read), CHUNK);
        if (data.size() + got > req.limit) {
            return std::unexpected(NetError::TooLarge);
        }
        data.insert(data.end(), buf.begin(), buf.begin() + static_cast<ptrdiff_t>(got));
    }
    return Reply{*status, std::move(location), std::move(data)};
}

} // namespace

std::expected<Reply, NetError> get(const Fetch& req) {
    return send(req, std::nullopt);
}

std::expected<Reply, NetError> post(const Fetch& req, std::span<const uint8_t> body) {
    return send(req, Body{body, Content::Text});
}

// POST of a body of the given kind.
std::expected<Reply, NetError> post_as(const Fetch& req, std::span<const uint8_t> body, Content content) {
    return send(req, Body{body, content});
}

} // namespace platform::net
