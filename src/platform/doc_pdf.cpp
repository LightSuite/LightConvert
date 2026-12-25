#include "document_io.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <map>

#include "image.h"
#include "jpeg_info.h"
#include "pdf_fonts.h"

// Everything here is in points, with y going down from the top of the page. Only what is
// written to the page turns it around.

static const char kLinkColor[] = "0.02 0.36 0.7 rg";

// ---- Pieces of a line ----

struct PdfPiece {
    PdfRun run;
    float x = 0, y = 0, w = 0, up = 0, down = 0; // up and down: from y, for links and backgrounds
    int image = -1;
    float fill = -1;                             // gray level of a background or of a line
    const std::string* link = nullptr;
};

struct PdfLine {
    float height = 0, base = 0; // base: from the top to the line of the letters
    std::vector<PdfPiece> pieces;
};

struct PdfStyle {
    float size = 11;
    bool bold = false;
    bool code = false;
    bool symbol = false; // boxes of tasks: the same drawing for both, never an emoji
    uint8_t align = 0;
    const char* color = "0 g";
};

// What a run needs to remember of its span. DirectWrite hands it back while drawing.
class PdfEffect : public IUnknown {
public:
    const Span* span = nullptr;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** out) override
    {
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; } // outlives the layout
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
};

// The space of an image between the letters.
class PdfPictureBox : public IDWriteInlineObject {
public:
    int image = -1;
    float w = 0, h = 0;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** out) override
    {
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; } // outlives the layout
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE Draw(void*, IDWriteTextRenderer*, FLOAT, FLOAT, BOOL, BOOL, IUnknown*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetMetrics(DWRITE_INLINE_OBJECT_METRICS* m) override
    {
        *m = DWRITE_INLINE_OBJECT_METRICS{w, h, h, FALSE};
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetOverhangMetrics(DWRITE_OVERHANG_METRICS* m) override
    {
        *m = DWRITE_OVERHANG_METRICS{0, 0, 0, 0};
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetBreakConditions(DWRITE_BREAK_CONDITION* before, DWRITE_BREAK_CONDITION* after) override
    {
        *before = *after = DWRITE_BREAK_CONDITION_NEUTRAL;
        return S_OK;
    }
};

// Receives what DirectWrite would draw and keeps it by lines.
class PdfRenderer : public IDWriteTextRenderer {
public:
    // ends: where each line ends in the text.
    PdfRenderer(PdfFonts& fonts, std::vector<PdfLine>& lines, const std::vector<UINT32>& ends, const char* color) : fonts_(fonts), lines_(lines), ends_(ends), color_(color) {}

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
    // Exceptions cannot go through the code of DirectWrite, in any of these.
    HRESULT STDMETHODCALLTYPE DrawGlyphRun(void*, FLOAT x, FLOAT y, DWRITE_MEASURING_MODE, const DWRITE_GLYPH_RUN* r, const DWRITE_GLYPH_RUN_DESCRIPTION* d, IUnknown* effect) override
    {
        try {
            if (d && r->glyphCount)
                letters(x, y, *r, *d, effect);
            else if (d && d->stringLength && d->string[d->stringLength - 1] == 0xAD && std::binary_search(ends_.begin(), ends_.end(), d->textPosition + d->stringLength))
                hyphen(x, y, *r, effect);
        } catch (const std::exception&) {
            return E_OUTOFMEMORY;
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DrawUnderline(void*, FLOAT x, FLOAT y, const DWRITE_UNDERLINE* u, IUnknown* effect) override
    {
        return stroke(x, y, u->width, u->offset, u->thickness, effect);
    }
    HRESULT STDMETHODCALLTYPE DrawStrikethrough(void*, FLOAT x, FLOAT y, const DWRITE_STRIKETHROUGH* u, IUnknown* effect) override
    {
        return stroke(x, y, u->width, u->offset, u->thickness, effect);
    }
    HRESULT STDMETHODCALLTYPE DrawInlineObject(void*, FLOAT x, FLOAT y, IDWriteInlineObject* object, BOOL, BOOL, IUnknown* effect) override
    {
        const PdfPictureBox* box = static_cast<PdfPictureBox*>(object);
        const Span* s = span(effect);
        PdfPiece p;
        PdfLine& line = at(y + box->h, &p.y);
        p.x = x;
        p.w = box->w;
        p.up = box->h;
        p.image = box->image;
        p.link = s && !s->link.empty() ? &s->link : nullptr;
        return add(line, p);
    }

private:
    static HRESULT add(PdfLine& line, PdfPiece& p)
    {
        try {
            line.pieces.push_back(std::move(p));
        } catch (const std::exception&) {
            return E_OUTOFMEMORY;
        }
        return S_OK;
    }
    void letters(float x, float y, const DWRITE_GLYPH_RUN& r, const DWRITE_GLYPH_RUN_DESCRIPTION& d, IUnknown* effect)
    {
        const Span* s = span(effect);
        const uint8_t style = s ? s->style : 0;
        PdfPiece p;
        p.run = fonts_.run(r, d, s && !s->link.empty() ? kLinkColor : color_);
        p.x = x + p.run.x;
        p.w = p.run.width;
        p.up = r.fontEmSize * 0.95f;
        p.down = r.fontEmSize * 0.28f;
        p.link = s && !s->link.empty() ? &s->link : nullptr;
        PdfLine& line = at(y, &p.y);
        p.y += rise(style, r.fontEmSize);
        if (style & kCode) {
            PdfPiece back;
            back.x = p.x - 1;
            back.y = p.y;
            back.w = p.w + 2;
            back.up = p.up;
            back.down = p.down;
            back.fill = 0.94f;
            line.pieces.insert(line.pieces.begin(), back);
        }
        line.pieces.push_back(std::move(p));
    }
    // DirectWrite breaks a word at its soft hyphen, but leaves the drawing of it to others.
    void hyphen(float x, float y, const DWRITE_GLYPH_RUN& r, IUnknown* effect)
    {
        const UINT32 c = '-';
        UINT16 glyph = 0;
        const UINT16 first = 0;
        DWRITE_GLYPH_METRICS m{};
        DWRITE_FONT_METRICS f{};
        r.fontFace->GetMetrics(&f);
        if (FAILED(r.fontFace->GetGlyphIndices(&c, 1, &glyph)) || !glyph || FAILED(r.fontFace->GetDesignGlyphMetrics(&glyph, 1, &m, FALSE)) || !f.designUnitsPerEm)
            return;
        const FLOAT advance = (FLOAT)m.advanceWidth * r.fontEmSize / f.designUnitsPerEm;
        const DWRITE_GLYPH_RUN run{r.fontFace, r.fontEmSize, 1, &glyph, &advance, nullptr, FALSE, r.bidiLevel};
        const DWRITE_GLYPH_RUN_DESCRIPTION text{L"", L"\xAD", 1, &first, 0};
        letters(x, y, run, text, effect);
    }
    static const Span* span(IUnknown* effect) { return effect ? static_cast<PdfEffect*>(effect)->span : nullptr; }
    static float rise(uint8_t style, float size) { return style & kSuper ? size * -0.5f : style & kSub ? size * 0.2f : 0; }

    // The line that has this height, and the height inside the line.
    PdfLine& at(float y, float* inside)
    {
        size_t i = 0;
        float top = 0;
        // Lines come in order, except the lines under and over the letters.
        if (y >= last_top_) {
            i = last_;
            top = last_top_;
        }
        while (i + 1 < lines_.size() && y >= top + lines_[i].height)
            top += lines_[i++].height;
        last_ = i;
        last_top_ = top;
        *inside = y - top;
        return lines_[i];
    }
    HRESULT stroke(float x, float y, float w, float offset, float thickness, IUnknown* effect)
    {
        const Span* s = span(effect);
        PdfPiece p;
        PdfLine& line = at(y, &p.y);
        p.x = x;
        p.w = w;
        p.up = -offset;
        p.down = offset + std::max(thickness, 0.4f);
        p.fill = 0;
        if (s && !s->link.empty())
            p.fill = 2; // the color of a link
        return add(line, p);
    }

    PdfFonts& fonts_;
    std::vector<PdfLine>& lines_;
    const std::vector<UINT32>& ends_;
    const char* color_;
    size_t last_ = 0;
    float last_top_ = 0;
};

namespace {

// ---- Pages ----

class DocPdf {
public:
    DocPdf(const Job& job, const Doc& doc, const ByteSink& out, std::vector<std::wstring>* notes) : job_(job), doc_(doc), pdf_(out), notes_(notes), fonts_(pdf_, notes) {}
    bool write(std::wstring* error);

private:
    struct Image {
        bool ready = false, bad = false;
        float w = 0, h = 0; // points
        int id = 0, turn = 1;
        JpegInfo jpeg;
        Picture picture;
    };
    struct Format {
        float size;
        bool bold, code, symbol;
        uint8_t align;
        Com<IDWriteTextFormat> format;
    };
    struct Cell {
        const TableCell* cell;
        int column, columns;
        size_t last_row;
        std::vector<PdfLine> lines;
        size_t next = 0;  // first line not written yet
        float top = 0;    // of its part in this page
        float left() const
        {
            float h = 0;
            for (size_t i = next; i < lines.size(); i++)
                h += lines[i].height;
            return h;
        }
    };

    bool stop() const { return job_.cancelled() || failed_ || !pdf_.ok(); }
    bool fail(const wchar_t* why = L"DirectWrite could not lay out the text. Close other programs and try again")
    {
        failed_ = why;
        return false;
    }
    // From 0 to 1 inside this block. The document was read before, and images are drawn after.
    void progress(double inside)
    {
        const double done = ((double)block_ + inside) / (double)std::max<size_t>(doc_.blocks.size(), 1);
        job_.report(0.5 + done * (job_.to == Fmt::Png || job_.to == Fmt::Jpg ? 0.25 : 0.5));
    }
    void note(const wchar_t* text)
    {
        if (std::find(notes_->begin(), notes_->end(), text) == notes_->end())
            notes_->push_back(text);
    }

    // Text to lines. Long text comes in parts: more(lines, last) returns false to stop.
    using More = std::function<bool(std::vector<PdfLine>& lines, bool last)>;
    bool lay(const std::vector<Span>& spans, const PdfStyle& style, float width, float most_h, const More& more);
    IDWriteTextFormat* format(const PdfStyle& s);
    Image& image(int index);
    bool picture_size(int index, float width, float height, float* w, float* h);

    // The page being written.
    void end_page(float need = 0);
    void fill(float x, float top, float w, float h, float gray, bool behind);
    void draw(const PdfLine& line, float x, float top);
    void draw_image(int index, float x, float top, float w, float h);
    int address(const std::string& to);
    void space(float h);
    void quotes(float top, float bottom, int count);

    void text_block(const Block& b);
    void marker(const Block& b, float x, const PdfLine& first);
    void table(const Block& b);
    void table_part(const Block& b, const std::vector<std::vector<int>>& places, int columns, int c0, int c1, const std::vector<float>& x, float size);
    float word_width(const std::string& s, bool bold, float* longest);

    const Job& job_;
    const Doc& doc_;
    PdfWriter pdf_;
    std::vector<std::wstring>* notes_;
    PdfFonts fonts_;
    std::wstring text_font_, code_font_;
    std::vector<Format> formats_;
    std::vector<Image> images_;
    Com<IDWriteFontFace> measure_[2];
    std::vector<uint16_t> widths_[2];

    float page_w_ = 0, page_h_ = 0, left_ = 0, right_ = 0, top_ = 0, bottom_ = 0, base_ = 11;
    float y_ = 0;
    bool empty_ = true; // nothing in this page yet
    const wchar_t* failed_ = nullptr;
    size_t block_ = 0;
    double pixels_ = 0; // of the images that were decoded
    PdfText back_, front_;
    struct Link { int action; float x, top, w, h; };
    std::vector<Link> links_;
    std::map<std::string, int> actions_; // the address of each link, once; 0 when it cannot be clicked
    // Headings with nothing under them yet, and where they start.
    struct Tail { bool on = false; float top = 0; size_t back = 0, front = 0, links = 0; };
    Tail tail_;
    std::vector<uint8_t> page_fonts_, page_images_;
};

const float kQuoteStep = 14;

IDWriteTextFormat* DocPdf::format(const PdfStyle& s)
{
    for (const Format& f : formats_)
        if (f.size == s.size && f.bold == s.bold && f.code == s.code && f.symbol == s.symbol && f.align == s.align)
            return f.format.get();
    Format f{s.size, s.bold, s.code, s.symbol, s.align, {}};
    wchar_t locale[LOCALE_NAME_MAX_LENGTH] = L"";
    GetUserDefaultLocaleName(locale, LOCALE_NAME_MAX_LENGTH);
    if (SUCCEEDED(fonts_.factory()->CreateTextFormat((s.symbol ? L"Segoe UI Symbol" : (s.code ? code_font_ : text_font_).c_str()), nullptr, s.bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                                     DWRITE_FONT_STRETCH_NORMAL, s.size, locale, f.format.put()))) {
        static const DWRITE_TEXT_ALIGNMENT how[] = {DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_TEXT_ALIGNMENT_TRAILING, DWRITE_TEXT_ALIGNMENT_JUSTIFIED};
        f.format->SetTextAlignment(how[s.align & 3]);
        f.format->SetIncrementalTabStop(s.size * 0.55f * 4);
    }
    formats_.push_back(f);
    return f.format.get();
}

static bool is_rtl(wchar_t c) { return (c >= 0x590 && c < 0x900) || (c >= 0xFB1D && c < 0xFE00) || (c >= 0xFE70 && c < 0xFEFF); }

bool DocPdf::lay(const std::vector<Span>& spans, const PdfStyle& style, float width, float most_h, const More& more)
{
    std::wstring text;
    std::vector<size_t> ends;
    std::vector<PdfEffect> effects(spans.size());
    std::vector<PdfPictureBox> boxes(spans.size());
    for (size_t i = 0; i < spans.size(); i++) {
        const Span& s = spans[i];
        effects[i].span = &s;
        if (s.image >= 0 && picture_size(s.image, width, most_h, &boxes[i].w, &boxes[i].h)) {
            boxes[i].image = s.image;
            text += L'\xFFFC';
        } else {
            text += widen(s.text);
        }
        ends.push_back(text.size());
    }
    // One line at the end of the text is not one more empty line.
    if (!text.empty() && text.back() == L'\n')
        text.pop_back();
    bool rtl = false;
    for (const wchar_t c : text)
        if (is_rtl(c) || (c >= 'A' && c < 0x590 && c != 0xD7)) {
            rtl = is_rtl(c);
            break;
        }

    IDWriteTextFormat* f = format(style);
    if (!f)
        return fail();
    const size_t most = 6000; // the cost of a layout grows with its text
    std::vector<PdfLine> lines;
    size_t first = 0; // the spans before this one are already in other parts
    for (size_t at = 0;;) {
        size_t n = std::min(most, text.size() - at);
        bool last = at + n == text.size(), whole = last;
        if (!last) {
            size_t cut = at + n - 1;
            while (cut > at + most / 2 && text[cut] != L'\n')
                cut--;
            if (text[cut] == L'\n') {
                n = cut - at; // the end of a line is the best place
                whole = true;
            } else if (IS_HIGH_SURROGATE(text[at + n - 1])) {
                n--;
            }
        }
        Com<IDWriteTextLayout> layout;
        if (FAILED(fonts_.factory()->CreateTextLayout(text.data() + at, (UINT32)n, f, std::max(width, 1.0f), 1e7f, layout.put())))
            return fail();
        if (rtl)
            layout->SetReadingDirection(DWRITE_READING_DIRECTION_RIGHT_TO_LEFT);
        while (first < spans.size() && ends[first] <= at)
            first++;
        for (size_t i = first, from = first ? ends[first - 1] : 0; i < spans.size() && from < at + n; from = ends[i++]) {
            const size_t a = std::max(from, at), b = std::min(ends[i], at + n);
            const Span& s = spans[i];
            if (a >= b || (!s.style && s.link.empty() && s.image < 0))
                continue;
            const DWRITE_TEXT_RANGE r{(UINT32)(a - at), (UINT32)(b - a)};
            if (boxes[i].image >= 0)
                layout->SetInlineObject(&boxes[i], r);
            if (s.style & kBold)
                layout->SetFontWeight(DWRITE_FONT_WEIGHT_BOLD, r);
            if (s.style & kItalic)
                layout->SetFontStyle(DWRITE_FONT_STYLE_ITALIC, r);
            if (s.style & kCode)
                layout->SetFontFamilyName(code_font_.c_str(), r);
            if (s.style & (kCode | kSuper | kSub))
                layout->SetFontSize(style.size * (s.style & (kSuper | kSub) ? 0.68f : 0.92f), r);
            if (s.style & kStrike)
                layout->SetStrikethrough(TRUE, r);
            if ((s.style & kUnderline) || (!s.link.empty() && boxes[i].image < 0))
                layout->SetUnderline(TRUE, r);
            layout->SetDrawingEffect(&effects[i], r);
        }
        UINT32 count = 0;
        layout->GetLineMetrics(nullptr, 0, &count);
        std::vector<DWRITE_LINE_METRICS> m(count);
        if (!count || FAILED(layout->GetLineMetrics(m.data(), count, &count)))
            return fail();
        lines.assign(count, PdfLine());
        std::vector<UINT32> line_ends;
        for (UINT32 i = 0, end = 0; i < count; i++) {
            lines[i].height = m[i].height;
            lines[i].base = m[i].baseline;
            line_ends.push_back(end += m[i].length);
        }
        PdfRenderer renderer(fonts_, lines, line_ends, style.color);
        if (FAILED(layout->Draw(nullptr, &renderer, 0, 0)))
            return fail();
        if (whole) {
            n += !last; // the line feed
        } else if (count > 1) {
            // The last line was cut anywhere: it starts the next part.
            lines.pop_back();
            n = 0;
            for (UINT32 i = 0; i + 1 < count; i++)
                n += m[i].length;
        }
        at += n;
        if (!more(lines, last))
            return false;
        if (last)
            return true;
    }
}

// ---- Images ----

// WIC does not complain about a PNG that is missing its end: it leaves that part blank.
static bool cut_png(const std::vector<uint8_t>& d)
{
    if (d.size() < 8 || memcmp(d.data(), "\x89PNG", 4))
        return false;
    for (uint64_t at = 8; at + 8 <= d.size();) {
        const uint8_t* h = d.data() + at;
        if (!memcmp(h + 4, "IEND", 4))
            return false;
        at += 12 + (uint64_t)((uint32_t)h[0] << 24 | h[1] << 16 | h[2] << 8 | h[3]);
    }
    return true;
}

// Decoding is slow, and a small file can say that it has any size.
const wchar_t kCutImage[] = L"An image is incomplete, so part of it may be missing";
const double kMostImage = 200e6, kMostImages = 1000e6;
// More detail than this cannot be seen, and takes time and space.
const double kImageDpi = 600;

DocPdf::Image& DocPdf::image(int index)
{
    Image& i = images_[(size_t)index];
    if (i.ready)
        return i;
    i.ready = true;
    const DocImage& d = doc_.images[(size_t)index];
    double w = 0, h = 0;
    if (read_jpeg_info(d.data.data(), d.data.size(), &i.jpeg) && i.jpeg.bits == 8 && (i.jpeg.components == 1 || i.jpeg.components == 3 || i.jpeg.components == 4) &&
        (double)i.jpeg.width * i.jpeg.height <= kMostImage) {
        i.turn = i.jpeg.orientation >= 1 && i.jpeg.orientation <= 8 ? i.jpeg.orientation : 1;
        const bool side = i.turn > 4;
        picture_points(side ? i.jpeg.height : i.jpeg.width, side ? i.jpeg.width : i.jpeg.height, i.jpeg.dpi_x, i.jpeg.dpi_y, &w, &h);
        if (!jpeg_end(d.data.data(), d.data.size()))
            note(kCutImage);
    } else {
        i.jpeg = JpegInfo();
        Com<IWICStream> stream;
        Com<IWICBitmapDecoder> decoder;
        Com<IWICBitmapFrameDecode> frame;
        UINT pw = 0, ph = 0;
        if (!d.data.empty() && d.data.size() < 0x7fffffff && SUCCEEDED(wic()->CreateStream(stream.put())) &&
            SUCCEEDED(stream->InitializeFromMemory(const_cast<BYTE*>(d.data.data()), (DWORD)d.data.size())) &&
            SUCCEEDED(wic()->CreateDecoderFromStream(stream.get(), nullptr, WICDecodeMetadataCacheOnDemand, decoder.put())) && SUCCEEDED(decoder->GetFrame(0, frame.put())) &&
            SUCCEEDED(frame->GetSize(&pw, &ph)) && pw && ph && (double)pw * ph <= std::min(kMostImage, kMostImages - pixels_)) {
            pixels_ += (double)pw * ph;
            if (cut_png(d.data))
                note(kCutImage);
            i.picture.pixels = frame.as<IWICBitmapSource>();
            i.picture.width = (int)pw;
            i.picture.height = (int)ph;
            i.picture.alpha = true; // white behind it, whatever its format
            frame->GetResolution(&i.picture.dpi_x, &i.picture.dpi_y);
            picture_points((int)pw, (int)ph, i.picture.dpi_x, i.picture.dpi_y, &w, &h);
        }
    }
    i.bad = w <= 0;
    const float dw = d.width > 0 && d.width < 1e6f ? d.width : 0, dh = d.height > 0 && d.height < 1e6f ? d.height : 0; // not infinite
    i.w = dw > 0 ? dw : (float)w;
    i.h = dh > 0 ? dh : dw > 0 && w > 0 ? (float)(h * dw / w) : (float)h;
    if (dh > 0 && dw <= 0 && h > 0)
        i.w = (float)(w * dh / h);
    if (i.bad && pixels_ > kMostImages * 0.9)
        note(L"The document has too many big images. The description of the last ones is in their place");
    else if (i.bad)
        note(L"An image could not be read. Its description is in its place");
    return i;
}

bool DocPdf::picture_size(int index, float width, float height, float* w, float* h)
{
    if (index >= (int)doc_.images.size())
        return false;
    const Image& i = image(index);
    if (i.bad)
        return false;
    const float k = std::min({1.0f, width / i.w, height / i.h});
    *w = i.w * k;
    *h = i.h * k;
    return true;
}

void DocPdf::draw_image(int index, float x, float top, float w, float h)
{
    Image& i = image(index);
    if (!i.id && !i.bad && !job_.cancelled()) { // one that was stopped has no pixels any more
        const DocImage& d = doc_.images[(size_t)index];
        std::wstring error;
        if (i.jpeg.width) {
            i.id = add_jpeg(pdf_, d.data.data(), d.data.size(), i.jpeg);
        } else {
            Picture& p = i.picture;
            const PixelMemory memory(job_, p.width, p.height);
            const double k = std::max(std::min((double)i.w, (double)right_ - left_) / p.width, std::min((double)i.h, (double)bottom_ - top_) / p.height) * kImageDpi / 72;
            Com<IWICBitmapScaler> small;
            if (k < 0.8 && SUCCEEDED(wic()->CreateBitmapScaler(small.put()))) {
                const int sw = std::max(1, (int)(p.width * k)), sh = std::max(1, (int)(p.height * k));
                const Com<IWICBitmapSource> plain = to_format(p.pixels.get(), GUID_WICPixelFormat32bppPBGRA);
                if (plain && SUCCEEDED(small->Initialize(plain.get(), (UINT)sw, (UINT)sh, WICBitmapInterpolationModeFant))) {
                    p.pixels = small.as<IWICBitmapSource>();
                    p.width = sw;
                    p.height = sh;
                    note(L"Images with more than 600 dots per inch have fewer now");
                }
            }
            i.id = add_picture(pdf_, p, job_, false, &error);
            p = Picture();
        }
        if (!i.id && !job_.cancelled()) {
            i.bad = true;
            note(L"An image is damaged and is not in the PDF");
        }
    }
    if (!i.id)
        return;
    // How each EXIF orientation is placed, in a square of side 1 that starts at the bottom.
    static const signed char turns[9][6] = {{1, 0, 0, 1, 0, 0}, {1, 0, 0, 1, 0, 0}, {-1, 0, 0, 1, 1, 0}, {-1, 0, 0, -1, 1, 1}, {1, 0, 0, -1, 0, 1},
                                            {0, -1, -1, 0, 1, 1}, {0, -1, 1, 0, 0, 1}, {0, 1, 1, 0, 0, 0}, {0, 1, -1, 0, 1, 0}};
    const signed char* a = turns[i.turn];
    const float at[6] = {a[0] * w, a[1] * h, a[2] * w, a[3] * h, x + a[4] * w, page_h_ - top - h + a[5] * h};
    front_ << "q ";
    for (const float v : at)
        front_ << v << " ";
    front_ << "cm /Im" << index << " Do Q\n";
    page_images_[(size_t)index] = 1;
}

// ---- Pages ----

// need: the height of what comes now. If there are headings before it, they go with it.
void DocPdf::end_page(float need)
{
    PdfText back, front;
    std::vector<Link> links;
    const float h = y_ - tail_.top;
    const bool move = tail_.on && need > 0 && tail_.top > top_ + 1 && h + need <= bottom_ - top_;
    if (move) {
        PdfText up;
        up << "q 1 0 0 1 0 " << tail_.top - top_ << " cm\n";
        back << up.s << back_.s.substr(tail_.back) << "Q\n";
        front << up.s << front_.s.substr(tail_.front) << "Q\n";
        back_.s.resize(tail_.back);
        front_.s.resize(tail_.front);
        links.assign(links_.begin() + (ptrdiff_t)tail_.links, links_.end());
        links_.resize(tail_.links);
        for (Link& l : links)
            l.top -= tail_.top - top_;
    }
    PdfText annotations;
    for (const Link& l : links_) {
        PdfText t;
        t << "<</Type/Annot/Subtype/Link/Border[0 0 0]/Rect[" << l.x << " " << page_h_ - l.top - l.h << " " << l.x + l.w << " " << page_h_ - l.top << "]/A " << l.action << " 0 R>>";
        annotations << pdf_.object(t.s) << " 0 R ";
    }
    PdfText use;
    use << "/Font<<";
    for (size_t i = 0; i < page_fonts_.size(); i++)
        if (page_fonts_[i])
            use << fonts_.resource((int)i);
    use << ">>/XObject<<";
    for (size_t i = 0; i < page_images_.size(); i++)
        if (page_images_[i])
            use << "/Im" << (double)i << " " << images_[i].id << " 0 R";
    use << ">>";
    pdf_.page(page_w_, page_h_, back_.s + front_.s, use.s, annotations.s);
    back_ = std::move(back);
    front_ = std::move(front);
    links_ = std::move(links);
    tail_ = Tail();
    if (move) { // with the same fonts and images, that it can use
        y_ = top_ + h;
        return;
    }
    page_fonts_.clear();
    std::fill(page_images_.begin(), page_images_.end(), 0);
    y_ = top_;
    empty_ = true;
}

void DocPdf::fill(float x, float top, float w, float h, float gray, bool behind)
{
    PdfText& to = behind ? back_ : front_;
    if (gray > 1)
        to << kLinkColor;
    else
        to << gray << " g";
    to << " " << x << " " << page_h_ - top - h << " " << w << " " << h << " re f\n";
}

// The object with the address of a link, or 0.
int DocPdf::address(const std::string& to)
{
    static const char* const kinds[] = {"http://", "https://", "mailto:", "ftp://", "tel:"};
    if (to.size() > 4000) {
        note(L"Links with more than 4000 characters are not clickable");
        return 0;
    }
    const auto known = actions_.find(to);
    if (known != actions_.end())
        return known->second;
    int& id = actions_[to];
    if (std::none_of(std::begin(kinds), std::end(kinds), [&](const char* k) { return !_strnicmp(to.c_str(), k, strlen(k)); })) {
        note(L"Links to other parts of the document or to files are not clickable");
        return 0;
    }
    std::string uri;
    char b[4];
    for (const char c : to) // an address in a PDF has only plain characters
        if (c > 32 && c < 127)
            uri += c;
        else {
            snprintf(b, sizeof b, "%%%02X", (unsigned char)c);
            uri += b;
        }
    return id = pdf_.object("<</S/URI/URI" + pdf_string(uri) + ">>");
}

void DocPdf::draw(const PdfLine& line, float x, float top)
{
    empty_ = false;
    for (size_t i = 0; i < line.pieces.size(); i++) {
        const PdfPiece& p = line.pieces[i];
        const float px = x + p.x, py = top + p.y;
        if (p.link) {
            // Runs of the same link that touch are one link. From right to left the first is the last.
            float from = p.x, to = p.x + p.w, up = p.up;
            const bool first = !i || line.pieces[i - 1].link != p.link;
            for (size_t k = i + 1; first && k < line.pieces.size() && line.pieces[k].link == p.link; k++) {
                from = std::min(from, line.pieces[k].x);
                to = std::max(to, line.pieces[k].x + line.pieces[k].w);
                up = std::max(up, line.pieces[k].up);
            }
            const int action = first ? address(*p.link) : 0;
            if (action)
                links_.push_back({action, x + from, py - up, to - from, up + p.down});
        }
        if (p.image >= 0) {
            draw_image(p.image, px, py - p.up, p.w, p.up);
        } else if (p.fill >= 0) {
            fill(px, py - p.up, p.w, p.up + p.down, p.fill, p.fill > 0 && p.fill <= 1);
        } else {
            if (!p.run.outline.s.empty())
                front_ << "q 1 0 0 1 " << px << " " << page_h_ - py << " cm " << p.run.outline.s << "Q\n";
            if (!p.run.text.s.empty()) {
                front_ << "BT " << (p.run.slant ? "1 0 0.3 1 " : "") << px << " " << page_h_ - py << (p.run.slant ? " Tm " : " Td ") << p.run.text.s << "ET\n";
                if (page_fonts_.size() <= (size_t)p.run.font)
                    page_fonts_.resize((size_t)p.run.font + 1);
                page_fonts_[(size_t)p.run.font] = 1;
            }
        }
    }
}

void DocPdf::quotes(float top, float bottom, int count)
{
    count = std::min(count, (int)((right_ - left_) * 0.6f / kQuoteStep)); // where the text starts, at most
    for (int i = 0; i < count; i++)
        fill(left_ + i * kQuoteStep, top, 2, bottom - top, 0.78f, true);
}

void DocPdf::space(float h)
{
    if (!empty_)
        y_ = std::min(y_ + h, bottom_);
}

// ---- Text ----

float gap_after(const Block& b, float size)
{
    return size * (b.kind == BlockKind::Heading ? 0.45f : 0.7f);
}

float gap_between(const Block& a, const Block& b, float size)
{
    if (a.kind == BlockKind::ListItem && b.kind == BlockKind::ListItem)
        return size * 0.25f;
    const float before = b.kind == BlockKind::Heading ? size * (b.level <= 2 ? 1.5f : 1.1f) : 0;
    return std::max(gap_after(a, size), before);
}

void DocPdf::marker(const Block& b, float x, const PdfLine& first)
{
    static const char* const bullets[] = {"\xE2\x80\xA2", "\xE2\x97\xA6", "\xE2\x96\xAA"};
    std::vector<Span> one(1);
    one[0].text = b.check >= 0 ? (b.check ? "\xE2\x98\x91" : "\xE2\x98\x90") : b.ordered ? std::to_string(b.number) + "." : bullets[std::min<int>(b.level, 2)];
    PdfStyle style;
    style.size = base_;
    style.symbol = b.check >= 0;
    style.align = 2;
    const float room = base_ * 6;
    lay(one, style, room, 1000, [&](std::vector<PdfLine>& lines, bool) {
        draw(lines[0], x - room - base_ * 0.45f, y_ + first.base - lines[0].base);
        return false;
    });
}

void DocPdf::text_block(const Block& b)
{
    static const float sizes[] = {2.0f, 1.6f, 1.3f, 1.12f, 1.0f, 0.92f};
    PdfStyle style;
    style.size = base_;
    style.align = b.align;
    if (b.quote)
        style.color = "0.33 g";
    float x = left_ + b.quote * kQuoteStep, pad = 0;
    if (b.kind == BlockKind::Heading) {
        style.size = base_ * sizes[std::min(std::max<int>(b.level, 1), 6) - 1];
        style.bold = true;
    } else if (b.kind == BlockKind::ListItem) {
        x += (std::min<int>(b.level, 12) + 1) * base_ * 1.8f;
    } else if (b.kind == BlockKind::Code) {
        style.size = base_ * 0.9f;
        style.code = true;
        style.align = 0;
        pad = base_ * 0.6f;
    }
    x = std::min(x, left_ + (right_ - left_) * 0.6f);
    const bool code = b.kind == BlockKind::Code;
    const float page = bottom_ - top_;

    // Tabs go to the next multiple of four, as in an editor.
    std::vector<Span> plain;
    if (code) {
        plain.resize(1);
        size_t column = 0;
        for (const Span& s : b.spans)
            for (const char c : s.text) {
                if (c == '\t') {
                    plain[0].text.append(4 - column % 4, ' ');
                    column += 4 - column % 4;
                    continue;
                }
                if (c == '\r')
                    continue;
                plain[0].text += c;
                column = c == '\n' ? 0 : column + ((c & 0xC0) != 0x80);
            }
    }

    bool first = true;
    lay(code ? plain : b.spans, style, right_ - x - 2 * pad, page * 0.95f - 2 * pad, [&](std::vector<PdfLine>& lines, bool last) {
        const size_t n = lines.size();
        for (size_t i = 0; i < n; i++) {
            const PdfLine& l = lines[i];
            float need = l.height + (first || code ? pad : 0);
            // Headings stay whole, and no paragraph has one line alone on the other side.
            if (b.kind == BlockKind::Heading && first) {
                for (size_t k = 1; k < n; k++)
                    need += lines[k].height;
                need = std::min(need, page * 0.7f);
            } else if (!code && i + 1 < n && ((first && n > 1) || (last && i + 2 == n && n != 3))) {
                need += lines[i + 1].height;
            }
            if (y_ + need > bottom_ + 0.01f && !empty_) {
                if (code && !first)
                    fill(x, y_, right_ - x, pad / 2, 0.96f, true);
                end_page(need);
                if (code && !first) {
                    fill(x, y_, right_ - x, pad / 2, 0.96f, true);
                    y_ += pad / 2;
                }
            }
            if (b.kind != BlockKind::Heading)
                tail_.on = false;
            else if (first && !tail_.on)
                tail_ = {true, y_, back_.s.size(), front_.s.size(), links_.size()};
            const float from = y_;
            if (first)
                y_ += pad;
            if (first && b.kind == BlockKind::ListItem)
                marker(b, x, l);
            if (code)
                fill(x, from, right_ - x, y_ + l.height - from + (last && i + 1 == n ? pad : 0), 0.96f, true);
            quotes(from, y_ + l.height + (last && i + 1 == n ? pad : 0), b.quote);
            draw(l, x + pad, y_);
            y_ += l.height;
            first = false;
        }
        return !stop();
    });
    y_ += pad;
}

// ---- Tables ----

// Width of a text without breaks, and of its longest word, for a size of 1. It adds the
// widths of the letters instead of a layout for each cell, so it is only an estimate.
float DocPdf::word_width(const std::string& s, bool bold, float* longest)
{
    std::vector<uint16_t>& known = widths_[bold];
    if (known.empty())
        known.assign(0x2600, 0xFFFF);
    float line = 0, word = 0, most = 0;
    const char* p = s.data();
    const char* const end = p + s.size();
    while (p < end) {
        const uint32_t c = (uint8_t)*p < 128 ? (uint8_t)*p++ : next_utf8(p, end);
        if (c == '\n') {
            most = std::max(most, line);
            line = word = 0;
            continue;
        }
        float w = c >= 0x1F000 ? 1.4f : 1.0f; // emoji; ideographs
        if (c < known.size()) {
            if (known[c] == 0xFFFF) {
                UINT16 glyph = 0;
                DWRITE_GLYPH_METRICS m{};
                DWRITE_FONT_METRICS f{};
                if (measure_[bold] && SUCCEEDED(measure_[bold]->GetGlyphIndices(&c, 1, &glyph)) && glyph && SUCCEEDED(measure_[bold]->GetDesignGlyphMetrics(&glyph, 1, &m, FALSE))) {
                    measure_[bold]->GetMetrics(&f);
                    known[c] = (uint16_t)std::min(5000u, m.advanceWidth * 1000 / std::max<UINT32>(f.designUnitsPerEm, 1));
                } else {
                    known[c] = c < 0x300 ? 600 : 1000;
                }
            }
            w = known[c] / 1000.0f;
        }
        line += w;
        // Ideographs can go to the next line one by one.
        word = c == ' ' ? 0 : c >= 0x2E80 && c < 0xD800 ? w : word + w;
        *longest = std::max(*longest, word);
    }
    return std::max(most, line);
}

const float kCellX = 4, kCellY = 2.5f;

int columns_of(const TableCell& c) { return std::min(std::max<int>(c.colspan, 1), 1000); }

void DocPdf::table(const Block& b)
{
    struct Need { float word = 0, all = 0; };
    struct Wide { int column, columns; Need need; };
    std::vector<Need> need;
    std::vector<Wide> wide;
    std::vector<std::vector<int>> places(b.rows.size()); // the column of each cell
    std::vector<size_t> busy;                            // the first row where each column is free
    for (size_t r = 0; r < b.rows.size(); r++) {
        if (r % 1000 == 0 && stop())
            return;
        size_t at = 0;
        for (const TableCell& cell : b.rows[r]) {
            while (at < busy.size() && busy[at] > r)
                at++;
            const int column = (int)at, columns = columns_of(cell);
            at += (size_t)columns;
            if (busy.size() < at)
                busy.resize(at);
            std::fill(busy.begin() + column, busy.begin() + (ptrdiff_t)at, r + std::max<int>(cell.rowspan, 1));
            places[r].push_back(column);
            Need n;
            for (const Span& s : cell.spans) {
                float word = 0;
                if (s.image >= 0) {
                    float w = 0, h = 0;
                    if (picture_size(s.image, right_ - left_, bottom_ - top_, &w, &h)) {
                        n.all += w / base_;
                        n.word = std::max(n.word, std::min(w / base_, 5.0f));
                        continue;
                    }
                }
                n.all += word_width(s.text, (s.style & kBold) || (b.header && !r), &word);
                n.word = std::max(n.word, word);
            }
            n.all = n.all * 1.01f + 0.05f; // the layout can round up
            n.word = n.word * 1.01f + 0.05f;
            if (need.size() < (size_t)(column + columns))
                need.resize((size_t)(column + columns));
            if (columns == 1) {
                need[(size_t)column].word = std::max(need[(size_t)column].word, n.word);
                need[(size_t)column].all = std::max(need[(size_t)column].all, n.all);
            } else if (wide.size() < 5000) {
                wide.push_back({column, columns, n});
            }
        }
    }
    if (need.empty())
        return;
    // A cell over several columns shares what they do not have yet.
    for (const Wide& w : wide) {
        Need have;
        for (int k = 0; k < w.columns; k++) {
            have.word += need[(size_t)(w.column + k)].word;
            have.all += need[(size_t)(w.column + k)].all;
        }
        for (int k = 0; k < w.columns; k++) {
            Need& n = need[(size_t)(w.column + k)];
            n.word += std::max(0.0f, w.need.word - have.word) / (float)w.columns;
            n.all += std::max(0.0f, w.need.all - have.all) / (float)w.columns;
        }
    }

    // First smaller letters, then breaks inside long words, and then several parts.
    static const struct { float size, word; } tries[] = {{0.92f, 14}, {0.78f, 14}, {0.65f, 14}, {0.65f, 8}, {0.65f, 5}, {0.78f, 14}};
    const float width = right_ - left_;
    float size = 0, cap = 0;
    const auto column_width = [&](const Need& n) { return std::min(n.word, cap) * size + 2 * kCellX; };
    for (const auto& t : tries) {
        size = std::max(6.0f, base_ * t.size);
        cap = t.word;
        float sum = 0;
        for (const Need& n : need)
            sum += column_width(n);
        if (sum <= width)
            break;
    }
    const int count = (int)need.size();
    double parts = 1;
    float used = 0;
    for (const Need& n : need) {
        const float w = column_width(n);
        parts += used > 0 && used + w > width;
        used = used + w > width ? w : used + w;
    }
    if (parts * (double)b.rows.size() > 4e6) {
        fail(L"A table is too big for a PDF: it has too many columns. Convert it to XLSX or CSV");
        return;
    }
    for (int c0 = 0; c0 < count && !stop();) {
        int c1 = c0;
        float least = 0, all = 0;
        while (c1 < count && (c1 == c0 || least + column_width(need[(size_t)c1]) <= width + 0.01f)) {
            least += column_width(need[(size_t)c1]);
            all += need[(size_t)c1++].all * size + 2 * kCellX;
        }
        std::vector<float> x{0};
        for (int c = c0; c < c1; c++) {
            const float low = column_width(need[(size_t)c]), high = need[(size_t)c].all * size + 2 * kCellX;
            const float w = all <= width ? high : low + (high - low) * (width - least) / std::max(all - least, 0.01f);
            x.push_back(x.back() + std::max(w, 2 * kCellX + 1));
        }
        if (c0 || c1 < count) {
            note(L"A table is wider than the page. Its columns are in several parts, one after the other");
            if (c0)
                space(base_ * 1.2f);
        }
        table_part(b, places, count, c0, c1, x, size);
        c0 = c1;
    }
}

void DocPdf::table_part(const Block& b, const std::vector<std::vector<int>>& places, int columns, int c0, int c1, const std::vector<float>& x, float size)
{
    const float page = bottom_ - top_;
    std::vector<Cell> active, header;
    float header_h = 0;
    size_t held = 0; // lines in active: a row is laid out whole, and this is what it takes

    const auto lay_row = [&](size_t r, std::vector<Cell>* to) {
        const std::vector<int>& place = places[r];
        // A row can have many more cells than this part.
        size_t i = (size_t)(std::upper_bound(place.begin(), place.end(), c0) - place.begin());
        for (i -= i > 0; i < place.size() && place[i] < c1 && !stop(); i++) {
            const TableCell& cell = b.rows[r][i];
            const int from = std::max(place[i], c0), end = std::min(place[i] + columns_of(cell), c1);
            if (from >= end)
                continue;
            Cell c;
            c.cell = &cell;
            c.column = from - c0;
            c.columns = end - from;
            c.last_row = std::min(b.rows.size() - 1, r + std::max<size_t>(cell.rowspan, 1) - 1);
            PdfStyle style;
            style.size = size;
            style.bold = b.header && !r;
            style.align = std::min<uint8_t>(cell.align, 2);
            lay(cell.spans, style, x[(size_t)(end - c0)] - x[(size_t)(from - c0)] - 2 * kCellX, page * 0.6f, [&](std::vector<PdfLine>& lines, bool) {
                held += lines.size();
                std::move(lines.begin(), lines.end(), std::back_inserter(c.lines));
                return held < 500000 ? !stop() : fail(L"A cell of a table is too long for a PDF. Convert it to text or Word");
            });
            c.top = y_;
            to->push_back(std::move(c));
        }
    };
    // Writes the part of a cell that goes from its top to here. all: what is left must fit.
    const auto close = [&](Cell& c, float bottom, bool all, bool shaded) {
        const float cx = left_ + x[(size_t)c.column], w = x[(size_t)(c.column + c.columns)] - x[(size_t)c.column], h = bottom - c.top;
        if (h <= 0)
            return;
        if (shaded)
            fill(cx, c.top, w, h, 0.93f, true);
        back_ << cx << " " << page_h_ - bottom << " " << w << " " << h << " re S\n";
        float y = c.top + kCellY;
        // At least one line in a page where the cell had all the room, or it would never end.
        const bool must = c.top <= top_ + header_h + 1;
        for (bool one = must; c.next < c.lines.size() && (all || one || y + c.lines[c.next].height + kCellY <= bottom + 0.01f); one = false) {
            draw(c.lines[c.next], cx + kCellX, y);
            y += c.lines[c.next++].height;
        }
    };
    const auto begin = [&] {
        back_ << "0.5 w 0.7 G\n";
        if (!header_h || empty_ == false)
            return;
        for (Cell c : header) {
            c.top = y_;
            close(c, y_ + header_h, true, true);
        }
        y_ += header_h;
    };

    begin();
    for (size_t r = 0; r < b.rows.size(); r++) {
        if (r % 64 == 0) {
            if (stop())
                return;
            progress((c0 + (c1 - c0) * (double)r / (double)b.rows.size()) / (double)columns);
        }
        const bool is_header = b.header && !r;
        lay_row(r, &active);
        if (stop())
            return;
        if (is_header && b.rows.size() > 1) {
            float h = 0;
            bool simple = true;
            for (const Cell& c : active) {
                h = std::max(h, c.left() + 2 * kCellY);
                simple = simple && c.last_row == 0;
            }
            if (simple && h < page * 0.3f)
                header = active;
            // It never stays alone at the end of a page.
            if (!empty_ && y_ + h + size * 2.5f > bottom_) {
                end_page(h + size * 2.5f);
                begin();
            }
            for (Cell& c : active)
                c.top = y_;
        }
        float row_top = y_;
        for (;;) {
            // Cells that end in this row need room for what they have left. The rest go on.
            float h = size + 2 * kCellY;
            for (const Cell& c : active)
                if (c.last_row <= r)
                    h = std::max(h, c.left() + 2 * kCellY - (row_top - c.top));
            const float room = bottom_ - row_top;
            const bool fits = h <= room + 0.01f;
            const bool fresh = row_top <= top_ + header_h + 1;
            if (fits) {
                y_ = row_top + h;
                break;
            }
            // A row that fits in a page goes whole to the next one. A longer one starts here,
            // unless there is almost no room.
            const bool split = fresh || (h > page - header_h && room > size * 5);
            if (split)
                tail_.on = false;
            for (Cell& c : active)
                if (split || c.top < row_top)
                    close(c, split ? bottom_ : row_top, false, is_header);
            end_page(h);
            if (stop())
                return;
            begin();
            row_top = y_;
            for (Cell& c : active)
                c.top = row_top;
        }
        // A header alone is still part of the headings, and goes with them.
        if (!is_header || b.rows.size() == 1 || header.empty())
            tail_.on = false;
        else if (!tail_.on)
            tail_ = {true, row_top, back_.s.size(), front_.s.size(), links_.size()};
        for (Cell& c : active)
            if (c.last_row <= r)
                close(c, y_, true, is_header);
        for (const Cell& c : active)
            held -= c.last_row <= r ? c.lines.size() : 0;
        active.erase(std::remove_if(active.begin(), active.end(), [&](const Cell& c) { return c.last_row <= r; }), active.end());
        empty_ = false;
        if (is_header && !header.empty())
            header_h = y_ - row_top;
    }
}

bool DocPdf::write(std::wstring* error)
{
    if (!fonts_.init(error))
        return false;
    text_font_ = fonts_.family({L"Segoe UI", L"Arial", L"Tahoma", L"Verdana"});
    code_font_ = fonts_.family({L"Consolas", L"Courier New", L"Lucida Console"});
    measure_[0] = fonts_.face(text_font_, false);
    measure_[1] = fonts_.face(text_font_, true);
    images_.resize(doc_.images.size());
    page_images_.resize(doc_.images.size());

    const Options& o = job_.options;
    page_w_ = o.letter ? 612.0f : 595.28f;
    page_h_ = o.letter ? 792.0f : 841.89f;
    const float margin = (float)std::min(std::max(o.margin_mm, 0), 80) * 72 / 25.4f;
    left_ = top_ = margin;
    right_ = page_w_ - margin;
    bottom_ = page_h_ - margin;
    base_ = (float)std::min(std::max(o.font_pt, 6), 40);
    y_ = top_;

    const size_t count = doc_.blocks.size();
    for (size_t i = 0; i < count && !stop(); i++) {
        const Block& b = doc_.blocks[i];
        block_ = i;
        if (i % 32 == 0)
            progress(0);
        if (i) {
            const float from = y_;
            space(gap_between(doc_.blocks[i - 1], b, base_));
            quotes(from, y_, std::min(doc_.blocks[i - 1].quote, b.quote));
        }
        if (b.kind == BlockKind::PageBreak) {
            if (!empty_)
                end_page();
        } else if (b.kind == BlockKind::Rule) {
            if (y_ + base_ > bottom_)
                end_page(base_);
            tail_.on = false;
            const float x = left_ + b.quote * kQuoteStep;
            fill(x, y_ + base_ * 0.3f, right_ - x, 0.75f, 0.75f, false);
            quotes(y_, y_ + base_ * 0.6f, b.quote);
            y_ += base_ * 0.6f;
            empty_ = false;
        } else if (b.kind == BlockKind::Table) {
            table(b);
        } else {
            text_block(b);
        }
    }
    if (job_.cancelled()) {
        *error = L"Stopped";
        return false;
    }
    if (failed_) {
        *error = failed_;
        return false;
    }
    if (!empty_ || !pdf_.pages())
        end_page();
    if (!fonts_.finish(error))
        return false;
    if (!pdf_.finish(doc_.title.empty() ? narrow(file_stem(job_.input)) : doc_.title)) {
        *error = pdf_.too_big() ? L"The PDF would have more than 10 GB. Split the file and try again" : L"The PDF could not be written. Check the free space of the disk";
        return false;
    }
    job_.report(1);
    return true;
}

} // namespace

bool write_doc_pdf(const Job& job, const Doc& doc, const ByteSink& out, std::vector<std::wstring>* notes, std::wstring* error)
{
    DocPdf pdf(job, doc, out, notes);
    return pdf.write(error);
}
