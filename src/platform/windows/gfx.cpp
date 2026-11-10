// Drawing driver over Direct2D + DirectWrite (both ship with Windows).
// Works in device-independent pixels; the render target handles DPI.
#include "gfx.hpp"

#include "platform/windows/internal.hpp"

#include <d2d1.h>
#include <dwrite.h>
#include <dwrite_1.h>

#include <algorithm>
#include <map>
#include <tuple>
#include <vector>

#include "util.hpp"

namespace platform::gfx {

namespace {

using ::gfx::Align;
using ::gfx::Color;
using ::gfx::Face;
using ::gfx::Rect;
using ::gfx::Seg;
using ::gfx::Size;
using ::gfx::Weight;
using win::Com;

// Windows 11 UI font in its optical cuts; Windows 10 has only Segoe UI.
constexpr const wchar_t* FONT_TEXT = L"Segoe UI Variable Text";
constexpr const wchar_t* FONT_DISPLAY = L"Segoe UI Variable Display";
constexpr const wchar_t* FONT_FALLBACK = L"Segoe UI";
constexpr const wchar_t* LOCALE = L"sk-SK";
constexpr float BASE_DPI = 96.0f;

D2D1_RECT_F rect(Rect r) {
    return D2D1_RECT_F{r.x, r.y, r.x + r.w, r.y + r.h};
}

D2D1_COLOR_F color(Color c) {
    const auto ch = [&](uint32_t shift) { return static_cast<float>((c._0 >> shift) & 0xFF) / 255.0f; };
    return D2D1_COLOR_F{ch(16), ch(8), ch(0), static_cast<float>(c._1) / 255.0f};
}

D2D1_POINT_2F pt(float x, float y) {
    return D2D1_POINT_2F{x, y};
}

// `name` if the system has that font family, else Segoe UI.
const wchar_t* family_or_fallback(IDWriteFactory* dw, const wchar_t* name) {
    Com<IDWriteFontCollection> fonts;
    if (FAILED(dw->GetSystemFontCollection(fonts.put(), FALSE))) {
        return FONT_FALLBACK;
    }
    if (!fonts) {
        return FONT_FALLBACK;
    }
    UINT32 index = 0;
    BOOL exists = FALSE;
    if (FAILED(fonts->FindFamilyName(name, &index, &exists)) || !exists) {
        return FONT_FALLBACK;
    }
    return name;
}

} // namespace

struct Gfx::Impl {
    HWND hwnd = nullptr;
    Com<ID2D1Factory> d2d;
    Com<IDWriteFactory> dw;
    Com<ID2D1HwndRenderTarget> rt;
    Com<ID2D1SolidColorBrush> brush;
    std::map<std::tuple<Size, Weight, Align>, Com<IDWriteTextFormat>> formats;
    // Font family of `Face::Text` and `Face::Display`.
    const wchar_t* text_font = FONT_FALLBACK;
    const wchar_t* display_font = FONT_FALLBACK;
    // Round caps and joins for paths and polylines.
    Com<ID2D1StrokeStyle> round;
    float dpi = BASE_DPI;

    bool ensure_target(uint32_t w, uint32_t h);
    template <class F>
    void paint(Color c, F f) const;
    Com<ID2D1PathGeometry> geometry(std::span<const Seg> segs) const;
    IDWriteTextFormat* format(Size size, Weight weight, Align align);
    void tracked(const std::wstring& utf16, IDWriteTextFormat* f, Rect r, float spacing, Color c) const;
};

Gfx::Gfx(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Gfx::Gfx(Gfx&&) noexcept = default;
Gfx& Gfx::operator=(Gfx&&) noexcept = default;
Gfx::~Gfx() = default;

std::optional<Gfx> Gfx::new_(HWND__* hwnd) {
    auto s = std::make_unique<Impl>();
    s->hwnd = hwnd;
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), nullptr, reinterpret_cast<void**>(s->d2d.put())))) {
        return std::nullopt;
    }
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(s->dw.put())))) {
        return std::nullopt;
    }
    s->text_font = family_or_fallback(s->dw.get(), FONT_TEXT);
    s->display_font = family_or_fallback(s->dw.get(), FONT_DISPLAY);
    D2D1_STROKE_STYLE_PROPERTIES props = {};
    props.startCap = D2D1_CAP_STYLE_ROUND;
    props.endCap = D2D1_CAP_STYLE_ROUND;
    props.dashCap = D2D1_CAP_STYLE_ROUND;
    props.lineJoin = D2D1_LINE_JOIN_ROUND;
    props.miterLimit = 10.0f;
    // A missing style only loses the round ends (Rust `.ok()`).
    if (FAILED(s->d2d->CreateStrokeStyle(&props, nullptr, 0, s->round.put()))) {
        s->round.reset();
    }
    return Gfx(std::move(s));
}

// Frees the render target while the window is hidden; rebuilt on next paint.
void Gfx::release() {
    impl_->rt.reset();
    impl_->brush.reset();
    impl_->formats.clear();
}

void Gfx::set_dpi(uint32_t dpi) {
    impl_->dpi = static_cast<float>(dpi);
    if (impl_->rt) {
        impl_->rt->SetDpi(impl_->dpi, impl_->dpi);
    }
}

void Gfx::resize(uint32_t w, uint32_t h) {
    if (impl_->rt) {
        const D2D1_SIZE_U size = {w, h};
        impl_->rt->Resize(&size);
    }
}

bool Gfx::Impl::ensure_target(uint32_t w, uint32_t h) {
    if (rt) {
        return true;
    }
    // Software rasterizer: a small window doesn't need the GPU driver stack,
    // which alone costs ~40 MB of memory.
    D2D1_RENDER_TARGET_PROPERTIES props = {};
    props.type = D2D1_RENDER_TARGET_TYPE_SOFTWARE;
    props.dpiX = dpi;
    props.dpiY = dpi;
    D2D1_HWND_RENDER_TARGET_PROPERTIES hprops = {};
    hprops.hwnd = hwnd;
    hprops.pixelSize = D2D1_SIZE_U{w, h};
    hprops.presentOptions = D2D1_PRESENT_OPTIONS_NONE;
    Com<ID2D1HwndRenderTarget> target;
    if (FAILED(d2d->CreateHwndRenderTarget(&props, &hprops, target.put()))) {
        return false;
    }
    Com<ID2D1SolidColorBrush> b;
    const D2D1_COLOR_F black = color(Color::rgb(0));
    if (FAILED(target->CreateSolidColorBrush(&black, nullptr, b.put()))) {
        return false;
    }
    target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);

    rt = std::move(target);
    brush = std::move(b);
    return true;
}

// Starts a frame for a client area of `w` x `h` physical pixels.
bool Gfx::begin(uint32_t w, uint32_t h) {
    if (!impl_->ensure_target(w, h)) {
        return false;
    }
    impl_->rt->BeginDraw();
    return true;
}

// Ends the frame; a lost device drops the target so the next frame rebuilds it.
void Gfx::end() {
    if (!impl_->rt) {
        return;
    }
    if (FAILED(impl_->rt->EndDraw(nullptr, nullptr))) {
        impl_->rt.reset();
        impl_->brush.reset();
    }
}

template <class F>
void Gfx::Impl::paint(Color c, F f) const {
    if (!rt || !brush) {
        return;
    }
    const D2D1_COLOR_F col = color(c);
    brush->SetColor(&col);
    f(rt.get(), brush.get());
}

void Gfx::clear(Color c) const {
    if (impl_->rt) {
        const D2D1_COLOR_F col = color(c);
        impl_->rt->Clear(&col);
    }
}

void Gfx::fill(Rect r, float radius, Color c) const {
    const D2D1_ROUNDED_RECT rr = {rect(r), radius, radius};
    impl_->paint(c, [&](ID2D1HwndRenderTarget* rt, ID2D1SolidColorBrush* b) { rt->FillRoundedRectangle(&rr, b); });
}

void Gfx::stroke(Rect r, float radius, float width, Color c) const {
    // Inset by half the stroke so the border stays inside `r`.
    const Rect in = r.inset(width / 2.0f);
    const D2D1_ROUNDED_RECT rr = {rect(in), radius, radius};
    impl_->paint(c, [&](ID2D1HwndRenderTarget* rt, ID2D1SolidColorBrush* b) { rt->DrawRoundedRectangle(&rr, b, width, nullptr); });
}

void Gfx::circle(float cx, float cy, float radius, Color c) const {
    const D2D1_ELLIPSE e = {pt(cx, cy), radius, radius};
    impl_->paint(c, [&](ID2D1HwndRenderTarget* rt, ID2D1SolidColorBrush* b) { rt->FillEllipse(&e, b); });
}

void Gfx::ring(float cx, float cy, float radius, float width, Color c) const {
    const D2D1_ELLIPSE e = {pt(cx, cy), radius, radius};
    impl_->paint(c, [&](ID2D1HwndRenderTarget* rt, ID2D1SolidColorBrush* b) { rt->DrawEllipse(&e, b, width, nullptr); });
}

void Gfx::line(float x0, float y0, float x1, float y1, float width, Color c) const {
    const D2D1_POINT_2F p0 = pt(x0, y0), p1 = pt(x1, y1);
    impl_->paint(c, [&](ID2D1HwndRenderTarget* rt, ID2D1SolidColorBrush* b) { rt->DrawLine(p0, p1, b, width, nullptr); });
}

// Connected line with round joins (icons, chart).
void Gfx::polyline(std::span<const std::pair<float, float>> pts, float width, Color c) const {
    if (pts.empty()) {
        return;
    }
    std::vector<Seg> segs;
    segs.reserve(pts.size());
    segs.push_back(::gfx::seg::Move{pts[0].first, pts[0].second});
    for (const auto& [x, y] : pts.subspan(1)) {
        segs.push_back(::gfx::seg::Line{x, y});
    }
    stroke_path(segs, width, c);
}

void Gfx::fill_path(std::span<const Seg> segs, Color c) const {
    const Com<ID2D1PathGeometry> geo = impl_->geometry(segs);
    if (!geo) {
        return;
    }
    impl_->paint(c, [&](ID2D1HwndRenderTarget* rt, ID2D1SolidColorBrush* b) { rt->FillGeometry(geo.get(), b, nullptr); });
}

void Gfx::stroke_path(std::span<const Seg> segs, float width, Color c) const {
    const Com<ID2D1PathGeometry> geo = impl_->geometry(segs);
    if (!geo) {
        return;
    }
    ID2D1StrokeStyle* round = impl_->round.get();
    impl_->paint(c, [&](ID2D1HwndRenderTarget* rt, ID2D1SolidColorBrush* b) { rt->DrawGeometry(geo.get(), b, width, round); });
}

// Path geometry of `segs`; figures left open are still filled.
Com<ID2D1PathGeometry> Gfx::Impl::geometry(std::span<const Seg> segs) const {
    Com<ID2D1PathGeometry> geo;
    if (FAILED(d2d->CreatePathGeometry(geo.put()))) {
        return {};
    }
    Com<ID2D1GeometrySink> sink;
    if (FAILED(geo->Open(sink.put()))) {
        return {};
    }
    bool open = false;
    for (const Seg& s : segs) {
        if (const auto* m = std::get_if<::gfx::seg::Move>(&s)) {
            if (open) {
                sink->EndFigure(D2D1_FIGURE_END_OPEN);
            }
            sink->BeginFigure(pt(m->_0, m->_1), D2D1_FIGURE_BEGIN_FILLED);
            open = true;
            continue;
        }
        // A segment before any `Move` has no start point.
        if (!open) {
            continue;
        }
        if (const auto* l = std::get_if<::gfx::seg::Line>(&s)) {
            sink->AddLine(pt(l->_0, l->_1));
        } else if (const auto* cv = std::get_if<::gfx::seg::Curve>(&s)) {
            const D2D1_BEZIER_SEGMENT b = {pt(cv->_0, cv->_1), pt(cv->_2, cv->_3), pt(cv->_4, cv->_5)};
            sink->AddBezier(&b);
        } else if (std::holds_alternative<::gfx::seg::Close>(s)) {
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            open = false;
        }
    }
    if (open) {
        sink->EndFigure(D2D1_FIGURE_END_OPEN);
    }
    if (FAILED(sink->Close())) {
        return {};
    }
    return geo;
}

// Cached text format; owned by `formats`, valid until `release`.
IDWriteTextFormat* Gfx::Impl::format(Size size, Weight weight, Align align) {
    const auto key = std::tuple{size, weight, align};
    if (const auto it = formats.find(key); it != formats.end()) {
        return it->second.get();
    }

    DWRITE_FONT_WEIGHT w = DWRITE_FONT_WEIGHT_NORMAL;
    switch (weight) {
    case Weight::Normal:
        w = DWRITE_FONT_WEIGHT_NORMAL;
        break;
    case Weight::Semibold:
        w = DWRITE_FONT_WEIGHT_SEMI_BOLD;
        break;
    case Weight::Bold:
        w = DWRITE_FONT_WEIGHT_BOLD;
        break;
    }
    const wchar_t* family = ::gfx::size::face(size) == Face::Text ? text_font : display_font;
    Com<IDWriteTextFormat> f;
    if (FAILED(dw->CreateTextFormat(family, nullptr, w, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, ::gfx::size::px(size), LOCALE, f.put()))) {
        return nullptr;
    }

    DWRITE_TEXT_ALIGNMENT ta = DWRITE_TEXT_ALIGNMENT_LEADING;
    DWRITE_PARAGRAPH_ALIGNMENT pa = DWRITE_PARAGRAPH_ALIGNMENT_CENTER;
    DWRITE_WORD_WRAPPING wrap = DWRITE_WORD_WRAPPING_NO_WRAP;
    switch (align) {
    case Align::Left:
        break;
    case Align::Center:
        ta = DWRITE_TEXT_ALIGNMENT_CENTER;
        break;
    case Align::Right:
        ta = DWRITE_TEXT_ALIGNMENT_TRAILING;
        break;
    case Align::Wrap:
        pa = DWRITE_PARAGRAPH_ALIGNMENT_NEAR;
        wrap = DWRITE_WORD_WRAPPING_WRAP;
        break;
    }
    f->SetTextAlignment(ta);
    f->SetParagraphAlignment(pa);
    f->SetWordWrapping(wrap);

    // A line too long for its box ends in "…" instead of spilling out.
    if (align != Align::Wrap) {
        const DWRITE_TRIMMING trim = {DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        Com<IDWriteInlineObject> sign;
        if (SUCCEEDED(dw->CreateEllipsisTrimmingSign(f.get(), sign.put()))) {
            f->SetTrimming(&trim, sign.get());
        }
    }
    IDWriteTextFormat* out = f.get();
    formats.emplace(key, std::move(f));
    return out;
}

void Gfx::text(std::string_view s, Rect r, Size size, Weight weight, Align align, Color c) {
    IDWriteTextFormat* f = impl_->format(size, weight, align);
    if (f == nullptr) {
        return;
    }
    const std::wstring utf16 = win::wide(s);
    if (::gfx::size::tracking(size) > 0.0f) {
        impl_->tracked(utf16, f, r, ::gfx::size::tracking(size), c);
        return;
    }
    const D2D1_RECT_F box = rect(r);
    const UINT32 len = static_cast<UINT32>(utf16.size());
    impl_->paint(c, [&](ID2D1HwndRenderTarget* rt, ID2D1SolidColorBrush* b) {
        rt->DrawText(utf16.c_str(), len, f, &box, b, D2D1_DRAW_TEXT_OPTIONS_NONE, DWRITE_MEASURING_MODE_NATURAL);
    });
}

// Letter-spaced text: spacing needs a text layout, `DrawText` has none.
void Gfx::Impl::tracked(const std::wstring& utf16, IDWriteTextFormat* f, Rect r, float spacing, Color c) const {
    const UINT32 len = static_cast<UINT32>(utf16.size());
    Com<IDWriteTextLayout> layout;
    if (FAILED(dw->CreateTextLayout(utf16.c_str(), len, f, std::max(r.w, 0.0f), std::max(r.h, 0.0f), layout.put()))) {
        return;
    }
    Com<IDWriteTextLayout1> spaced;
    if (SUCCEEDED(layout->QueryInterface(__uuidof(IDWriteTextLayout1), reinterpret_cast<void**>(spaced.put())))) {
        const DWRITE_TEXT_RANGE all = {0, len};
        spaced->SetCharacterSpacing(0.0f, spacing, 0.0f, all);
    }
    paint(c, [&](ID2D1HwndRenderTarget* rt, ID2D1SolidColorBrush* b) { rt->DrawTextLayout(pt(r.x, r.y), layout.get(), b, D2D1_DRAW_TEXT_OPTIONS_NONE); });
}

} // namespace platform::gfx
