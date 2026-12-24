#include "pdf_fonts.h"

#include <d2d1.h>
#include <fontsub.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "text.h"

// A font that cannot be cut goes in whole up to this size.
static const uint32_t kSmallFont = 3 << 20;

static uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static uint32_t be16(const uint8_t* p) { return (uint32_t)p[0] << 8 | p[1]; }
static void add32(std::string& s, uint32_t v)
{
    for (int i = 24; i >= 0; i -= 8)
        s += (char)(v >> i);
}

static void add_hex(PdfText& out, unsigned v)
{
    static const char digits[] = "0123456789ABCDEF";
    for (int i = 12; i >= 0; i -= 4)
        out.s += digits[v >> i & 15];
}

static std::string table_of(IDWriteFontFace* face, const char* tag, bool* has = nullptr)
{
    const void* data = nullptr;
    UINT32 size = 0;
    void* context = nullptr;
    BOOL found = FALSE;
    std::string out;
    if (SUCCEEDED(face->TryGetFontTable(DWRITE_MAKE_OPENTYPE_TAG(tag[0], tag[1], tag[2], tag[3]), &data, &size, &context, &found)) && found) {
        out.assign((const char*)data, size);
        face->ReleaseFontTable(context);
    }
    if (has)
        *has = found;
    return out;
}

static uint32_t table_size(IDWriteFontFace* face, const char* tag)
{
    const void* data = nullptr;
    UINT32 size = 0;
    void* context = nullptr;
    BOOL found = FALSE;
    if (FAILED(face->TryGetFontTable(DWRITE_MAKE_OPENTYPE_TAG(tag[0], tag[1], tag[2], tag[3]), &data, &size, &context, &found)) || !found)
        return 0;
    face->ReleaseFontTable(context);
    return size;
}

// The only tables that a PDF needs. The rest (kerning, substitutions, colors) can be megabytes.
static const char* const kTables[] = {"cvt ", "fpgm", "glyf", "head", "hhea", "hmtx", "loca", "maxp", "prep"};

template <class Get> static std::string build_font(const Get& get)
{
    std::vector<std::pair<const char*, std::string>> tables;
    for (const char* tag : kTables) {
        std::string t = get(tag);
        if (!t.empty())
            tables.emplace_back(tag, std::move(t));
    }
    const uint32_t count = (uint32_t)tables.size();
    uint32_t levels = 0;
    while (2u << levels <= count)
        levels++;
    std::string head("\0\1\0\0", 4), body;
    add32(head, count << 16 | 16u << levels);
    add32(head, levels << 16 | (16 * count - (16u << levels)));
    for (auto& t : tables) {
        std::string& data = t.second;
        const uint32_t size = (uint32_t)data.size();
        data.resize((size + 3) & ~3u);
        uint32_t sum = 0;
        for (size_t i = 0; i < data.size(); i += 4)
            sum += be32((const uint8_t*)data.data() + i);
        head += t.first;
        add32(head, sum);
        add32(head, 12 + 16 * count + (uint32_t)body.size());
        add32(head, size);
        body += data;
    }
    return head + body;
}

static const auto& make_package()
{
    static const auto f = system_function_as<decltype(&CreateFontPackage)>(L"fontsub.dll", "CreateFontPackage");
    return f;
}

PdfFonts::~PdfFonts()
{
    for (Font& f : fonts_)
        if (f.stream && f.data)
            f.stream->ReleaseFileFragment(f.context);
}

bool PdfFonts::init(std::wstring* error)
{
    const auto make = system_function_as<HRESULT(WINAPI*)(DWRITE_FACTORY_TYPE, REFIID, IUnknown**)>(L"dwrite.dll", "DWriteCreateFactory");
    if (!make || FAILED(make(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory2), reinterpret_cast<IUnknown**>(dwrite_.put_void()))) ||
        FAILED(dwrite_->GetSystemFontCollection(system_.put(), FALSE))) {
        *error = L"DirectWrite, which draws the text of the PDF, is not available";
        return false;
    }
    return true;
}

Com<IDWriteFontFace> PdfFonts::face(const std::wstring& name, bool bold)
{
    UINT32 index = 0;
    BOOL found = FALSE;
    Com<IDWriteFontFamily> fam;
    Com<IDWriteFont> font;
    Com<IDWriteFontFace> out;
    if (SUCCEEDED(system_->FindFamilyName(name.c_str(), &index, &found)) && found && SUCCEEDED(system_->GetFontFamily(index, fam.put())) &&
        SUCCEEDED(fam->GetFirstMatchingFont(bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL, DWRITE_FONT_STYLE_NORMAL, font.put())))
        font->CreateFontFace(out.put());
    return out;
}

std::wstring PdfFonts::family(std::initializer_list<const wchar_t*> names)
{
    for (const wchar_t* name : names) {
        const Com<IDWriteFontFace> f = face(name, false);
        if (f && fonts_[find(f.get())].way <= Whole)
            return name;
    }
    return *names.begin();
}

PdfFonts::Way PdfFonts::way(Font& f)
{
    // OS/2 says what the owner of the font allows.
    const std::string os2 = table_of(f.face.get(), "OS/2");
    const uint32_t rights = os2.size() >= 10 ? be16((const uint8_t*)os2.data() + 8) : 0;
    if ((rights & 15) == 2 || (rights & 0x200))
        return Blocked;
    // Fonts with PostScript outlines, and variable ones, would lose their shape.
    const uint32_t glyf = table_size(f.face.get(), "glyf");
    if (!glyf || table_size(f.face.get(), "fvar"))
        return rights & 0x100 ? Blocked : Outline;
    if (rights & 0x100)
        return glyf <= kSmallFont ? Whole : Blocked;

    Com<IDWriteFontFile> file;
    Com<IDWriteFontFileLoader> loader;
    const void* key = nullptr;
    UINT32 one = 1, size = 0;
    if (FAILED(f.face->GetFiles(&one, file.put())) || FAILED(file->GetReferenceKey(&key, &size)) || FAILED(file->GetLoader(loader.put())) ||
        FAILED(loader->CreateStreamFromKey(key, size, f.stream.put())) || FAILED(f.stream->GetFileSize(&f.size)) || f.size > 0x7fffffff ||
        FAILED(f.stream->ReadFileFragment((const void**)&f.data, 0, f.size, &f.context)))
        f.data = nullptr;
    // Pages are written before the fonts, so a big one is tried now: later it is too late.
    if (f.data && (glyf <= kSmallFont || !subset(f, {0}).empty()))
        return Subset;
    return glyf <= kSmallFont ? Whole : Outline;
}

int PdfFonts::find(IDWriteFontFace* face)
{
    for (const auto& k : known_)
        if (k.first.get() == face)
            return k.second;

    // DirectWrite can give several objects for the same font.
    Com<IDWriteFontFile> file;
    const void* data = nullptr;
    UINT32 one = 1, size = 0;
    std::string key;
    if (SUCCEEDED(face->GetFiles(&one, file.put())) && SUCCEEDED(file->GetReferenceKey(&data, &size)))
        key.assign((const char*)data, size);
    key += (char)face->GetIndex();
    key += (char)face->GetSimulations();
    int at = 0;
    while (at < (int)fonts_.size() && fonts_[at].key != key)
        at++;
    if (at == (int)fonts_.size()) {
        Font f;
        f.face = Com<IDWriteFontFace>::share(face);
        f.key = key;
        DWRITE_FONT_METRICS m{};
        face->GetMetrics(&m);
        f.upem = m.designUnitsPerEm ? m.designUnitsPerEm : 1000;
        f.width.assign(face->GetGlyphCount(), -1);
        f.used.assign(f.width.size(), 0);
        f.text.assign(f.width.size(), 0);
        f.color = table_size(face, "COLR") > 0;
        f.way = way(f);
        f.id = f.way <= Whole ? pdf_.reserve() : 0;
        fonts_.push_back(std::move(f));
    }
    known_.emplace_back(Com<IDWriteFontFace>::share(face), at);
    return at;
}

int PdfFonts::width(Font& f, uint16_t glyph)
{
    if (glyph >= f.width.size())
        return 0;
    if (f.width[glyph] < 0) {
        DWRITE_GLYPH_METRICS m{};
        f.face->GetDesignGlyphMetrics(&glyph, 1, &m, FALSE);
        f.width[glyph] = (int)std::lround(m.advanceWidth * 1000.0 / f.upem);
    }
    return f.width[glyph];
}

// Gives the glyph its text the first time. False if it already means something else.
bool PdfFonts::means(Font& f, uint16_t glyph, const std::wstring& text)
{
    if (glyph >= f.text.size() || text.empty() || text.size() > 16)
        return false;
    if (!f.text[glyph] && !f.longer.count(glyph)) {
        if (text.size() == 1)
            f.text[glyph] = text[0];
        else
            f.longer[glyph] = text;
        return true;
    }
    return text.size() == 1 ? f.text[glyph] == text[0] : !f.text[glyph] && f.longer[glyph] == text;
}

static void begin_actual(PdfText& out, const wchar_t* s, size_t n)
{
    out << "/Span<</ActualText<FEFF";
    for (size_t i = 0; i < n; i++)
        add_hex(out, (uint16_t)s[i]);
    out << ">>>BDC ";
}

// The glyphs from left to right. Without a description they have no text of their own.
void PdfFonts::glyphs(Font& f, const DWRITE_GLYPH_RUN& r, const DWRITE_GLYPH_RUN_DESCRIPTION* d, PdfText& out)
{
    const bool rtl = r.bidiLevel & 1;
    const double k = 1000.0 / r.fontEmSize;
    double pending = 0; // movement not written yet, in thousandths
    bool array = false, letters = false;
    float rise = 0;
    const auto close = [&] {
        if (letters)
            out << ">";
        if (array)
            out << "]TJ ";
        array = letters = false;
    };
    const auto show = [&](uint16_t glyph, double advance, double shift, float up) {
        pending -= shift;
        if (up != rise) {
            close();
            out << up << " Ts ";
            rise = up;
        }
        if (!array)
            out << "[";
        array = true;
        const long move = std::lround(pending);
        if (move) {
            if (letters)
                out << ">";
            letters = false;
            out << move;
            pending -= move;
        }
        if (!letters)
            out << "<";
        letters = true;
        add_hex(out, glyph);
        if (glyph < f.used.size())
            f.used[glyph] = 1;
        missing_ = missing_ || !glyph;
        pending += shift + width(f, glyph) - advance;
    };
    const auto put = [&](UINT32 g) {
        const DWRITE_GLYPH_OFFSET o = r.glyphOffsets ? r.glyphOffsets[g] : DWRITE_GLYPH_OFFSET{};
        show(r.glyphIndices[g], r.glyphAdvances[g] * k, (rtl ? -o.advanceOffset : o.advanceOffset) * k, o.ascenderOffset);
    };

    if (!d) {
        for (UINT32 i = 0; i < r.glyphCount; i++)
            put(rtl ? r.glyphCount - 1 - i : i);
        close();
        return;
    }
    // A cluster is a group of characters that share a group of glyphs.
    struct Cluster { UINT32 c, c_end, g, g_end; };
    std::vector<Cluster> odd; // only for text from right to left
    const UINT32 point = '.';
    UINT16 dot = 0;
    if (rtl)
        f.face->GetGlyphIndices(&point, 1, &dot);
    const auto cluster = [&](const Cluster& c) {
        const UINT32 n = c.c_end - c.c;
        if (rtl && n > 1 && dot) {
            // Letters that share glyphs or have marks. Readers turn around the text from right to
            // left, also inside ActualText and ToUnicode, and take a mark that is far or high for
            // another word. So the shapes are the last character, starting with the letter, and
            // the others are dots that are not drawn, from left to right at their end.
            double wide = 0, from_end = 0;
            for (UINT32 i = c.g; i < c.g_end; i++)
                wide += r.glyphAdvances[i] * k;
            // Two in the same place would count as one, and a big step back as another line.
            const double room = width(f, dot), step = std::min(room, (650 - room) / std::max<UINT32>(n - 2, 1));
            for (UINT32 i = 0; i < n; i++) {
                close();
                if (i == 1) {
                    out << "3 Tr ";
                    pending += step * (n - 2) + room;
                }
                begin_actual(out, d->string + c.c_end - 1 - i, 1);
                for (UINT32 g = c.g; !i && g < c.g_end; g++) {
                    const DWRITE_GLYPH_OFFSET o = r.glyphOffsets ? r.glyphOffsets[g] : DWRITE_GLYPH_OFFSET{};
                    from_end += r.glyphAdvances[g] * k;
                    show(r.glyphIndices[g], g == c.g ? wide : 0, (g == c.g ? wide : 0) - from_end - o.advanceOffset * k, o.ascenderOffset);
                }
                if (i)
                    show(dot, i + 1 < n ? step : room, 0, 0);
                close();
                out << "EMC ";
            }
            out << (f.face->GetSimulations() & DWRITE_FONT_SIMULATIONS_BOLD ? "2 Tr " : "0 Tr ");
            return;
        }
        const bool plain = c.g_end - c.g == 1 && means(f, r.glyphIndices[c.g], std::wstring(d->string + c.c, d->string + c.c_end));
        if (!plain) {
            close();
            begin_actual(out, d->string + c.c, c.c_end - c.c);
        }
        for (UINT32 i = c.g; i < c.g_end; i++)
            put(rtl ? c.g_end - 1 - (i - c.g) : i);
        if (!plain) {
            close();
            out << "EMC ";
        }
    };
    for (UINT32 c = 0; c < d->stringLength;) {
        UINT32 e = c + 1;
        while (e < d->stringLength && d->clusterMap[e] == d->clusterMap[c])
            e++;
        const Cluster one{c, e, d->clusterMap[c], e < d->stringLength ? d->clusterMap[e] : r.glyphCount};
        if (one.g_end > one.g && one.g_end <= r.glyphCount) {
            if (rtl)
                odd.push_back(one);
            else
                cluster(one);
        }
        c = e;
    }
    for (size_t i = odd.size(); i--;)
        cluster(odd[i]);
    close();
    if (rise != 0)
        out << "0 Ts ";
}

// Emoji are several plain glyphs, one over the other, each with its color.
bool PdfFonts::color_glyphs(Font& f, const DWRITE_GLYPH_RUN& r, const DWRITE_GLYPH_RUN_DESCRIPTION& d, const char* color, PdfText& out)
{
    Com<IDWriteColorGlyphRunEnumerator> layers;
    if (FAILED(dwrite_->TranslateColorGlyphRun(0, 0, &r, &d, DWRITE_MEASURING_MODE_NATURAL, nullptr, 0, layers.put())))
        return false;
    begin_actual(out, d.string, d.stringLength);
    float at = 0;
    BOOL more = FALSE;
    const DWRITE_COLOR_GLYPH_RUN* c = nullptr;
    while (SUCCEEDED(layers->MoveNext(&more)) && more && SUCCEEDED(layers->GetCurrentRun(&c))) {
        if (c->paletteIndex == 0xFFFF)
            out << color;
        else
            out << c->runColor.r << " " << c->runColor.g << " " << c->runColor.b << " rg";
        out << " " << c->baselineOriginX - at << " 0 Td ";
        at = c->baselineOriginX;
        glyphs(f, c->glyphRun, nullptr, out);
    }
    out << "EMC ";
    return true;
}

// Writes the outline of letters as operators of a page.
class PdfPathSink : public IDWriteGeometrySink {
public:
    PdfText path;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** out) override
    {
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; } // lives in the stack
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    void STDMETHODCALLTYPE SetFillMode(D2D1_FILL_MODE) override {}
    void STDMETHODCALLTYPE SetSegmentFlags(D2D1_PATH_SEGMENT) override {}
    void STDMETHODCALLTYPE BeginFigure(D2D1_POINT_2F p, D2D1_FIGURE_BEGIN) override { add(&p, 1, "m "); }
    void STDMETHODCALLTYPE AddLines(const D2D1_POINT_2F* p, UINT32 n) override
    {
        for (UINT32 i = 0; i < n; i++)
            add(p + i, 1, "l ");
    }
    void STDMETHODCALLTYPE AddBeziers(const D2D1_BEZIER_SEGMENT* b, UINT32 n) override
    {
        for (UINT32 i = 0; i < n; i++)
            add(&b[i].point1, 3, "c ");
    }
    void STDMETHODCALLTYPE EndFigure(D2D1_FIGURE_END) override { add(nullptr, 0, "h "); }
    HRESULT STDMETHODCALLTYPE Close() override { return hr; }

private:
    HRESULT hr = S_OK;
    void add(const D2D1_POINT_2F* p, int n, const char* what) // no exception goes through DirectWrite
    {
        try {
            for (int i = 0; i < n; i++)
                path << p[i].x << " " << -p[i].y << " ";
            path << what;
        } catch (const std::exception&) {
            hr = E_OUTOFMEMORY;
        }
    }
};

// The same characters with a font that allows it.
PdfRun PdfFonts::other_font(const DWRITE_GLYPH_RUN& r, const DWRITE_GLYPH_RUN_DESCRIPTION& d, const char* color)
{
    const wchar_t* note = L"Some characters use another font, because theirs does not allow being inside a PDF";
    if (std::find(notes_->begin(), notes_->end(), note) == notes_->end())
        notes_->push_back(note);

    std::vector<UINT32> points;
    std::vector<UINT16> starts(d.stringLength);
    for (UINT32 i = 0; i < d.stringLength; i++) {
        const bool pair = i + 1 < d.stringLength && IS_SURROGATE_PAIR(d.string[i], d.string[i + 1]);
        starts[i] = (UINT16)points.size();
        points.push_back(pair ? 0x10000 + ((d.string[i] - 0xD800u) << 10) + (d.string[i + 1] - 0xDC00u) : d.string[i]);
        if (pair) {
            starts[i + 1] = starts[i];
            i++;
        }
    }
    std::vector<UINT16> best(points.size());
    Com<IDWriteFontFace> with;
    size_t fewest = ~(size_t)0;
    for (const wchar_t* name : {L"Segoe UI", L"Arial", L"Segoe UI Symbol", L"Microsoft YaHei", L"Yu Gothic", L"Malgun Gothic", L"Nirmala UI"}) {
        const Com<IDWriteFontFace> f = face(name, false);
        std::vector<UINT16> g(points.size());
        if (!f || fonts_[find(f.get())].way > Whole || FAILED(f->GetGlyphIndices(points.data(), (UINT32)points.size(), g.data())))
            continue;
        const size_t missing = (size_t)std::count(g.begin(), g.end(), 0);
        if (missing < fewest) {
            fewest = missing;
            best = g;
            with = f;
        }
    }
    PdfRun out;
    if (!with)
        return out;
    // They keep the place that the line already has for them.
    Font& f = fonts_[find(with.get())];
    float room = 0;
    for (UINT32 i = 0; i < r.glyphCount; i++)
        room += r.glyphAdvances[i];
    double need = 0;
    for (const UINT16 g : best)
        need += width(f, g);
    std::vector<FLOAT> advances;
    for (const UINT16 g : best)
        advances.push_back(need > 0 ? (FLOAT)(room * width(f, g) / need) : 0);
    DWRITE_GLYPH_RUN again{with.get(), r.fontEmSize, (UINT32)best.size(), best.data(), advances.data(), nullptr, FALSE, r.bidiLevel};
    DWRITE_GLYPH_RUN_DESCRIPTION text = d;
    text.clusterMap = starts.data();
    return run(again, text, color);
}

PdfRun PdfFonts::run(const DWRITE_GLYPH_RUN& r, const DWRITE_GLYPH_RUN_DESCRIPTION& d, const char* color)
{
    PdfRun out;
    out.font = find(r.fontFace);
    const Way how = fonts_[out.font].way;
    if (how == Blocked)
        return other_font(r, d, color);
    for (UINT32 i = 0; i < r.glyphCount; i++)
        out.width += r.glyphAdvances[i];
    if (r.bidiLevel & 1)
        out.x = -out.width;

    if (how == Outline) {
        // The shapes, and over them a space without ink that carries the text.
        PdfPathSink sink;
        if (r.fontFace->GetGlyphRunOutline(r.fontEmSize, r.glyphIndices, r.glyphAdvances, r.glyphOffsets, r.glyphCount, FALSE, r.bidiLevel & 1, &sink) == E_OUTOFMEMORY)
            throw std::bad_alloc();
        if (!sink.path.s.empty())
            out.outline << color << " " << sink.path.s << "f ";
        const Com<IDWriteFontFace> base = face(L"Segoe UI", false);
        const UINT32 space = ' ';
        UINT16 glyph = 0;
        if (!base)
            return out;
        base->GetGlyphIndices(&space, 1, &glyph);
        out.font = find(base.get());
        Font& f = fonts_[out.font];
        if (f.way > Whole)
            return out;
        means(f, glyph, L" ");
        const FLOAT natural = width(f, glyph) * r.fontEmSize / 1000;
        DWRITE_GLYPH_RUN blank{base.get(), r.fontEmSize, 1, &glyph, &natural, nullptr, FALSE, 0};
        out.text << "/F" << out.font << " " << r.fontEmSize << " Tf 3 Tr " << (natural > 0 ? 100 * out.width / natural : 100) << " Tz ";
        begin_actual(out.text, d.string, d.stringLength);
        glyphs(f, blank, nullptr, out.text);
        out.text << "EMC 0 Tr 100 Tz ";
        return out;
    }

    Font& f = fonts_[out.font];
    const DWRITE_FONT_SIMULATIONS fake = r.fontFace->GetSimulations();
    out.slant = fake & DWRITE_FONT_SIMULATIONS_OBLIQUE;
    out.text << "/F" << out.font << " " << r.fontEmSize << " Tf ";
    if (f.color && r.glyphCount && color_glyphs(f, r, d, color, out.text))
        return out;
    out.text << color << " ";
    if (fake & DWRITE_FONT_SIMULATIONS_BOLD) { // a line around the letters makes them thicker
        for (const char* c = color; *c; c++)
            out.text.s += *c == 'r' ? 'R' : *c == 'g' ? 'G' : *c; // the same color for lines
        out.text << " 2 Tr " << r.fontEmSize / 30 << " w ";
    }
    glyphs(f, r, &d, out.text);
    if (fake & DWRITE_FONT_SIMULATIONS_BOLD)
        out.text << "0 Tr ";
    return out;
}

std::string PdfFonts::resource(int font) const
{
    PdfText t;
    t << "/F" << font << " " << fonts_[(size_t)font].id << " 0 R";
    return t.s;
}

std::string PdfFonts::subset(Font& f, const std::vector<uint16_t>& keep)
{
    if (!make_package())
        return "";
    unsigned char* made = nullptr;
    ULONG room = 0, size = 0;
    const bool collection = f.size > 4 && !memcmp(f.data, "ttcf", 4);
    const unsigned short flags = TTFCFP_FLAGS_SUBSET | TTFCFP_FLAGS_GLYPHLIST | (collection ? TTFCFP_FLAGS_TTC : 0);
    // Nothing says that it can run in several threads at the same time.
    static SRWLOCK lock = SRWLOCK_INIT;
    AcquireSRWLockExclusive(&lock);
    const ULONG failed = make_package()(f.data, (ULONG)f.size, &made, &room, &size, flags, (unsigned short)f.face->GetIndex(), TTFCFP_SUBSET, TTFCFP_LANG_KEEP_ALL, TTFCFP_MS_PLATFORMID,
                                        TTFCFP_DONT_CARE, keep.data(), (unsigned short)keep.size(), malloc, realloc, free, nullptr);
    ReleaseSRWLockExclusive(&lock);
    std::string out;
    if (!failed && made && size > 12) {
        bool glyf = false;
        out = build_font([&](const char* tag) {
            for (uint32_t i = 0, n = be16(made + 4); i < n && 28 + 16 * i <= size; i++) {
                const uint8_t* e = made + 12 + 16 * i;
                const uint32_t at = be32(e + 8), bytes = be32(e + 12);
                if (!memcmp(e, tag, 4) && at <= size && bytes <= size - at) {
                    glyf = glyf || !memcmp(tag, "glyf", 4);
                    return std::string((const char*)made + at, bytes);
                }
            }
            return std::string();
        });
        if (!glyf)
            out.clear();
    }
    free(made);
    return out;
}

bool PdfFonts::write(Font& f, int index)
{
    std::vector<uint16_t> keep;
    for (size_t g = 0; g < f.used.size(); g++)
        if (f.used[g] || !g)
            keep.push_back((uint16_t)g);
    std::string data = f.way == Subset ? subset(f, keep) : "";
    const bool cut = !data.empty();
    if (!cut)
        data = build_font([&](const char* tag) { return table_of(f.face.get(), tag); });

    // The name that the font has for PostScript, without the characters that a PDF name cannot have.
    std::string name;
    Com<IDWriteFont> font;
    Com<IDWriteLocalizedStrings> names;
    BOOL has = FALSE;
    wchar_t wide[128] = L"";
    if (SUCCEEDED(system_->GetFontFromFontFace(f.face.get(), font.put())) &&
        SUCCEEDED(font->GetInformationalStrings(DWRITE_INFORMATIONAL_STRING_POSTSCRIPT_NAME, names.put(), &has)) && has)
        names->GetString(0, wide, 128);
    for (const wchar_t* c = wide; *c; c++)
        if ((*c >= '0' && *c <= '9') || (*c >= 'A' && *c <= 'Z') || (*c >= 'a' && *c <= 'z') || *c == '-')
            name += (char)*c;
    if (name.empty())
        name = "Font" + std::to_string(index);
    if (cut) {
        std::string tag = "LCAAAA+";
        for (int i = 5, n = index; i > 1; i--, n /= 26)
            tag[(size_t)i] = (char)('A' + n % 26);
        name = tag + name;
    }

    DWRITE_FONT_METRICS m{};
    f.face->GetMetrics(&m);
    const auto unit = [&](double v) { return std::round(v * 1000 / f.upem); };
    const std::string head = table_of(f.face.get(), "head");
    PdfText t;
    const bool bold = font && font->GetWeight() >= DWRITE_FONT_WEIGHT_SEMI_BOLD, italic = font && font->GetStyle() != DWRITE_FONT_STYLE_NORMAL;
    t << "/Length1 " << (double)data.size();
    const int file = pdf_.stream(t.s, data.data(), data.size(), true);
    t = PdfText();
    t << "<</Type/FontDescriptor/FontName/" << name << "/Flags " << (italic ? 68 : 4) << "/FontBBox[";
    for (size_t i = 36; i < 44; i += 2)
        t << (head.size() >= 44 ? unit((int16_t)be16((const uint8_t*)head.data() + i)) : i < 40 ? 0 : 1000) << " ";
    t << "]/ItalicAngle " << (italic ? -12 : 0) << "/Ascent " << unit(m.ascent) << "/Descent " << -unit(m.descent) << "/CapHeight " << unit(m.capHeight) << "/StemV " << (bold ? 140 : 80)
      << "/FontFile2 " << file << " 0 R>>";
    const int descriptor = pdf_.object(t.s);
    t = PdfText();
    t << "<</Type/Font/Subtype/CIDFontType2/BaseFont/" << name << "/CIDSystemInfo<</Registry(Adobe)/Ordering(Identity)/Supplement 0>>/CIDToGIDMap/Identity/FontDescriptor " << descriptor
      << " 0 R/W[";
    for (size_t i = 0; i < keep.size(); i++) {
        if (i && keep[i] == keep[i - 1] + 1)
            t << " ";
        else
            t << (i ? "]" : "") << keep[i] << "[";
        t << width(f, keep[i]);
    }
    t << "]]>>";
    const int child = pdf_.object(t.s);

    PdfText map, part;
    map << "/CIDInit/ProcSet findresource begin 12 dict begin begincmap/CIDSystemInfo<</Registry(Adobe)/Ordering(UCS)/Supplement 0>>def"
           "/CMapName/Adobe-Identity-UCS def/CMapType 2 def 1 begincodespacerange<0000><FFFF>endcodespacerange\n";
    int count = 0;
    const auto flush = [&] { // a section has at most 100 entries
        if (count)
            map << count << " beginbfchar\n" << part.s << "endbfchar\n";
        part.s.clear();
        count = 0;
    };
    for (const uint16_t g : keep) {
        const auto more = f.longer.find(g);
        if (!f.text[g] && more == f.longer.end())
            continue;
        part << "<";
        add_hex(part, g);
        part << "><";
        if (f.text[g])
            add_hex(part, (uint16_t)f.text[g]);
        else
            for (const wchar_t c : more->second)
                add_hex(part, (uint16_t)c);
        part << ">\n";
        if (++count == 100)
            flush();
    }
    flush();
    map << "endcmap CMapName currentdict/CMap defineresource pop end end";
    const int unicode = pdf_.stream("", map.s.data(), map.s.size(), true);
    t = PdfText();
    t << "<</Type/Font/Subtype/Type0/BaseFont/" << name << "/Encoding/Identity-H/DescendantFonts[" << child << " 0 R]/ToUnicode " << unicode << " 0 R>>";
    pdf_.object(f.id, t.s);
    return pdf_.ok();
}

bool PdfFonts::finish(std::wstring* error)
{
    if (missing_)
        notes_->push_back(L"No font of this computer has some of the characters. They are boxes, but their text can be copied");
    for (size_t i = 0; i < fonts_.size(); i++) {
        Font& f = fonts_[i];
        if (!f.id)
            continue;
        if (std::find(f.used.begin(), f.used.end(), 1) == f.used.end())
            pdf_.object(f.id, "null"); // looked at, but no page has it
        else if (!write(f, (int)i)) {
            *error = L"The PDF could not be written";
            return false;
        }
    }
    return true;
}
