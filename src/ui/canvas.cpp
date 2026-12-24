#include "canvas.h"

#include <algorithm>
#include <cmath>

static uint32_t rgb(COLORREF c) { return (uint32_t)(GetRValue(c) << 16 | GetGValue(c) << 8 | GetBValue(c)); }

// Puts the glyphs of a layout on the canvas.
class GlyphPainter : public IDWriteTextRenderer {
public:
    GlyphPainter(IDWriteBitmapRenderTarget* t, IDWriteRenderingParams* p, COLORREF c) : target_(t), params_(p), color_(c) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** out) override
    {
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; } // lives in the stack
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE IsPixelSnappingDisabled(void*, BOOL* off) override
    {
        *off = FALSE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetCurrentTransform(void*, DWRITE_MATRIX* m) override { return target_->GetCurrentTransform(m); }
    HRESULT STDMETHODCALLTYPE GetPixelsPerDip(void*, FLOAT* v) override
    {
        *v = 1;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DrawGlyphRun(void*, FLOAT x, FLOAT y, DWRITE_MEASURING_MODE mode, const DWRITE_GLYPH_RUN* run, const DWRITE_GLYPH_RUN_DESCRIPTION*, IUnknown*) override
    {
        return target_->DrawGlyphRun(x, y, mode, run, params_, color_, nullptr);
    }
    HRESULT STDMETHODCALLTYPE DrawUnderline(void*, FLOAT, FLOAT, const DWRITE_UNDERLINE*, IUnknown*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE DrawStrikethrough(void*, FLOAT, FLOAT, const DWRITE_STRIKETHROUGH*, IUnknown*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE DrawInlineObject(void* context, FLOAT x, FLOAT y, IDWriteInlineObject* o, BOOL sideways, BOOL rtl, IUnknown* effect) override
    {
        return o->Draw(context, this, x, y, sideways, rtl, effect); // the "..."
    }

private:
    IDWriteBitmapRenderTarget* target_;
    IDWriteRenderingParams* params_;
    COLORREF color_;
};

bool Canvas::set_dpi(int dpi)
{
    // Not linked: Windows would take a DLL with this name from the folder of the program.
    const auto make = system_function_as<HRESULT(WINAPI*)(DWRITE_FACTORY_TYPE, REFIID, IUnknown**)>(L"dwrite.dll", "DWriteCreateFactory");
    if (!factory_ && (!make || FAILED(make(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(factory_.put()))) ||
                      FAILED(factory_->GetGdiInterop(interop_.put())) || FAILED(factory_->CreateRenderingParams(params_.put()))))
        return false;
    dpi_ = dpi;
    Com<IDWriteFontCollection> fonts;
    factory_->GetSystemFontCollection(fonts.put(), FALSE);
    const auto first = [&](const wchar_t* a, const wchar_t* b) { // a is only in Windows 11
        UINT32 i;
        BOOL found = FALSE;
        return fonts && SUCCEEDED(fonts->FindFamilyName(a, &i, &found)) && found ? a : b;
    };
    const wchar_t* text = first(L"Segoe UI Variable Text", L"Segoe UI");
    const wchar_t* display = first(L"Segoe UI Variable Display", L"Segoe UI");
    const wchar_t* icons = first(L"Segoe Fluent Icons", L"Segoe MDL2 Assets");
    const struct { const wchar_t* face; int size, weight; } all[(int)Font::Count] = {{display, 20, 600}, {display, 15, 600}, {text, 14, 400}, {text, 14, 600}, {text, 12, 400},
                                                                                     {L"Consolas", 12, 400}, {icons, 16, 400}, {icons, 12, 400}, {icons, 36, 400}};
    for (int i = 0; i < (int)Font::Count; i++) {
        if (FAILED(factory_->CreateTextFormat(all[i].face, nullptr, (DWRITE_FONT_WEIGHT)all[i].weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, all[i].size * dpi / 96.0f, L"en-us",
                                              fonts_[i].put())))
            return false;
        factory_->CreateEllipsisTrimmingSign(fonts_[i].get(), dots_[i].put());
    }
    return true;
}

bool Canvas::begin(HDC like, int width, int height, COLORREF back)
{
    if (width <= 0 || height <= 0)
        return false;
    if (!target_ || width > stride_ || height > h_ || width * height * 4 < stride_ * h_) {
        // A little bigger, so that dragging the border of the window does not create one each time.
        const int w = (width + 127) & ~63, h = (height + 127) & ~63;
        DIBSECTION dib;
        if (FAILED(interop_->CreateBitmapRenderTarget(like, (UINT32)w, (UINT32)h, target_.put())))
            return false;
        target_->SetPixelsPerDip(1);
        const Com<IDWriteBitmapRenderTarget1> gray = target_.as<IDWriteBitmapRenderTarget1>();
        if (gray)
            gray->SetTextAntialiasMode(DWRITE_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        dc_ = target_->GetMemoryDC();
        if (!GetObjectW(GetCurrentObject(dc_, OBJ_BITMAP), sizeof dib, &dib) || dib.dsBm.bmBitsPixel != 32) {
            target_.reset();
            return false;
        }
        px_ = static_cast<uint32_t*>(dib.dsBm.bmBits);
        stride_ = w;
        h_ = h;
    }
    w_ = width;
    GdiFlush();
    fill(RECT{0, 0, width, height}, back);
    return true;
}

void Canvas::copy_to(HDC dc, const RECT& r) const
{
    BitBlt(dc, r.left, r.top, r.right - r.left, r.bottom - r.top, dc_, r.left, r.top, SRCCOPY);
}

void Canvas::fill(const RECT& r, COLORREF c)
{
    const int l = std::max(0L, r.left), t = std::max(0L, r.top), right = std::min<int>(w_, r.right), b = std::min<int>(h_, r.bottom);
    const uint32_t v = rgb(c);
    for (int y = t; y < b && l < right; y++)
        std::fill(px_ + (size_t)y * stride_ + l, px_ + (size_t)y * stride_ + right, v);
}

static uint32_t mix(uint32_t below, uint32_t over, int a) // a from 0 to 256
{
    const uint32_t rb = ((below & 0xFF00FF) * (256 - a) + (over & 0xFF00FF) * a) >> 8, g = ((below & 0xFF00) * (256 - a) + (over & 0xFF00) * a) >> 8;
    return (rb & 0xFF00FF) | (g & 0xFF00);
}

void Canvas::round(const RECT& r, int radius, COLORREF c)
{
    radius = std::min({(long)radius, (r.right - r.left) / 2, (r.bottom - r.top) / 2});
    if (radius <= 0)
        return fill(r, c);
    fill(RECT{r.left, r.top + radius, r.right, r.bottom - radius}, c);
    const uint32_t v = rgb(c);
    for (int i = 0; i < radius; i++) {
        const int rows[2] = {(int)r.top + i, (int)r.bottom - 1 - i};
        const float dy = radius - i - 0.5f;
        for (const int y : rows) {
            if (y < 0 || y >= h_)
                continue;
            fill(RECT{r.left + radius, y, r.right - radius, y + 1}, c);
            uint32_t* row = px_ + (size_t)y * stride_;
            for (int k = 0; k < radius; k++) {
                const float dx = radius - k - 0.5f, cover = radius + 0.5f - std::sqrt(dx * dx + dy * dy);
                const int a = (int)(std::min(1.0f, std::max(0.0f, cover)) * 256);
                for (const int x : {(int)r.left + k, (int)r.right - 1 - k})
                    if (x >= 0 && x < w_ && a)
                        row[x] = mix(row[x], v, a);
            }
        }
    }
}

void Canvas::box(const RECT& r, int radius, COLORREF inside, COLORREF edge)
{
    const int line = std::max(1, dpi_ / 96);
    round(r, radius, edge);
    round(RECT{r.left + line, r.top + line, r.right - line, r.bottom - line}, radius - line, inside);
}

void Canvas::bitmap(const Bitmap& b, int x, int y, bool checkers)
{
    const int cell = s(8);
    const uint8_t* src = b.pixels.data.get();
    for (int j = std::max(0, -y); j < b.height && y + j < h_; j++) {
        uint32_t* row = px_ + (size_t)(y + j) * stride_;
        const uint8_t* p = src + (size_t)j * b.stride();
        for (int i = std::max(0, -x); i < b.width && x + i < w_; i++) {
            const uint8_t* q = p + i * 4;
            uint32_t back = row[x + i];
            if (checkers && q[3] < 255)
                back = ((i / cell + j / cell) & 1) ? 0xD8D8D8 : 0xFFFFFF;
            const uint32_t rest = 255 - q[3];
            const auto one = [&](int shift, uint8_t v) { return std::min<uint32_t>(255, v + ((back >> shift & 255) * rest + 127) / 255) << shift; };
            row[x + i] = one(0, q[0]) | one(8, q[1]) | one(16, q[2]);
        }
    }
}

Com<IDWriteTextLayout> Canvas::layout(Font f, const std::wstring& s, float w, float h, Align a, bool wrap, bool dots)
{
    Com<IDWriteTextLayout> l;
    if (FAILED(factory_->CreateTextLayout(s.c_str(), (UINT32)s.size(), fonts_[(int)f].get(), w, h, l.put())))
        return {};
    l->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
    l->SetTextAlignment(a == Align::Left ? DWRITE_TEXT_ALIGNMENT_LEADING : a == Align::Center ? DWRITE_TEXT_ALIGNMENT_CENTER : DWRITE_TEXT_ALIGNMENT_TRAILING);
    if (dots) {
        const DWRITE_TRIMMING t{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        l->SetTrimming(&t, dots_[(int)f].get());
    }
    return l;
}

void Canvas::text(Font f, const std::wstring& s, const RECT& r, COLORREF c, Align a)
{
    if (s.empty() || r.right <= r.left || r.bottom <= 0 || r.top >= h_)
        return;
    const Com<IDWriteTextLayout> l = layout(f, s, (float)(r.right - r.left), (float)(r.bottom - r.top), a, false, true);
    if (!l)
        return;
    l->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    GlyphPainter painter(target_.get(), params_.get(), c);
    l->Draw(nullptr, &painter, (float)r.left, (float)r.top);
}

int Canvas::width(Font f, const std::wstring& s)
{
    const Com<IDWriteTextLayout> l = layout(f, s, 1e5f, 1e5f, Align::Left, false, false);
    DWRITE_TEXT_METRICS m{};
    if (l)
        l->GetMetrics(&m);
    return (int)std::ceil(m.widthIncludingTrailingWhitespace);
}

int Canvas::paragraph(Font f, const std::wstring& s, const RECT& r, COLORREF c, bool measure_only, Align a, bool wrap)
{
    const float h = (float)std::max(1L, r.bottom - r.top);
    const Com<IDWriteTextLayout> l = layout(f, s, (float)std::max(1L, r.right - r.left), measure_only ? 1e5f : h, a, wrap, !measure_only);
    DWRITE_TEXT_METRICS m{};
    if (!l || FAILED(l->GetMetrics(&m)))
        return 0;
    if (!measure_only) {
        GlyphPainter painter(target_.get(), params_.get(), c);
        l->Draw(nullptr, &painter, (float)r.left, (float)r.top);
    }
    return (int)std::ceil(m.height);
}

std::wstring Canvas::middle(Font f, const std::wstring& s, int most)
{
    if (width(f, s) <= most)
        return s;
    size_t keep = s.size();
    for (size_t step = keep / 2; step; step = step > 1 ? (step + 1) / 2 : 0) {
        // Half of the time it goes too far and has to come back.
        const std::wstring t = s.substr(0, keep - keep / 3) + L"\u2026" + s.substr(s.size() - keep / 3);
        keep = width(f, t) > most ? (keep > step ? keep - step : 0) : std::min(s.size() - 1, keep + step);
    }
    while (keep && width(f, s.substr(0, keep - keep / 3) + L"\u2026" + s.substr(s.size() - keep / 3)) > most)
        keep--;
    return s.substr(0, keep - keep / 3) + L"\u2026" + s.substr(s.size() - keep / 3);
}
