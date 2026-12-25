#include <d2d1_3.h>
#include <dwrite_2.h>

#include <algorithm>
#include <cstring>

#include "engines.h"
#include "image.h"
#include "pdf_process.h"
#include "pdf_writer.h"
#include "svg_prepare.h"
#include "webp.h"
#include "xml.h"

static const size_t kMostOutline = 64 << 20; // bytes of one piece of text, that has up to 1000 letters

// Writes the outline of letters as path data. DirectWrite calls it, and no exception can go
// through its functions.
class PathSink : public ID2D1SimplifiedGeometrySink {
public:
    std::string path;
    float x = 0, y = 0; // of the letters
    bool failed = false;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** out) override
    {
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; } // lives in the stack
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    void STDMETHODCALLTYPE SetFillMode(D2D1_FILL_MODE) override {}
    void STDMETHODCALLTYPE SetSegmentFlags(D2D1_PATH_SEGMENT) override {}
    void STDMETHODCALLTYPE BeginFigure(D2D1_POINT_2F p, D2D1_FIGURE_BEGIN) override { add('M', &p, 1); }
    void STDMETHODCALLTYPE AddLines(const D2D1_POINT_2F* p, UINT32 n) override
    {
        for (UINT32 i = 0; i < n; i++)
            add('L', p + i, 1);
    }
    void STDMETHODCALLTYPE AddBeziers(const D2D1_BEZIER_SEGMENT* b, UINT32 n) override
    {
        for (UINT32 i = 0; i < n; i++)
            add('C', &b[i].point1, 3);
    }
    void STDMETHODCALLTYPE EndFigure(D2D1_FIGURE_END) override { add('Z', nullptr, 0); }
    HRESULT STDMETHODCALLTYPE Close() override { return S_OK; }

private:
    void add(char kind, const D2D1_POINT_2F* p, int n)
    {
        failed = failed || path.size() > kMostOutline;
        if (failed)
            return;
        try {
            path += kind;
            for (int i = 0; i < n; i++)
                path += pdf_number(p[i].x + x) + " " + pdf_number(p[i].y + y) + " ";
        } catch (const std::exception&) {
            failed = true;
        }
    }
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

// The first family of a CSS list that this computer has. Real lists have up to some 15.
static std::wstring pick_family(IDWriteFontCollection* fonts, const std::string& list)
{
    int tries = 0;
    for (size_t at = 0; at < list.size() && tries++ < 32;) {
        const size_t comma = std::min(list.find(',', at), list.size());
        size_t a = at, b = comma;
        while (a < b && list[a] == ' ')
            a++;
        while (b > a && list[b - 1] == ' ')
            b--;
        std::string name;
        for (const char c : list.substr(a, b - a))
            if (c != '"' && c != '\'')
                name += c;
        at = comma + 1;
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

// Turns text into paths.
struct Letters {
    Com<IDWriteFactory> dwrite;
    Com<IDWriteFontCollection> fonts;
    bool failed = false;

    std::string outline(const std::string& utf8, const SvgFont& f, double* advance)
    {
        if (!dwrite) {
            const auto make = system_function_as<HRESULT(WINAPI*)(DWRITE_FACTORY_TYPE, REFIID, IUnknown**)>(L"dwrite.dll", "DWriteCreateFactory");
            failed = !make || FAILED(make(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(dwrite.put_void())));
            if (failed)
                return "";
            dwrite->GetSystemFontCollection(fonts.put(), FALSE);
        }
        const std::wstring text = widen(utf8);
        Com<IDWriteTextFormat> format;
        Com<IDWriteTextLayout> layout;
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
        if (r.sink.failed)
            throw std::bad_alloc();
        return std::move(r.sink.path);
    }
};

Com<ID2D1Factory> direct2d(std::wstring* error)
{
    const auto make = system_function_as<HRESULT(WINAPI*)(D2D1_FACTORY_TYPE, REFIID, const D2D1_FACTORY_OPTIONS*, void**)>(L"d2d1.dll", "D2D1CreateFactory");
    Com<ID2D1Factory> d2d;
    if (!make || FAILED(make(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), nullptr, d2d.put_void())))
        *error = L"SVG needs Direct2D, which is not available";
    return d2d;
}

// Draws the drawing over a transparent picture, that starts with zeros.
bool draw(ID2D1Factory* d2d, const std::string& xml, IWICBitmap* to, int w, int h, std::wstring* error)
{
    Com<ID2D1RenderTarget> target;
    Com<IStream> mem;
    Com<ID2D1SvgDocument> doc;
    const D2D1_RENDER_TARGET_PROPERTIES how = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
    HRESULT hr = d2d->CreateWicBitmapRenderTarget(to, how, target.put());
    const Com<ID2D1DeviceContext5> dc = SUCCEEDED(hr) ? target.as<ID2D1DeviceContext5>() : Com<ID2D1DeviceContext5>();
    if (SUCCEEDED(hr) && !dc) {
        *error = L"SVG needs Windows 10 version 1703 or newer";
        return false;
    }
    LARGE_INTEGER zero{};
    if (SUCCEEDED(hr))
        hr = CreateStreamOnHGlobal(nullptr, TRUE, mem.put());
    if (SUCCEEDED(hr))
        hr = xml.size() < 0x7fffffff ? mem->Write(xml.data(), (ULONG)xml.size(), nullptr) : E_OUTOFMEMORY;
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

// Both processes make the same picture over the same memory.
Com<IWICBitmap> shared_picture(HANDLE pixels, int w, int h)
{
    Com<IWICBitmap> b;
    WICCreateBitmapFromSectionEx((UINT)w, (UINT)h, GUID_WICPixelFormat32bppPBGRA, pixels, (UINT)w * 4, 0, WICSectionAccessLevelReadWrite, b.put());
    return b;
}

// Pixels of a picture inside of the drawing, with the decoder that will read it.
double picture_pixels(const std::string& data)
{
    Com<IWICStream> s;
    Com<IWICBitmapDecoder> d;
    Com<IWICBitmapFrameDecode> f;
    UINT w = 0, h = 0;
    if (data.empty() || !wic() || FAILED(wic()->CreateStream(s.put())) || FAILED(s->InitializeFromMemory(reinterpret_cast<BYTE*>(const_cast<char*>(data.data())), (DWORD)data.size())) ||
        FAILED(wic()->CreateDecoderFromStream(s.get(), nullptr, WICDecodeMetadataCacheOnDemand, d.put())) || FAILED(d->GetFrame(0, f.put())) || FAILED(f->GetSize(&w, &h)))
        return 0;
    return (double)w * h;
}

struct Handle {
    HANDLE h = nullptr;
    ~Handle()
    {
        if (h)
            CloseHandle(h);
    }
};

// In another process, that can be stopped.
Com<IWICBitmap> draw_apart(const Job& job, const std::string& xml, int w, int h, int seconds, std::wstring* error)
{
    const uint64_t bytes = (uint64_t)w * h * 4;
    Handle pixels; // outlives the process, that could still be writing
    pixels.h = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, (DWORD)(bytes >> 32), (DWORD)bytes, nullptr);
    if (!pixels.h) {
        *error = last_error_text();
        return {};
    }
    PdfProcess child;
    if (!child.start(error, seconds))
        return {};
    SvgAsk ask{};
    memcpy(ask.magic, kSvgMagic, sizeof ask.magic);
    ask.width = w;
    ask.height = h;
    ask.pixels = child.give(pixels.h, FILE_MAP_READ | FILE_MAP_WRITE);
    ask.size = xml.size();
    PdfReply r{};
    if (ask.pixels && child.send(job, &ask, sizeof ask) && child.send(job, xml.data(), xml.size()) && child.receive(job, &r) && r.kind == PdfReply::Drawn)
        return shared_picture(pixels.h, w, h);
    if (child.too_big())
        *error = L"Drawing this needs more than " + std::to_wstring(kPdfMostGigabytes) + L" GB of memory. Simplify it in the program that made it";
    else if (child.too_slow())
        *error = L"The drawing takes too long, because too many of its parts cover each other. Simplify it in the program that made it";
    else if (r.kind == PdfReply::Failed && r.text[0])
        *error = r.text;
    else
        *error = L"The drawing is damaged or uses something that Windows cannot draw";
    return {};
}

} // namespace

bool draw_svg_for_parent(HANDLE pipe)
{
    SvgAsk ask;
    if (!pipe_read(pipe, &ask.width, sizeof ask - sizeof ask.magic) || ask.width < 1 || ask.height < 1 || ask.width > 16384 || ask.height > 16384 || ask.size > 1u << 30)
        return false;
    std::string xml(ask.size, 0);
    if (!pipe_read(pipe, &xml[0], xml.size()))
        return false;
    const Com<IWICBitmap> to = wic() ? shared_picture(reinterpret_cast<HANDLE>(ask.pixels), ask.width, ask.height) : Com<IWICBitmap>();
    std::wstring error;
    const Com<ID2D1Factory> d2d = direct2d(&error);
    if (to && d2d && draw(d2d.get(), xml, to.get(), ask.width, ask.height, &error))
        pipe_reply(pipe, PdfReply::Drawn);
    else
        pipe_reply(pipe, PdfReply::Failed, 0, 0, to ? error : error_text(E_OUTOFMEMORY));
    return true;
}

Result engine_svg(const Job& job)
{
    Result r;
    Letters letters;
    SvgPrepared svg;
    int seconds = 30; // of processor
    {
        Buffer file;
        if (!read_file(job.input, &file, &r.error, 100 << 20))
            return r;
        // The slowest real drawings are plots: one line with 300000 points, 8 MB, needs 31.
        seconds += (int)(file.size * 30 >> 20);
        const std::string text = decode_text(file.data.get(), file.size);
        svg = prepare_svg(text, [&](const std::string& t, const SvgFont& f, double* advance) { return letters.outline(t, f, advance); }, [&] { return job.cancelled(); }, picture_pixels);
    }
    if (job.cancelled())
        return stopped();
    if (letters.failed)
        return fail(L"The text of the drawing needs DirectWrite, which is not available");
    if (svg.xml.empty())
        return fail(svg.why == SvgPrepared::TooComplex ? L"The drawing has too many parts, or repeats them too many times, to be drawn"
                    : svg.why == SvgPrepared::BigImages ? L"The pictures inside of the drawing are too big to be drawn: they have more than 536 megapixels together"
                                                        : L"The file is not an SVG drawing");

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
    const PixelMemory memory(job, (uint64_t)p.width * p.height * 8 * webp_memory(job) + (uint64_t)(svg.image_pixels * 4.5));
    if (job.cancelled())
        return stopped();
    if (!wic())
        return fail(L"Windows Imaging Component is not available");
    // Another process takes some 30 ms more, as much as a small drawing, so it is only for the
    // ones that could need to be stopped.
    Com<ID2D1Factory> d2d; // until the end, when the file already has its name: closing it is slow
    Com<IWICBitmap> bitmap;
    if (!svg.quick(p.width, p.height)) {
        bitmap = draw_apart(job, svg.xml, p.width, p.height, seconds, &r.error);
    } else {
        d2d = direct2d(&r.error);
        if (!d2d)
            return r;
        const HRESULT hr = wic()->CreateBitmap((UINT)p.width, (UINT)p.height, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, bitmap.put());
        if (FAILED(hr))
            r.error = error_text(hr);
        else if (!draw(d2d.get(), svg.xml, bitmap.get(), p.width, p.height, &r.error))
            bitmap.reset();
    }
    if (!bitmap)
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
        const int id = add_picture(pdf, p, job, false, &r.error);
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
