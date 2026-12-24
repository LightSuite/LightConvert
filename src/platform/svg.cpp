#include <d2d1_3.h>
#include <dwrite_2.h>

#include <algorithm>
#include <cstring>

#include "engines.h"
#include "image.h"
#include "pdf_writer.h"
#include "svg_prepare.h"
#include "xml.h"

// Writes the outline of letters as path data.
class PathSink : public ID2D1SimplifiedGeometrySink {
public:
    std::string path;
    float x = 0, y = 0; // of the letters

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** out) override
    {
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; } // lives in the stack
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    void STDMETHODCALLTYPE SetFillMode(D2D1_FILL_MODE) override {}
    void STDMETHODCALLTYPE SetSegmentFlags(D2D1_PATH_SEGMENT) override {}
    void STDMETHODCALLTYPE BeginFigure(D2D1_POINT_2F p, D2D1_FIGURE_BEGIN) override
    {
        path += 'M';
        point(p);
    }
    void STDMETHODCALLTYPE AddLines(const D2D1_POINT_2F* p, UINT32 n) override
    {
        for (UINT32 i = 0; i < n; i++) {
            path += 'L';
            point(p[i]);
        }
    }
    void STDMETHODCALLTYPE AddBeziers(const D2D1_BEZIER_SEGMENT* b, UINT32 n) override
    {
        for (UINT32 i = 0; i < n; i++) {
            path += 'C';
            point(b[i].point1);
            point(b[i].point2);
            point(b[i].point3);
        }
    }
    void STDMETHODCALLTYPE EndFigure(D2D1_FIGURE_END) override { path += 'Z'; }
    HRESULT STDMETHODCALLTYPE Close() override { return S_OK; }

private:
    void point(D2D1_POINT_2F p) { path += pdf_number(p.x + x) + " " + pdf_number(p.y + y) + " "; }
};

class OutlineRenderer : public IDWriteTextRenderer {
public:
    PathSink sink;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** out) override
    {
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; } // lives in the stack
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE IsPixelSnappingDisabled(void*, BOOL* off) override
    {
        *off = TRUE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetCurrentTransform(void*, DWRITE_MATRIX* m) override
    {
        *m = DWRITE_MATRIX{1, 0, 0, 1, 0, 0};
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPixelsPerDip(void*, FLOAT* v) override
    {
        *v = 1;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DrawGlyphRun(void*, FLOAT x, FLOAT y, DWRITE_MEASURING_MODE, const DWRITE_GLYPH_RUN* r, const DWRITE_GLYPH_RUN_DESCRIPTION*, IUnknown*) override
    {
        sink.x = x;
        sink.y = y;
        return r->fontFace->GetGlyphRunOutline(r->fontEmSize, r->glyphIndices, r->glyphAdvances, r->glyphOffsets, r->glyphCount, r->isSideways, r->bidiLevel % 2, &sink);
    }
    HRESULT STDMETHODCALLTYPE DrawUnderline(void*, FLOAT, FLOAT, const DWRITE_UNDERLINE*, IUnknown*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE DrawStrikethrough(void*, FLOAT, FLOAT, const DWRITE_STRIKETHROUGH*, IUnknown*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE DrawInlineObject(void*, FLOAT, FLOAT, IDWriteInlineObject*, BOOL, BOOL, IUnknown*) override { return S_OK; }
};

// The first family of a CSS list that this computer has.
static std::wstring pick_family(IDWriteFontCollection* fonts, const std::string& list)
{
    for (size_t at = 0; at < list.size();) {
        const size_t comma = std::min(list.find(',', at), list.size());
        std::string name;
        for (const char c : list.substr(at, comma - at))
            if (c != '"' && c != '\'')
                name += c;
        at = comma + 1;
        while (!name.empty() && name[0] == ' ')
            name.erase(0, 1);
        while (!name.empty() && name.back() == ' ')
            name.pop_back();
        static const struct { const char* css; const wchar_t* font; } generic[] = {{"serif", L"Times New Roman"}, {"monospace", L"Consolas"}, {"cursive", L"Comic Sans MS"}, {"sans-serif", L"Arial"},
                                                                                   {"system-ui", L"Segoe UI"}, {"Helvetica", L"Arial"}};
        for (const auto& g : generic)
            if (name == g.css)
                return g.font;
        const std::wstring wide = widen(name);
        UINT32 index = 0;
        BOOL found = FALSE;
        if (fonts && !wide.empty() && SUCCEEDED(fonts->FindFamilyName(wide.c_str(), &index, &found)) && found)
            return wide;
    }
    return L"Arial";
}

namespace {

struct Direct2D {
    Com<ID2D1Factory> d2d;
    Com<IDWriteFactory> dwrite;

    bool init(std::wstring* error)
    {
        const auto make_d2d = system_function_as<HRESULT(WINAPI*)(D2D1_FACTORY_TYPE, REFIID, const D2D1_FACTORY_OPTIONS*, void**)>(L"d2d1.dll", "D2D1CreateFactory");
        const auto make_dwrite = system_function_as<HRESULT(WINAPI*)(DWRITE_FACTORY_TYPE, REFIID, IUnknown**)>(L"dwrite.dll", "DWriteCreateFactory");
        if (!make_d2d || FAILED(make_d2d(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), nullptr, d2d.put_void())) || !make_dwrite ||
            FAILED(make_dwrite(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(dwrite.put_void())))) {
            *error = L"SVG needs Direct2D, which is not available";
            return false;
        }
        return true;
    }

    std::string outline(const std::string& utf8, const SvgFont& f, double* advance) const
    {
        const std::wstring text = widen(utf8);
        Com<IDWriteFontCollection> fonts;
        Com<IDWriteTextFormat> format;
        Com<IDWriteTextLayout> layout;
        dwrite->GetSystemFontCollection(fonts.put(), FALSE);
        const float size = (float)std::max(0.1, std::min(f.size, 10000.0));
        DWRITE_TEXT_METRICS m{};
        DWRITE_LINE_METRICS line{};
        UINT32 lines = 0;
        if (FAILED(dwrite->CreateTextFormat(pick_family(fonts.get(), f.family).c_str(), nullptr, (DWRITE_FONT_WEIGHT)f.weight, f.italic ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL,
                                            DWRITE_FONT_STRETCH_NORMAL, size, L"", format.put())) ||
            FAILED(format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP)) || FAILED(dwrite->CreateTextLayout(text.c_str(), (UINT32)text.size(), format.get(), 1e6f, 1e6f, layout.put())) ||
            FAILED(layout->GetMetrics(&m)) || FAILED(layout->GetLineMetrics(&line, 1, &lines)))
            return "";
        *advance = m.widthIncludingTrailingWhitespace;
        OutlineRenderer r;
        layout->Draw(nullptr, &r, 0, -line.baseline);
        return std::move(r.sink.path);
    }

    bool draw(const std::string& xml, int w, int h, Com<IWICBitmap>* out, std::wstring* error) const
    {
        Com<ID2D1RenderTarget> target;
        Com<IStream> mem;
        Com<ID2D1SvgDocument> doc;
        const D2D1_RENDER_TARGET_PROPERTIES how =
            D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
        HRESULT hr = wic()->CreateBitmap((UINT)w, (UINT)h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, out->put());
        if (SUCCEEDED(hr))
            hr = d2d->CreateWicBitmapRenderTarget(out->get(), how, target.put());
        const Com<ID2D1DeviceContext5> dc = SUCCEEDED(hr) ? target.as<ID2D1DeviceContext5>() : Com<ID2D1DeviceContext5>();
        if (SUCCEEDED(hr) && !dc) {
            *error = L"SVG needs Windows 10 version 1703 or newer";
            return false;
        }
        LARGE_INTEGER zero{};
        if (SUCCEEDED(hr))
            hr = CreateStreamOnHGlobal(nullptr, TRUE, mem.put());
        if (SUCCEEDED(hr))
            hr = mem->Write(xml.data(), (ULONG)xml.size(), nullptr);
        if (SUCCEEDED(hr))
            hr = mem->Seek(zero, STREAM_SEEK_SET, nullptr);
        if (SUCCEEDED(hr))
            hr = dc->CreateSvgDocument(mem.get(), D2D1::SizeF((float)w, (float)h), doc.put());
        if (FAILED(hr)) {
            *error = hr == E_OUTOFMEMORY ? error_text(hr) : L"The drawing is damaged or uses SVG that LightConvert does not understand";
            return false;
        }
        dc->BeginDraw();
        dc->Clear(D2D1::ColorF(0, 0, 0, 0));
        dc->DrawSvgDocument(doc.get());
        hr = dc->EndDraw();
        if (FAILED(hr))
            *error = error_text(hr);
        return SUCCEEDED(hr);
    }
};

} // namespace

Result engine_svg(const Job& job)
{
    Result r;
    Buffer file;
    Direct2D direct;
    if (!read_file(job.input, &file, &r.error, 100 << 20) || !direct.init(&r.error))
        return r;
    const SvgPrepared svg =
        prepare_svg(decode_text(file.data.get(), file.size), [&](const std::string& text, const SvgFont& f, double* advance) { return direct.outline(text, f, advance); },
                    [&] { return job.cancelled(); });
    if (job.cancelled())
        return stopped();
    if (svg.xml.empty())
        return fail(svg.too_complex ? L"The drawing repeats its parts too many times to be drawn" : L"The file is not an SVG drawing");

    // A drawing has no fixed number of pixels, so the size asked for can also be bigger.
    const double side = std::max(svg.width, svg.height);
    const double want = job.options.max_side ? job.options.max_side : job.to == Fmt::Ico ? 256 : job.to == Fmt::Pdf ? std::max(side, 2480.0) : side;
    const double k = std::min(want, 16384.0) / side;
    Picture p;
    p.width = std::max(1, (int)(svg.width * k + 0.5));
    p.height = std::max(1, (int)(svg.height * k + 0.5));
    p.alpha = true;
    p.dpi_x = p.dpi_y = job.to == Fmt::Pdf ? 96 * k : 0;
    if (want > 16384)
        r.note(L"A drawing can have up to 16384 pixels on its longest side");
    const PixelMemory memory(job, p.width, p.height);
    if (job.cancelled())
        return stopped();
    Com<IWICBitmap> bitmap;
    if (!direct.draw(svg.xml, p.width, p.height, &bitmap, &r.error))
        return r;
    p.pixels = bitmap.as<IWICBitmapSource>();
    for (const std::wstring& n : svg.notes)
        r.note(n);
    if (job.cancelled())
        return stopped();

    if (job.to == Fmt::Pdf) {
        OutputFile out;
        if (!out.open(job, &r.error))
            return r;
        PdfWriter pdf([&](const uint8_t* d, size_t n) { return out.write(d, n); });
        const int id = add_picture(pdf, p, job.options, false, &r.error);
        if (!id)
            return r;
        double w, h;
        picture_points(p.width, p.height, p.dpi_x, p.dpi_y, &w, &h);
        pdf.page(w, h, "q " + pdf_number(w) + " 0 0 " + pdf_number(h) + " 0 0 cm /Im0 Do Q", "/XObject<</Im0 " + std::to_string(id) + " 0 R>>");
        pdf.finish(narrow(file_stem(job.input)));
        r.note(L"The drawing goes in the PDF as an image");
        out.commit(&r);
        return r;
    }
    OutputSet out(job);
    std::wstring path;
    if (!out.next(L"", &path, &r.error) || !encode_picture(p, job, path, &r.error))
        return r;
    if (job.to == Fmt::Jpg || job.to == Fmt::Bmp)
        r.note(std::wstring(L"Transparent areas are now ") + (job.options.black_background ? L"black" : L"white"));
    out.commit(&r);
    return r;
}
