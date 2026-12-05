// Drawing driver over Direct2D + DirectWrite (both ship with Windows).
// Works in device-independent pixels; the render target handles DPI.
#include "fonts.hpp"
#include "gfx.hpp"

#include "platform/windows/internal.hpp"

#include <d2d1.h>
#include <dwrite.h>
#include <dwrite_1.h>
#include <dwrite_3.h>

#include <algorithm>
#include <map>
#include <memory>
#include <mutex>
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

// The bundled families (`::fonts`), and the system ones used when
// they cannot be loaded (Windows 10 before 1703).
constexpr const wchar_t* FONT_UI = L"Inter";
constexpr const wchar_t* FONT_MONO = L"JetBrains Mono";
constexpr const wchar_t* FALLBACK_UI = L"Segoe UI";
constexpr const wchar_t* FALLBACK_MONO = L"Consolas";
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

// Builds the collection of the bundled fonts, read straight from the
// exe's memory; `None` where the system cannot do that.
Com<IDWriteFontCollection> build_fonts(IDWriteFactory* dw) {
    Com<IDWriteFactory5> dw5;
    if (FAILED(dw->QueryInterface(__uuidof(IDWriteFactory5), reinterpret_cast<void**>(dw5.put())))) {
        return {};
    }
    Com<IDWriteInMemoryFontFileLoader> loader;
    if (FAILED(dw5->CreateInMemoryFontFileLoader(loader.put())) || FAILED(dw5->RegisterFontFileLoader(loader.get()))) {
        return {};
    }
    Com<IDWriteFontSetBuilder1> builder;
    if (FAILED(dw5->CreateFontSetBuilder(builder.put()))) {
        return {};
    }
    for (const auto& [_, data] : ::fonts::FILES) {
        // The bytes are part of the exe: they outlive every use.
        Com<IDWriteFontFile> file;
        if (FAILED(loader->CreateInMemoryFontFileReference(dw, data.data(), static_cast<UINT32>(data.size()), nullptr, file.put()))) {
            return {};
        }
        if (FAILED(builder->AddFontFile(file.get()))) {
            return {};
        }
    }
    Com<IDWriteFontSet> set;
    if (FAILED(builder->CreateFontSet(set.put()))) {
        return {};
    }
    Com<IDWriteFontCollection1> collection;
    if (FAILED(dw5->CreateFontCollectionFromFontSet(set.get(), collection.put()))) {
        return {};
    }
    Com<IDWriteFontCollection> out;
    if (FAILED(collection->QueryInterface(__uuidof(IDWriteFontCollection), reinterpret_cast<void**>(out.put())))) {
        return {};
    }
    return out;
}

// The bundled fonts, built once per process: every `Gfx` shares the one
// DirectWrite factory, and each build registers another font loader on
// it that is never removed (one per off-window canvas of an edition).
//
// Never freed: the process ends without running destructors.
Com<IDWriteFontCollection> bundled_fonts(IDWriteFactory* dw) {
    static std::once_flag once;
    static Com<IDWriteFontCollection>* shared = nullptr;

    std::call_once(once, [&] { shared = new Com<IDWriteFontCollection>(build_fonts(dw)); });
    return *shared;
}

// Bytes of a pixel of the memory target: B, G, R, A.
constexpr size_t PIXEL_BYTES = 4;

// Memory target of an off-window `Gfx`: a top-down 32-bit bitmap in a
// memory DC, drawn to through a DC render target.
//
//  Gfx calls -> ID2D1DCRenderTarget -> memory DC -> DIB section `bits`
struct Memory {
    Com<ID2D1DCRenderTarget> rt;
    HDC dc = nullptr;
    HBITMAP bitmap = nullptr;
    // What the DC held before `bitmap`, put back before it is deleted.
    HGDIOBJ old = nullptr;
    uint8_t* bits = nullptr;
    uint32_t w = 0;
    uint32_t h = 0;
    float scale = 1.0f;

    Memory() = default;
    Memory(const Memory&) = delete;
    Memory& operator=(const Memory&) = delete;

    ~Memory() {
        // The handles were made by `new_` and are freed once.
        rt.reset();
        SelectObject(dc, old);
        DeleteObject(bitmap);
        DeleteDC(dc);
    }

    static std::unique_ptr<Memory> new_(ID2D1Factory* d2d, uint32_t w, uint32_t h, float scale);
};

std::unique_ptr<Memory> Memory::new_(ID2D1Factory* d2d, uint32_t w, uint32_t h, float scale) {
    // A side GDI cannot hold would make a bitmap of another size.
    constexpr uint32_t SIDE_MAX = 0x7FFF'FFFF;
    if (w == 0 || h == 0 || w > SIDE_MAX || h > SIDE_MAX) {
        return nullptr;
    }
    const LONG width = static_cast<LONG>(w), height = static_cast<LONG>(h);
    BITMAPINFO info = {};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    // Negative: the first row is the top one.
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    D2D1_RENDER_TARGET_PROPERTIES props = {};
    props.type = D2D1_RENDER_TARGET_TYPE_SOFTWARE;
    props.pixelFormat = D2D1_PIXEL_FORMAT{DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED};
    props.dpiX = BASE_DPI * scale;
    props.dpiY = BASE_DPI * scale;

    // Every handle made here is owned by the returned value or freed on
    // the way out.
    const HDC dc = CreateCompatibleDC(nullptr);
    if (dc == nullptr) {
        return nullptr;
    }
    void* bits = nullptr;
    const HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (bitmap == nullptr) {
        DeleteDC(dc);
        return nullptr;
    }
    const HGDIOBJ old = SelectObject(dc, bitmap);
    Com<ID2D1DCRenderTarget> rt;
    const RECT area = {0, 0, width, height};
    if (FAILED(d2d->CreateDCRenderTarget(&props, rt.put())) || FAILED(rt->BindDC(dc, &area))) {
        rt.reset();
        SelectObject(dc, old);
        DeleteObject(bitmap);
        DeleteDC(dc);
        return nullptr;
    }
    // Over a clear ground ClearType would leave color fringes.
    rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

    auto m = std::make_unique<Memory>();
    m->rt = std::move(rt);
    m->dc = dc;
    m->bitmap = bitmap;
    m->old = old;
    m->bits = static_cast<uint8_t*>(bits);
    m->w = w;
    m->h = h;
    m->scale = scale;
    return m;
}

} // namespace

struct Gfx::Impl {
    HWND hwnd = nullptr;
    Com<ID2D1Factory> d2d;
    Com<IDWriteFactory> dw;
    // What the frame is drawn to: the window's target or the memory one.
    Com<ID2D1RenderTarget> rt;
    // The window's target, for `resize`.
    Com<ID2D1HwndRenderTarget> window;
    // Off-window drawing (`begin_offscreen`).
    std::unique_ptr<Memory> memory;
    Com<ID2D1SolidColorBrush> brush;
    std::map<std::tuple<Size, Weight, Align>, Com<IDWriteTextFormat>> formats;
    // The bundled fonts; `None` = system fonts.
    Com<IDWriteFontCollection> fonts;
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
    s->fonts = bundled_fonts(s->dw.get());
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

// A `Gfx` without a window: frames go to memory (`begin_offscreen`).
std::optional<Gfx> Gfx::offscreen() {
    return new_(nullptr);
}

// Starts a frame of `w` x `h` physical pixels on a clear ground;
// `scale` physical pixels make one DIP.
bool Gfx::begin_offscreen(uint32_t w, uint32_t h, float scale) {
    Impl& s = *impl_;
    const bool fits = s.memory && s.memory->w == w && s.memory->h == h && s.memory->scale == scale;
    if (!fits) {
        s.rt.reset();
        s.brush.reset();
        s.memory = Memory::new_(s.d2d.get(), w, h, scale);
    }
    if (!s.memory) {
        return false;
    }

    Com<ID2D1RenderTarget> rt(s.memory->rt.get());
    rt->AddRef();
    if (!s.brush) {
        const D2D1_COLOR_F black = color(Color::rgb(0));
        if (FAILED(rt->CreateSolidColorBrush(&black, nullptr, s.brush.put()))) {
            s.brush.reset();
        }
    }
    rt->BeginDraw();
    const D2D1_COLOR_F clear = color(Color{0, 0});
    rt->Clear(&clear);
    s.rt = std::move(rt);
    return static_cast<bool>(s.brush);
}

// Ends the frame: its pixels as B, G, R, A bytes with the alpha
// multiplied in, rows from the top.
std::optional<std::span<const uint8_t>> Gfx::end_offscreen() {
    Impl& s = *impl_;
    if (!s.rt) {
        return std::nullopt;
    }
    const Com<ID2D1RenderTarget> rt = std::move(s.rt);
    s.rt = {};
    if (FAILED(rt->EndDraw(nullptr, nullptr))) {
        s.memory.reset();
        s.brush.reset();
        return std::nullopt;
    }
    if (!s.memory) {
        return std::nullopt;
    }
    const Memory& m = *s.memory;
    // What GDI still holds back must be in the bitmap before it is read.
    GdiFlush();
    const auto len = util::checked_mul(static_cast<size_t>(m.w), static_cast<size_t>(m.h)).and_then([](size_t n) { return util::checked_mul(n, PIXEL_BYTES); });
    if (!len) {
        return std::nullopt;
    }
    // The DIB section holds `len` bytes and lives as long as `memory`.
    return std::span<const uint8_t>(m.bits, *len);
}

// Frees the render target while the window is hidden; rebuilt on next paint.
void Gfx::release() {
    impl_->rt.reset();
    impl_->window.reset();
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
    if (impl_->window) {
        const D2D1_SIZE_U size = {w, h};
        impl_->window->Resize(&size);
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

    rt = Com<ID2D1RenderTarget>(target.get());
    rt->AddRef();
    window = std::move(target);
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
        impl_->window.reset();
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
    impl_->paint(c, [&](ID2D1RenderTarget* rt, ID2D1SolidColorBrush* b) { rt->FillRoundedRectangle(&rr, b); });
}

void Gfx::stroke(Rect r, float radius, float width, Color c) const {
    // Inset by half the stroke so the border stays inside `r`.
    const Rect in = r.inset(width / 2.0f);
    const D2D1_ROUNDED_RECT rr = {rect(in), radius, radius};
    impl_->paint(c, [&](ID2D1RenderTarget* rt, ID2D1SolidColorBrush* b) { rt->DrawRoundedRectangle(&rr, b, width, nullptr); });
}

void Gfx::circle(float cx, float cy, float radius, Color c) const {
    const D2D1_ELLIPSE e = {pt(cx, cy), radius, radius};
    impl_->paint(c, [&](ID2D1RenderTarget* rt, ID2D1SolidColorBrush* b) { rt->FillEllipse(&e, b); });
}

void Gfx::ring(float cx, float cy, float radius, float width, Color c) const {
    const D2D1_ELLIPSE e = {pt(cx, cy), radius, radius};
    impl_->paint(c, [&](ID2D1RenderTarget* rt, ID2D1SolidColorBrush* b) { rt->DrawEllipse(&e, b, width, nullptr); });
}

void Gfx::line(float x0, float y0, float x1, float y1, float width, Color c) const {
    const D2D1_POINT_2F p0 = pt(x0, y0), p1 = pt(x1, y1);
    impl_->paint(c, [&](ID2D1RenderTarget* rt, ID2D1SolidColorBrush* b) { rt->DrawLine(p0, p1, b, width, nullptr); });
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
    impl_->paint(c, [&](ID2D1RenderTarget* rt, ID2D1SolidColorBrush* b) { rt->FillGeometry(geo.get(), b, nullptr); });
}

void Gfx::stroke_path(std::span<const Seg> segs, float width, Color c) const {
    const Com<ID2D1PathGeometry> geo = impl_->geometry(segs);
    if (!geo) {
        return;
    }
    ID2D1StrokeStyle* round = impl_->round.get();
    impl_->paint(c, [&](ID2D1RenderTarget* rt, ID2D1SolidColorBrush* b) { rt->DrawGeometry(geo.get(), b, width, round); });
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
    case Weight::Medium:
        w = DWRITE_FONT_WEIGHT_MEDIUM;
        break;
    case Weight::Semibold:
    case Weight::Bold:
        w = DWRITE_FONT_WEIGHT_SEMI_BOLD;
        break;
    }
    const bool bundled = static_cast<bool>(fonts);
    const wchar_t* family = nullptr;
    switch (::gfx::size::face(size)) {
    case Face::Ui:
        family = bundled ? FONT_UI : FALLBACK_UI;
        break;
    case Face::Mono:
        family = bundled ? FONT_MONO : FALLBACK_MONO;
        break;
    }
    Com<IDWriteTextFormat> f;
    if (FAILED(dw->CreateTextFormat(family, fonts.get(), w, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, ::gfx::size::px(size), LOCALE, f.put()))) {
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
    if (::gfx::size::tracking(size) != 0.0f) {
        impl_->tracked(utf16, f, r, ::gfx::size::tracking(size), c);
        return;
    }
    const D2D1_RECT_F box = rect(r);
    const UINT32 len = static_cast<UINT32>(utf16.size());
    impl_->paint(c, [&](ID2D1RenderTarget* rt, ID2D1SolidColorBrush* b) {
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
    paint(c, [&](ID2D1RenderTarget* rt, ID2D1SolidColorBrush* b) { rt->DrawTextLayout(pt(r.x, r.y), layout.get(), b, D2D1_DRAW_TEXT_OPTIONS_NONE); });
}

} // namespace platform::gfx

#ifdef WHISKER_TESTS
#include "test.hpp"

namespace platform::gfx {

TEST_CASE("bundled_fonts_are_built_once") {
    Com<IDWriteFactory> dw;
    const HRESULT made = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(dw.put()));
    CHECK(SUCCEEDED(made));
    if (FAILED(made)) {
        return;
    }
    const Com<IDWriteFontCollection> first = bundled_fonts(dw.get());
    const Com<IDWriteFontCollection> second = bundled_fonts(dw.get());

    CHECK_NE(first.get(), nullptr);
    CHECK_EQ(first.get(), second.get());
}

} // namespace platform::gfx
#endif
