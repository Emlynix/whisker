// Stand-ins for what view/kit, tui, mesh, profiles and pro call but is
// not ported yet (view.cpp, view/buttons.cpp, protocol, edition, the
// platform's Gfx). Only for linking their tests with tools/check.sh;
// delete once those modules exist.
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "edition.hpp"
#include "protocol.hpp"
#include "view/internal.hpp"

namespace platform {

bool dark_mode() {
    return false;
}

std::optional<std::string> user_locale() {
    return std::nullopt;
}

} // namespace platform

namespace platform::gfx {

void Gfx::fill(::gfx::Rect, float, ::gfx::Color) const {}
void Gfx::stroke(::gfx::Rect, float, float, ::gfx::Color) const {}
void Gfx::line(float, float, float, float, float, ::gfx::Color) const {}
void Gfx::polyline(std::span<const std::pair<float, float>>, float, ::gfx::Color) const {}
void Gfx::fill_path(std::span<const ::gfx::Seg>, ::gfx::Color) const {}
void Gfx::stroke_path(std::span<const ::gfx::Seg>, float, ::gfx::Color) const {}
void Gfx::text(std::string_view, ::gfx::Rect, ::gfx::Size, ::gfx::Weight, ::gfx::Align, ::gfx::Color) {}

} // namespace platform::gfx

namespace protocol {

size_t dpi_steps() {
    return 59;
}

uint32_t dpi_of(size_t index) {
    return static_cast<uint32_t>(200 + index * 100);
}

namespace effect {
bool has_speed(Effect) {
    return true;
}
} // namespace effect

} // namespace protocol

namespace edition {

Edition* lend() {
    return nullptr;
}

void give_back() {}

bool updates_off() {
    return false;
}

} // namespace edition

namespace view {

i18n::T title(Page) {
    return i18n::T::PageOverview;
}

Page nav(Page page) {
    return page;
}

std::vector<Page> nav_pages(const devices::Caps&) {
    return {};
}

std::vector<Stat> overview_stats(const View&) {
    return {};
}

std::pair<std::string, gfx::Color> status_line(const View&) {
    return {};
}

float text_w(std::string_view text, gfx::Size) {
    return static_cast<float>(text.size()) * 7.0f;
}

float text_link(Frame&, Act, std::string_view, float x, float) {
    return x;
}

float pro_tag(Frame&, float, float) {
    return 0.0f;
}

void glyph(const gfx::Gfx&, Glyph, float, float, gfx::Color) {}

Segment Segment::new_(Act act, std::string label, bool selected) {
    return Segment{act, std::move(label), {}, selected, Label::Value};
}

Segment Segment::named(Act act, std::string label, bool selected) {
    return Segment{act, std::move(label), {}, selected, Label::Name};
}

float SettingRow::height(float) const {
    return 0.0f;
}

bool Frame::button(Act, gfx::Rect) {
    return false;
}

void Frame::card(gfx::Rect) const {}

gfx::Rect Frame::panel(gfx::Rect r, std::string_view) {
    return r;
}

void Frame::panel_note(gfx::Rect, std::string_view) {}

void Frame::panel_link(gfx::Rect, Act, std::string_view) {}

void Frame::segments(gfx::Rect, std::span<const Segment>) {}

gfx::Rect Frame::row(float x, float y, float w, const SettingRow&, RowPlace) {
    return gfx::Rect::new_(x, y, w, 0.0f);
}

void Frame::push_button(Act, gfx::Rect, std::string_view, bool) {}

void Frame::dead_button(gfx::Rect, std::string_view) {}

namespace buttons {

std::string_view button_name(size_t) {
    return {};
}

std::string action_label(protocol::Action) {
    return {};
}

} // namespace buttons

} // namespace view
