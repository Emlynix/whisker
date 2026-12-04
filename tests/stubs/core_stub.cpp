// Stand-ins for platform functions, so the core test binary links while
// the backends are ported. No device is found, nothing goes over the
// network, no window exists. Delete each as its real implementation lands.
#include <chrono>
#include <cstdio>
#include <ctime>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <system_error>
#include <tuple>
#include <vector>

#include "hid_link.hpp"
#include "platform/platform.hpp"
#include "stats.hpp"

namespace platform {

std::optional<std::filesystem::path> config_dir() {
    return std::nullopt;
}

bool dark_mode() {
    return true;
}

std::optional<std::string> user_locale() {
    return std::nullopt;
}

// Local date, as the backends read it.
std::tuple<int64_t, int64_t, int64_t> today() {
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &now);
#else
    localtime_r(&now, &tm);
#endif
    return {tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday};
}

bool open_url(std::string_view) {
    return false;
}

std::optional<std::filesystem::path> current_exe() {
    return std::nullopt;
}

bool spawn(const std::filesystem::path&, std::string_view) {
    return false;
}

bool write_private(const std::filesystem::path&, std::string_view) {
    return false;
}

// `create_new` semantics, enough for the update swap tests.
bool write_new(const std::filesystem::path& path, std::span<const uint8_t> bytes) {
    std::error_code ec;
    if (std::filesystem::exists(path, ec)) {
        return false;
    }
    FILE* f = std::fopen(path.string().c_str(), "wb");
    if (f == nullptr) {
        return false;
    }
    const bool ok = std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
    return std::fclose(f) == 0 && ok;
}

namespace window {

void post(util::Job) {}

void invalidate() {}

std::optional<std::string> clipboard_text(size_t) {
    return std::nullopt;
}

} // namespace window

namespace gfx {

struct Gfx::Impl {};

Gfx::Gfx(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Gfx::Gfx(Gfx&&) noexcept = default;
Gfx& Gfx::operator=(Gfx&&) noexcept = default;
Gfx::~Gfx() = default;

std::optional<Gfx> Gfx::offscreen() {
    return std::nullopt;
}

bool Gfx::begin_offscreen(uint32_t, uint32_t, float) {
    return false;
}

std::optional<std::span<const uint8_t>> Gfx::end_offscreen() {
    return std::nullopt;
}

void Gfx::fill(::gfx::Rect, float, ::gfx::Color) const {}
void Gfx::stroke(::gfx::Rect, float, float, ::gfx::Color) const {}
void Gfx::polyline(std::span<const std::pair<float, float>>, float, ::gfx::Color) const {}
void Gfx::text(std::string_view, ::gfx::Rect, ::gfx::Size, ::gfx::Weight, ::gfx::Align, ::gfx::Color) {}

} // namespace gfx

namespace hid {

struct Channel::Impl {};

std::optional<::hid_link::ReportLayout> layout(std::string_view) {
    return std::nullopt;
}

std::vector<::hid_link::Interface> interfaces(uint16_t) {
    return {};
}

std::vector<::hid_link::Interface> mice() {
    return {};
}

Channel::Channel(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Channel::Channel(Channel&&) noexcept = default;
Channel& Channel::operator=(Channel&&) noexcept = default;
Channel::~Channel() = default;

std::optional<Channel> Channel::open(std::string_view) {
    return std::nullopt;
}

bool Channel::write(std::span<const uint8_t>, std::chrono::milliseconds) const {
    return false;
}

std::optional<std::vector<uint8_t>> Channel::read(size_t, std::chrono::milliseconds) const {
    return std::nullopt;
}

bool Channel::set_feature(std::span<const uint8_t>) const {
    return false;
}

bool Channel::get_feature(std::span<uint8_t>) const {
    return false;
}

} // namespace hid

namespace bluetooth {

std::optional<uint8_t> battery(std::string_view) {
    return std::nullopt;
}

std::optional<std::string> name(std::string_view) {
    return std::nullopt;
}

} // namespace bluetooth

namespace input {

void start(void (*)(const ::stats::MouseInput&)) {}

bool has_vendor(size_t, uint16_t) {
    return false;
}

} // namespace input

namespace net {

std::expected<Reply, NetError> get(const Fetch&) {
    return std::unexpected(NetError::Failed);
}

std::expected<Reply, NetError> post(const Fetch&, std::span<const uint8_t>) {
    return std::unexpected(NetError::Failed);
}

std::expected<Reply, NetError> post_as(const Fetch&, std::span<const uint8_t>, Content) {
    return std::unexpected(NetError::Failed);
}

} // namespace net

} // namespace platform
