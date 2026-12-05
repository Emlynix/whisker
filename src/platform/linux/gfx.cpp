// Drawing driver over Cairo (shapes) and PangoCairo (text) on the
// drawing area's context. GTK hands the context in logical pixels with
// the monitor scale already applied, so coordinates are DIPs as is.
#include <fontconfig/fontconfig.h>
#include <gtk/gtk.h>
#include <sys/stat.h>

#include <cmath>
#include <cstdlib>
#include <mutex>
#include <numbers>

#include "fonts.hpp"
#include "platform/linux/internal.hpp"
#include "platform/platform.hpp"

namespace platform::gfx {

using ::gfx::Align;
using ::gfx::Color;
using ::gfx::Face;
using ::gfx::Rect;
using ::gfx::Seg;
using ::gfx::Size;
using ::gfx::Weight;

namespace {

namespace fs = std::filesystem;

// Folder under the user's cache dir the bundled fonts are unpacked to.
constexpr std::string_view FONT_DIR = "whisker/fonts";
// Bytes of a pixel of an off-window frame: B, G, R, A.
constexpr size_t PIXEL_BYTES = 4;
constexpr double PI = std::numbers::pi;
constexpr double FRAC_PI_2 = std::numbers::pi / 2.0;

// `$XDG_CACHE_HOME`, else `~/.cache`.
std::optional<fs::path> cache_dir() {
    const auto set = [](const char* name) -> std::optional<fs::path> {
        const char* v = std::getenv(name);
        if (v == nullptr || *v == '\0') {
            return std::nullopt;
        }
        return fs::path(v);
    };
    if (auto d = set("XDG_CACHE_HOME")) {
        return d;
    }
    return set("HOME").transform([](const fs::path& h) { return h / ".cache"; });
}

// Rust `std::fs::metadata(path).is_ok_and(|m| m.len() == len)`.
bool has_size(const fs::path& path, size_t len) {
    struct stat st{};
    return ::stat(path.c_str(), &st) == 0 && static_cast<uint64_t>(st.st_size) == len;
}

// Makes the bundled fonts known to fontconfig, which reads fonts from
// files only: they are unpacked into the cache folder once. Without a
// folder to write to, Pango falls back to the desktop's fonts.
void load_fonts() {
    const auto cache = cache_dir();
    if (!cache) {
        return;
    }
    const fs::path dir = *cache / FONT_DIR;
    std::error_code e;
    fs::create_directories(dir, e);
    for (const auto& [name, data] : ::fonts::FILES) {
        const fs::path path = dir / name;
        // A file of another size is from another version.
        const bool fresh = has_size(path, data.size());
        const std::string_view bytes(reinterpret_cast<const char*>(data.data()), data.size());
        if (!fresh && sys::write_file(path, bytes)) {
            continue;
        }
        // Rust `CString::new` refuses an inner NUL.
        if (path.native().find('\0') != std::string::npos) {
            continue;
        }
        // A NUL-terminated path; fontconfig copies it; a null config is the current one.
        FcConfigAppFontAddFile(nullptr, reinterpret_cast<const FcChar8*>(path.c_str()));
    }
}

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
    // Surface of an off-window frame (`begin_offscreen`); owned reference.
    cairo_surface_t* memory = nullptr;
    // Pixels of the last off-window frame.
    std::vector<uint8_t> pixels;

    ~Impl() {
        end();
        drop_memory();
    }

    void drop_memory() {
        if (memory != nullptr) {
            cairo_surface_destroy(memory);
            memory = nullptr;
        }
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

    // New description; the caller frees it.
    PangoFontDescription* font(Size size, Weight weight) {
        PangoFontDescription* fd = pango_font_description_new();
        std::string_view family = ::fonts::UI_FAMILY;
        switch (::gfx::size::face(size)) {
        case Face::Ui:
            family = ::fonts::UI_FAMILY;
            break;
        case Face::Mono:
            family = ::fonts::MONO_FAMILY;
            break;
        }
        pango_font_description_set_family(fd, std::string(family).c_str());
        // Absolute: the type ramp is in DIPs, independent of font DPI.
        pango_font_description_set_absolute_size(fd, static_cast<double>(::gfx::size::px(size)) * PANGO_SCALE);
        PangoWeight w = PANGO_WEIGHT_NORMAL;
        switch (weight) {
        case Weight::Normal:
            w = PANGO_WEIGHT_NORMAL;
            break;
        case Weight::Medium:
            w = PANGO_WEIGHT_MEDIUM;
            break;
        case Weight::Semibold:
        case Weight::Bold:
            w = PANGO_WEIGHT_SEMIBOLD;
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
    // Before the first text layout: Pango lists fonts once. Once per
    // process: a second add duplicates every font in fontconfig's config
    // while Pango's font thread may be reading it.
    static std::once_flag fonts;
    std::call_once(fonts, load_fonts);
    return Gfx(std::make_unique<Impl>());
}

std::optional<Gfx> Gfx::offscreen() {
    return Gfx::new_();
}

bool Gfx::begin_offscreen(uint32_t w, uint32_t h, float scale) {
    cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, static_cast<int>(w), static_cast<int>(h));
    if (cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(surface);
        return false;
    }
    cairo_t* cr = cairo_create(surface);
    if (cairo_status(cr) != CAIRO_STATUS_SUCCESS) {
        cairo_destroy(cr);
        cairo_surface_destroy(surface);
        return false;
    }
    cairo_scale(cr, scale, scale);
    begin(cr, static_cast<float>(w) / scale, static_cast<float>(h) / scale);
    // `begin` keeps its own reference.
    cairo_destroy(cr);
    impl_->drop_memory();
    impl_->memory = surface;
    return true;
}

std::optional<std::span<const uint8_t>> Gfx::end_offscreen() {
    // The context goes first: the pixels are read through the only
    // reference to the surface.
    end();
    cairo_surface_t* surface = std::exchange(impl_->memory, nullptr);
    if (surface == nullptr) {
        return std::nullopt;
    }
    cairo_surface_flush(surface);
    const size_t stride = static_cast<size_t>(cairo_image_surface_get_stride(surface));
    const size_t w = static_cast<size_t>(cairo_image_surface_get_width(surface));
    const size_t h = static_cast<size_t>(cairo_image_surface_get_height(surface));
    const unsigned char* data = cairo_image_surface_get_data(surface);
    if (cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS || data == nullptr) {
        cairo_surface_destroy(surface);
        return std::nullopt;
    }

    // A row may be padded; the caller gets rows of exactly `w` pixels.
    impl_->pixels.clear();
    for (size_t y = 0; y < h; y++) {
        const unsigned char* row = data + y * stride;
        impl_->pixels.insert(impl_->pixels.end(), row, row + w * PIXEL_BYTES);
    }
    cairo_surface_destroy(surface);
    return std::span<const uint8_t>(impl_->pixels);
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

// Nothing to free between frames: the context is per frame.
void Gfx::release() {}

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
    if (::gfx::size::tracking(size) != 0.0f) {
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

#ifdef WHISKER_TESTS
#include "test.hpp"

using platform::gfx::Gfx;

TEST_CASE("bundled_fonts_register_once") {
    // Fonts the app added to fontconfig's current config.
    const auto app_fonts = [] {
        const FcFontSet* s = FcConfigGetFonts(nullptr, FcSetApplication);
        return s != nullptr ? s->nfont : 0;
    };
    (void)Gfx::new_();
    const int first = app_fonts();
    (void)Gfx::new_();
    (void)Gfx::offscreen();
    CHECK_EQ(app_fonts(), first);
}

#endif
