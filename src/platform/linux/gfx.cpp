// Drawing driver over Cairo (shapes) and PangoCairo (text) on the
// drawing area's context. GTK hands the context in logical pixels with
// the monitor scale already applied, so coordinates are DIPs as is.
#include <gtk/gtk.h>

#include <cmath>
#include <numbers>

#include "platform/linux/internal.hpp"
#include "platform/platform.hpp"

namespace platform::gfx {

using ::gfx::Align;
using ::gfx::Color;
using ::gfx::Rect;
using ::gfx::Seg;
using ::gfx::Size;
using ::gfx::Weight;

namespace {

// Used when GTK reports no UI font.
constexpr std::string_view FALLBACK_FAMILY = "Sans";
constexpr double PI = std::numbers::pi;
constexpr double FRAC_PI_2 = std::numbers::pi / 2.0;

struct Channels {
    double r, g, b, a;
};

// `(r, g, b, a)` in `0.0..=1.0`.
Channels channels(Color c) {
    const auto ch = [&](uint32_t shift) { return static_cast<double>((c._0 >> shift) & 0xFF) / 255.0; };
    return {ch(16), ch(8), ch(0), static_cast<double>(c._1) / 255.0};
}

// Pango units from DIPs.
int32_t units(float v) {
    return util::to_int<int32_t>(std::round(static_cast<double>(v) * static_cast<double>(PANGO_SCALE)));
}

float dips(int32_t v) {
    return static_cast<float>(v) / static_cast<float>(PANGO_SCALE);
}

// Rust `f32::max` / `f64::min` / `f64::max`: NaN gives the other operand.
float maxf(float a, float b) {
    return std::fmax(a, b);
}

// Rounded rect path; the radius is clamped to half the shorter side.
void rounded(cairo_t* cr, Rect r, float radius) {
    const double x = r.x, y = r.y, w = maxf(r.w, 0.0f), h = maxf(r.h, 0.0f);
    const double k = std::fmax(std::fmin(std::fmin(static_cast<double>(radius), w / 2.0), h / 2.0), 0.0);
    cairo_new_path(cr);
    if (k == 0.0) {
        cairo_rectangle(cr, x, y, w, h);
        return;
    }
    // Clockwise from the top-right corner.
    cairo_arc(cr, x + w - k, y + k, k, -FRAC_PI_2, 0.0);
    cairo_arc(cr, x + w - k, y + h - k, k, 0.0, FRAC_PI_2);
    cairo_arc(cr, x + k, y + h - k, k, FRAC_PI_2, PI);
    cairo_arc(cr, x + k, y + k, k, PI, PI + FRAC_PI_2);
    cairo_close_path(cr);
}

// Replaces the context's current path with `segs`.
void add_path(cairo_t* cr, std::span<const Seg> segs) {
    const auto f = [](float v) { return static_cast<double>(v); };
    cairo_new_path(cr);
    for (const Seg& s : segs) {
        std::visit(util::overloaded{
                       [&](const ::gfx::seg::Move& m) { cairo_move_to(cr, f(m._0), f(m._1)); },
                       [&](const ::gfx::seg::Line& l) { cairo_line_to(cr, f(l._0), f(l._1)); },
                       [&](const ::gfx::seg::Curve& c) { cairo_curve_to(cr, f(c._0), f(c._1), f(c._2), f(c._3), f(c._4), f(c._5)); },
                       [&](const ::gfx::seg::Close&) { cairo_close_path(cr); },
                   },
                   static_cast<const Seg::variant&>(s));
    }
}

} // namespace

struct Gfx::Impl {
    // Reference to GTK's context for the current frame.
    cairo_t* cr = nullptr;
    // Text context of the current frame (font options of the target).
    PangoContext* text = nullptr;
    float width = 0.0f;
    float height = 0.0f;
    // Desktop UI font family, read once.
    std::optional<std::string> family;

    ~Impl() {
        end();
    }

    void end() {
        if (cr != nullptr) {
            cairo_destroy(cr);
            cr = nullptr;
        }
        if (text != nullptr) {
            g_object_unref(text);
            text = nullptr;
        }
    }

    cairo_t* set_fill(Color c) const {
        if (cr == nullptr) {
            return nullptr;
        }
        const Channels ch = channels(c);
        cairo_set_source_rgba(cr, ch.r, ch.g, ch.b, ch.a);
        return cr;
    }

    cairo_t* set_stroke(float width, Color c) const {
        cairo_t* out = set_fill(c);
        if (out == nullptr) {
            return nullptr;
        }
        cairo_set_line_width(out, width);
        cairo_set_line_join(out, CAIRO_LINE_JOIN_MITER);
        cairo_set_line_cap(out, CAIRO_LINE_CAP_BUTT);
        return out;
    }

    // Family of the desktop UI font (`gtk-font-name`, e.g. "Ubuntu 11").
    std::string font_family() {
        if (family) {
            return *family;
        }
        std::optional<std::string> found;
        if (GtkSettings* s = gtk_settings_get_default()) {
            gchar* name = nullptr;
            g_object_get(s, "gtk-font-name", &name, nullptr);
            if (name != nullptr) {
                PangoFontDescription* fd = pango_font_description_from_string(name);
                const char* f = pango_font_description_get_family(fd);
                if (f != nullptr && *f != '\0') {
                    found = std::string(f);
                }
                pango_font_description_free(fd);
                g_free(name);
            }
        }
        family = found.value_or(std::string(FALLBACK_FAMILY));
        return *family;
    }

    // New description; the caller frees it.
    PangoFontDescription* font(Size size, Weight weight) {
        PangoFontDescription* fd = pango_font_description_new();
        pango_font_description_set_family(fd, font_family().c_str());
        // Absolute: the type ramp is in DIPs, independent of font DPI.
        pango_font_description_set_absolute_size(fd, static_cast<double>(::gfx::size::px(size)) * PANGO_SCALE);
        PangoWeight w = PANGO_WEIGHT_NORMAL;
        switch (weight) {
        case Weight::Normal:
            w = PANGO_WEIGHT_NORMAL;
            break;
        case Weight::Semibold:
            w = PANGO_WEIGHT_SEMIBOLD;
            break;
        case Weight::Bold:
            w = PANGO_WEIGHT_BOLD;
            break;
        }
        pango_font_description_set_weight(fd, w);
        return fd;
    }
};

Gfx::Gfx(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Gfx::Gfx(Gfx&&) noexcept = default;
Gfx& Gfx::operator=(Gfx&&) noexcept = default;
Gfx::~Gfx() = default;

Gfx Gfx::new_() {
    return Gfx(std::make_unique<Impl>());
}

void Gfx::begin(cairo_t* cr, float w, float h) {
    impl_->end();
    impl_->width = w;
    impl_->height = h;
    impl_->text = pango_cairo_create_context(cr);
    impl_->cr = cairo_reference(cr);
}

void Gfx::end() {
    impl_->end();
}

void Gfx::release() {
    impl_->family = std::nullopt;
}

void Gfx::clear(Color c) const {
    cairo_t* cr = impl_->set_fill(c);
    if (cr == nullptr) {
        return;
    }
    cairo_rectangle(cr, 0.0, 0.0, impl_->width, impl_->height);
    cairo_fill(cr);
}

void Gfx::fill(Rect r, float radius, Color c) const {
    cairo_t* cr = impl_->set_fill(c);
    if (cr == nullptr) {
        return;
    }
    rounded(cr, r, radius);
    cairo_fill(cr);
}

void Gfx::stroke(Rect r, float radius, float width, Color c) const {
    cairo_t* cr = impl_->set_stroke(width, c);
    if (cr == nullptr) {
        return;
    }
    // Inset by half the stroke so the border stays inside `r`.
    rounded(cr, r.inset(width / 2.0f), radius);
    cairo_stroke(cr);
}

void Gfx::circle(float cx, float cy, float radius, Color c) const {
    cairo_t* cr = impl_->set_fill(c);
    if (cr == nullptr) {
        return;
    }
    cairo_new_path(cr);
    cairo_arc(cr, cx, cy, maxf(radius, 0.0f), 0.0, 2.0 * PI);
    cairo_fill(cr);
}

void Gfx::ring(float cx, float cy, float radius, float width, Color c) const {
    cairo_t* cr = impl_->set_stroke(width, c);
    if (cr == nullptr) {
        return;
    }
    cairo_new_path(cr);
    cairo_arc(cr, cx, cy, maxf(radius, 0.0f), 0.0, 2.0 * PI);
    cairo_stroke(cr);
}

void Gfx::line(float x0, float y0, float x1, float y1, float width, Color c) const {
    const std::pair<float, float> pts[] = {{x0, y0}, {x1, y1}};
    polyline(pts, width, c);
}

void Gfx::polyline(std::span<const std::pair<float, float>> pts, float width, Color c) const {
    if (pts.empty()) {
        return;
    }
    std::vector<Seg> segs = {::gfx::seg::Move{pts[0].first, pts[0].second}};
    for (const auto& [x, y] : pts.subspan(1)) {
        segs.push_back(::gfx::seg::Line{x, y});
    }
    stroke_path(segs, width, c);
}

void Gfx::fill_path(std::span<const Seg> segs, Color c) const {
    cairo_t* cr = impl_->set_fill(c);
    if (cr == nullptr) {
        return;
    }
    add_path(cr, segs);
    cairo_fill(cr);
}

void Gfx::stroke_path(std::span<const Seg> segs, float width, Color c) const {
    cairo_t* cr = impl_->set_stroke(width, c);
    if (cr == nullptr) {
        return;
    }
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    add_path(cr, segs);
    cairo_stroke(cr);
}

void Gfx::text(std::string_view s, Rect r, Size size, Weight weight, Align align, Color c) {
    PangoFontDescription* font = impl_->font(size, weight);
    cairo_t* cr = impl_->set_fill(c);
    if (cr == nullptr || impl_->text == nullptr) {
        pango_font_description_free(font);
        return;
    }
    PangoLayout* layout = pango_layout_new(impl_->text);
    pango_layout_set_font_description(layout, font);
    pango_font_description_free(font);
    pango_layout_set_width(layout, units(maxf(r.w, 0.0f)));
    if (::gfx::size::tracking(size) > 0.0f) {
        PangoAttrList* attrs = pango_attr_list_new();
        pango_attr_list_insert(attrs, pango_attr_letter_spacing_new(units(::gfx::size::tracking(size))));
        pango_layout_set_attributes(layout, attrs);
        pango_attr_list_unref(attrs);
    }
    pango_layout_set_text(layout, s.data(), static_cast<int>(s.size()));

    if (align == Align::Wrap) {
        // Wraps at word boundaries inside the rect, top-left first line.
        pango_layout_set_wrap(layout, PANGO_WRAP_WORD);
        cairo_move_to(cr, r.x, r.y);
        pango_cairo_show_layout(cr, layout);
        g_object_unref(layout);
        return;
    }

    // One line, centered vertically; a line too long ends in "…".
    pango_layout_set_single_paragraph_mode(layout, TRUE);
    pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
    PangoAlignment a = PANGO_ALIGN_LEFT;
    if (align == Align::Center) {
        a = PANGO_ALIGN_CENTER;
    } else if (align == Align::Right) {
        a = PANGO_ALIGN_RIGHT;
    }
    pango_layout_set_alignment(layout, a);
    PangoRectangle ink;
    PangoRectangle logical;
    pango_layout_get_extents(layout, &ink, &logical);
    const float y = r.y + (r.h - dips(logical.height)) / 2.0f;
    cairo_move_to(cr, r.x, y);
    pango_cairo_show_layout(cr, layout);
    g_object_unref(layout);
}

} // namespace platform::gfx
