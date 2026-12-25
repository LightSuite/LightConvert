#include <algorithm>
#include <cstring>

#include "doc_util.h"
#include "pdf_page.h"
#include "text.h"

// Finds out which letter is each code of a font, and how wide it is.

// ---- Names of letters ----

// The ones that are not as in HTML.
static const char kLetters[] =
    "space\0 \0exclam\0!\0quotedbl\0\"\0numbersign\0#\0dollar\0$\0percent\0%\0ampersand\0&\0quotesingle\0'\0parenleft\0(\0parenright\0)\0asterisk\0*\0plus\0+\0comma\0,\0"
    "hyphen\0-\0period\0.\0slash\0/\0zero\0" "0\0one\0" "1\0two\0" "2\0three\0" "3\0four\0" "4\0five\0" "5\0six\0" "6\0seven\0" "7\0eight\0" "8\0nine\0" "9\0colon\0:\0semicolon\0;\0"
    "less\0<\0equal\0=\0greater\0>\0question\0?\0at\0@\0bracketleft\0[\0backslash\0\\\0bracketright\0]\0asciicircum\0^\0underscore\0_\0grave\0`\0braceleft\0{\0bar\0|\0"
    "braceright\0}\0asciitilde\0~\0quoteleft\0\u2018\0quoteright\0\u2019\0quotedblleft\0\u201C\0quotedblright\0\u201D\0quotesinglbase\0\u201A\0quotedblbase\0\u201E\0"
    "endash\0\u2013\0emdash\0\u2014\0bullet\0\u2022\0ellipsis\0\u2026\0dagger\0\u2020\0daggerdbl\0\u2021\0fi\0fi\0fl\0fl\0ff\0ff\0ffi\0ffi\0ffl\0ffl\0f_i\0fi\0"
    "exclamdown\0\u00A1\0questiondown\0\u00BF\0sterling\0\u00A3\0Euro\0\u20AC\0florin\0\u0192\0section\0\u00A7\0currency\0\u00A4\0guillemotleft\0\u00AB\0guillemotright\0\u00BB\0"
    "guilsinglleft\0\u2039\0guilsinglright\0\u203A\0periodcentered\0\u00B7\0middot\0\u00B7\0paragraph\0\u00B6\0perthousand\0\u2030\0germandbls\0\u00DF\0dotlessi\0\u0131\0dotlessj\0\u0237\0"
    "lslash\0\u0142\0Lslash\0\u0141\0ae\0\u00E6\0AE\0\u00C6\0oe\0\u0153\0OE\0\u0152\0registered\0\u00AE\0trademark\0\u2122\0degree\0\u00B0\0brokenbar\0\u00A6\0logicalnot\0\u00AC\0"
    "mu\0\u00B5\0onehalf\0\u00BD\0onequarter\0\u00BC\0threequarters\0\u00BE\0onesuperior\0\u00B9\0twosuperior\0\u00B2\0threesuperior\0\u00B3\0ordfeminine\0\u00AA\0ordmasculine\0\u00BA\0"
    "plusminus\0\u00B1\0multiply\0\u00D7\0divide\0\u00F7\0minus\0\u2212\0lessequal\0\u2264\0greaterequal\0\u2265\0notequal\0\u2260\0approxequal\0\u2248\0similar\0\u223C\0equivalence\0\u2261\0"
    "infinity\0\u221E\0partialdiff\0\u2202\0summation\0\u2211\0product\0\u220F\0integral\0\u222B\0radical\0\u221A\0element\0\u2208\0existential\0\u2203\0universal\0\u2200\0"
    "arrowright\0\u2192\0arrowleft\0\u2190\0arrowup\0\u2191\0arrowdown\0\u2193\0arrowboth\0\u2194\0arrowdblright\0\u21D2\0logicaland\0\u2227\0logicalor\0\u2228\0asteriskmath\0\u2217\0"
    "fraction\0\u2044\0macron\0\u00AF\0dieresis\0\u00A8\0acute\0\u00B4\0cedilla\0\u00B8\0circumflex\0\u02C6\0tilde\0\u02DC\0caron\0\u02C7\0breve\0\u02D8\0dotaccent\0\u02D9\0ring\0\u02DA\0"
    "ogonek\0\u02DB\0hungarumlaut\0\u02DD\0visiblespace\0\u2423\0nbspace\0 \0sfthyphen\0-\0phi1\0\u03D5\0epsilon1\0\u03F5\0theta1\0\u03D1\0angbracketleft\0\u27E8\0angbracketright\0\u27E9\0"
    "checkmark\0\u2713\0triangleright\0\u25B7\0blacksquare\0\u25A0\0square\0\u25A1\0openbullet\0\u25E6\0scaron\0\u0161\0Scaron\0\u0160\0zcaron\0\u017E\0Zcaron\0\u017D\0"
    "ccaron\0\u010D\0Ccaron\0\u010C\0cacute\0\u0107\0Cacute\0\u0106\0nacute\0\u0144\0Nacute\0\u0143\0sacute\0\u015B\0Sacute\0\u015A\0zacute\0\u017A\0Zacute\0\u0179\0"
    "aogonek\0\u0105\0Aogonek\0\u0104\0eogonek\0\u0119\0Eogonek\0\u0118\0zdotaccent\0\u017C\0Zdotaccent\0\u017B\0ecaron\0\u011B\0Ecaron\0\u011A\0rcaron\0\u0159\0Rcaron\0\u0158\0"
    "uring\0\u016F\0Uring\0\u016E\0dcaron\0\u010F\0tcaron\0\u0165\0dcroat\0\u0111\0Dcroat\0\u0110\0abreve\0\u0103\0Abreve\0\u0102\0gbreve\0\u011F\0Gbreve\0\u011E\0"
    "scedilla\0\u015F\0Scedilla\0\u015E\0Idotaccent\0\u0130\0ohungarumlaut\0\u0151\0Ohungarumlaut\0\u0150\0uhungarumlaut\0\u0171\0Uhungarumlaut\0\u0170\0amacron\0\u0101\0emacron\0\u0113\0"
    "imacron\0\u012B\0omacron\0\u014D\0umacron\0\u016B\0.notdef\0\0";

std::string pdf_letter(const std::string& name)
{
    std::string out;
    if (name.size() == 1)
        return name;
    for (const char* p = kLetters; *p;) {
        const char* text = p + strlen(p) + 1;
        if (name == p)
            return text;
        p = text + strlen(text) + 1;
    }
    const size_t dot = name.find('.'); // "a.alt"
    if (dot != std::string::npos && dot)
        return pdf_letter(name.substr(0, dot));
    const size_t join = name.find('_'); // "f_f_i"
    if (join != std::string::npos && join && join + 1 < name.size() && name.size() < 40) {
        const std::string a = pdf_letter(name.substr(0, join)), b = pdf_letter(name.substr(join + 1));
        return a.empty() || b.empty() ? "" : a + b;
    }
    const size_t digits = !name.compare(0, 3, "uni") ? 3 : name[0] == 'u' ? 1 : 0;
    if (digits && name.size() >= digits + 4 && name.find_first_not_of("0123456789ABCDEFabcdef", digits) == std::string::npos) {
        if (digits == 1)
            append_utf8(out, (uint32_t)strtoul(name.c_str() + 1, nullptr, 16));
        for (size_t i = 3; digits == 3 && i + 4 <= name.size() && i < 40; i += 4)
            append_utf8(out, (uint32_t)strtoul(name.substr(i, 4).c_str(), nullptr, 16));
        return out;
    }
    const std::string entity = "&" + name + ";";
    return html_entity(entity.data(), entity.data() + entity.size(), out, true) ? out : "";
}

// ---- Encodings ----

static const uint16_t kMac[128] = {
    0xC4, 0xC5, 0xC7, 0xC9, 0xD1, 0xD6, 0xDC, 0xE1, 0xE0, 0xE2, 0xE4, 0xE3, 0xE5, 0xE7, 0xE9, 0xE8, 0xEA, 0xEB, 0xED, 0xEC, 0xEE, 0xEF, 0xF1, 0xF3, 0xF2, 0xF4, 0xF6, 0xF5, 0xFA, 0xF9, 0xFB, 0xFC,
    0x2020, 0xB0, 0xA2, 0xA3, 0xA7, 0x2022, 0xB6, 0xDF, 0xAE, 0xA9, 0x2122, 0xB4, 0xA8, 0x2260, 0xC6, 0xD8, 0x221E, 0xB1, 0x2264, 0x2265, 0xA5, 0xB5, 0x2202, 0x2211, 0x220F, 0x3C0, 0x222B, 0xAA, 0xBA, 0x3A9, 0xE6, 0xF8,
    0xBF, 0xA1, 0xAC, 0x221A, 0x192, 0x2248, 0x2206, 0xAB, 0xBB, 0x2026, 0x20, 0xC0, 0xC3, 0xD5, 0x152, 0x153, 0x2013, 0x2014, 0x201C, 0x201D, 0x2018, 0x2019, 0xF7, 0x25CA, 0xFF, 0x178, 0x2044, 0x20AC, 0x2039, 0x203A, 0xFB01, 0xFB02,
    0x2021, 0xB7, 0x201A, 0x201E, 0x2030, 0xC2, 0xCA, 0xC1, 0xCB, 0xC8, 0xCD, 0xCE, 0xCF, 0xCC, 0xD3, 0xD4, 0xF8FF, 0xD2, 0xDA, 0xDB, 0xD9, 0x131, 0x2C6, 0x2DC, 0xAF, 0x2D8, 0x2D9, 0x2DA, 0xB8, 0x2DD, 0x2DB, 0x2C7};

static const uint16_t kStandard[96] = { // from 0xA0
    0, 0xA1, 0xA2, 0xA3, 0x2044, 0xA5, 0x192, 0xA7, 0xA4, 0x27, 0x201C, 0xAB, 0x2039, 0x203A, 0xFB01, 0xFB02, 0, 0x2013, 0x2020, 0x2021, 0xB7, 0, 0xB6, 0x2022, 0x201A, 0x201E, 0x201D, 0xBB, 0x2026, 0x2030, 0, 0xBF,
    0, 0x60, 0xB4, 0x2C6, 0x2DC, 0xAF, 0x2D8, 0x2D9, 0xA8, 0, 0x2DA, 0xB8, 0, 0x2DD, 0x2DB, 0x2C7, 0x2014, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0xC6, 0, 0xAA, 0, 0, 0, 0, 0x141, 0xD8, 0x152, 0xBA, 0, 0, 0, 0, 0, 0xE6, 0, 0, 0, 0x131, 0, 0, 0x142, 0xF8, 0x153, 0xDF, 0, 0, 0, 0};

static const uint16_t kSymbol[] = { // from 0x40, then from 0xA0
    0x2245, 0x391, 0x392, 0x3A7, 0x394, 0x395, 0x3A6, 0x393, 0x397, 0x399, 0x3D1, 0x39A, 0x39B, 0x39C, 0x39D, 0x39F, 0x3A0, 0x398, 0x3A1, 0x3A3, 0x3A4, 0x3A5, 0x3C2, 0x3A9, 0x39E, 0x3A8, 0x396, 0x5B, 0x2234, 0x5D, 0x22A5, 0x5F,
    0, 0x3B1, 0x3B2, 0x3C7, 0x3B4, 0x3B5, 0x3C6, 0x3B3, 0x3B7, 0x3B9, 0x3D5, 0x3BA, 0x3BB, 0x3BC, 0x3BD, 0x3BF, 0x3C0, 0x3B8, 0x3C1, 0x3C3, 0x3C4, 0x3C5, 0x3D6, 0x3C9, 0x3BE, 0x3C8, 0x3B6, 0x7B, 0x7C, 0x7D, 0x223C, 0,
    0x20AC, 0x3D2, 0x2032, 0x2264, 0x2044, 0x221E, 0x192, 0x2663, 0x2666, 0x2665, 0x2660, 0x2194, 0x2190, 0x2191, 0x2192, 0x2193, 0xB0, 0xB1, 0x2033, 0x2265, 0xD7, 0x221D, 0x2202, 0x2022, 0xF7, 0x2260, 0x2261, 0x2248, 0x2026, 0x7C, 0x2D, 0x21B5,
    0x2135, 0x2111, 0x211C, 0x2118, 0x2297, 0x2295, 0x2205, 0x2229, 0x222A, 0x2283, 0x2287, 0x2284, 0x2282, 0x2286, 0x2208, 0x2209, 0x2220, 0x2207, 0xAE, 0xA9, 0x2122, 0x220F, 0x221A, 0x22C5, 0xAC, 0x2227, 0x2228, 0x21D4, 0x21D0, 0x21D1, 0x21D2, 0x21D3};

static uint32_t symbol_letter(uint32_t code)
{
    const uint32_t i = code >= 0x40 && code < 0x80 ? code - 0x40 : code >= 0xA0 && code < 0xE0 ? code - 0x60 : 0;
    return code == 0x40 || i ? kSymbol[i] : code < 0x40 ? code : 0;
}

// The widths of Helvetica and Times from "space" to "~", that files can leave out. In fifths.
static const uint8_t kSans[96] = "\x38\x38\x47\x6F\x6F\xB2\x85\x26\x43\x43\x4E\x75\x38\x43\x38\x38\x6F\x6F\x6F\x6F\x6F\x6F\x6F\x6F\x6F\x6F\x38\x38\x75\x75\x75\x6F"
    "\xCB\x85\x85\x90\x90\x85\x7A\x9C\x90\x38\x64\x85\x6F\xA7\x90\x9C\x85\x9C\x90\x85\x7A\x90\x85\xBD\x85\x85\x7A\x38\x38\x38\x5E\x6F"
    "\x43\x6F\x6F\x64\x6F\x6F\x38\x6F\x6F\x2C\x2C\x64\x2C\xA7\x6F\x6F\x6F\x6F\x43\x64\x38\x6F\x64\x90\x64\x64\x64\x43\x34\x43\x75";
static const uint8_t kSerif[96] = "\x32\x43\x52\x64\x64\xA7\x9C\x24\x43\x43\x64\x71\x32\x43\x32\x38\x64\x64\x64\x64\x64\x64\x64\x64\x64\x64\x38\x38\x71\x71\x71\x59"
    "\xB8\x90\x85\x85\x90\x7A\x6F\x90\x90\x43\x4E\x90\x7A\xB2\x90\x90\x6F\x90\x85\x6F\x7A\x90\x90\xBD\x90\x90\x7A\x43\x38\x43\x5E\x64"
    "\x43\x59\x64\x59\x64\x59\x43\x64\x64\x38\x38\x64\x38\x9C\x64\x64\x64\x64\x43\x4E\x38\x64\x64\x90\x64\x64\x59\x60\x28\x60\x6C";

static uint32_t store(PageFont& f, const std::string& text)
{
    if (text.empty())
        return 0;
    const char *p = text.data(), *end = p + text.size();
    const uint32_t cp = next_utf8(p, end);
    if (p == end || f.pool.size() + text.size() >= (64u << 20))
        return cp;
    const uint32_t at = (uint32_t)f.pool.size();
    f.pool.append(text.c_str(), text.size() + 1);
    return kInPool | at;
}

// ---- Tables of a font ----

static void sort_ranges(std::vector<PageFont::Range>& r)
{
    std::stable_sort(r.begin(), r.end(), [](const PageFont::Range& a, const PageFont::Range& b) { return a.first < b.first; });
}

static uint32_t code_of(const std::string& s)
{
    uint32_t v = 0;
    for (const char c : s)
        v = v << 8 | (uint8_t)c;
    return v;
}

void PageFonts::load_map(const PdfVal& source, PageFont& f, bool unicode)
{
    std::string text;
    if (!file_.stream(source, &text, 32u << 20))
        return;
    PdfLex lex(text.data(), text.data() + text.size(), 0, false);
    const auto letters = [&](const PdfVal& v) {
        const std::string s = file_.bytes(v);
        return s.size() == 1 ? store(f, decode_text((const uint8_t*)s.data(), 1, Encoding::Windows1252)) : store(f, decode_text((const uint8_t*)s.data(), s.size(), Encoding::Utf16Be));
    };
    std::vector<PageFont::Range>& to = unicode ? f.unicode : f.glyphs;
    int mode = 0;
    bool any_long = false;
    for (PdfVal v = lex.next(); v.kind != PdfKind::None; v = lex.next()) {
        if (v.kind == PdfKind::Word) {
            mode = v.is("beginbfchar") || v.is("begincidchar") ? 1 : v.is("beginbfrange") || v.is("begincidrange") ? 2 : v.is("begincodespacerange") ? 3 : 0;
            continue;
        }
        if (!mode || v.kind != PdfKind::String)
            continue;
        const std::string a = file_.bytes(v);
        const std::string b = mode == 1 ? a : file_.bytes(lex.next());
        const uint32_t first = code_of(a), last = std::max(first, std::min(code_of(b), first + 65535));
        if (mode == 3) {
            any_long = any_long || a.size() > 1;
            if (a.size() == 1 && !unicode)
                for (uint32_t i = first; i <= last && i < 256; i++)
                    f.one_byte[i] = true;
            continue;
        }
        const PdfVal value = lex.next();
        if (value.kind == PdfKind::Array) {
            PdfLex each(value);
            for (uint32_t i = first; i <= last; i++) {
                const PdfVal x = each.next();
                if (x.kind != PdfKind::String)
                    break;
                to.push_back({i, i, letters(x)});
            }
        } else if (value.kind == PdfKind::String) {
            const uint32_t x = letters(value);
            if (x & kInPool && last > first) { // only the last letter changes
                const std::string whole = f.pool.c_str() + (x & ~kInPool);
                size_t cut = whole.size() - 1;
                while (cut && ((uint8_t)whole[cut] & 0xC0) == 0x80)
                    cut--;
                const char* p = whole.data() + cut;
                const uint32_t tail = next_utf8(p, whole.data() + whole.size());
                for (uint32_t i = first; i <= last && i - first < 256; i++) {
                    std::string one = whole.substr(0, cut);
                    append_utf8(one, tail + (i - first));
                    to.push_back({i, i, store(f, one)});
                }
            } else {
                to.push_back({first, last, x});
            }
        } else if (value.kind == PdfKind::Number && value.number >= 0 && value.number < 1e6) {
            to.push_back({first, last, (uint32_t)value.number});
        }
    }
    if (!unicode && !any_long) // all the codes have one byte
        std::fill(f.one_byte, f.one_byte + 256, true);
    sort_ranges(to);
}

// Which letter each glyph of a TrueType font draws, for files that do not say it.
static void load_truetype(const std::string& s, PageFont& f)
{
    const auto u16 = [&](size_t at) { return at + 2 <= s.size() ? (uint32_t)((uint8_t)s[at] << 8 | (uint8_t)s[at + 1]) : 0; };
    const auto u32 = [&](size_t at) { return u16(at) << 16 | u16(at + 2); };
    size_t map = 0;
    for (uint32_t i = 0, n = u16(4); i < n; i++)
        if (!s.compare(std::min(s.size(), 12 + (size_t)i * 16), 4, "cmap"))
            map = u32(12 + (size_t)i * 16 + 8);
    if (!map)
        return;
    size_t small = 0, big = 0;
    for (uint32_t i = 0, n = std::min(u16(map + 2), 64u); i < n; i++) {
        const size_t at = map + 4 + (size_t)i * 8, place = map + u32(at + 4);
        const uint32_t system = u16(at), kind = u16(at + 2);
        if (system != 0 && !(system == 3 && (kind == 1 || kind == 10)))
            continue;
        if (u16(place) == 4)
            small = place;
        else if (u16(place) == 12)
            big = place;
    }
    if (big) {
        for (uint32_t i = 0, n = std::min(u32(big + 12), 100000u); i < n; i++) {
            const size_t at = big + 16 + (size_t)i * 12;
            const uint32_t from = u32(at), to = u32(at + 4), glyph = u32(at + 8);
            if (to >= from && to - from < 65536 && from <= 0x10FFFF)
                f.unicode.push_back({glyph, glyph + (to - from), from});
        }
    } else if (small) {
        const uint32_t n = u16(small + 6) / 2;
        const size_t ends = small + 14, starts = ends + 2 * n + 2, deltas = starts + 2 * n, offsets = deltas + 2 * n;
        for (uint32_t i = 0; i < n; i++) {
            const uint32_t from = u16(starts + 2 * i), to = u16(ends + 2 * i), delta = u16(deltas + 2 * i), offset = u16(offsets + 2 * i);
            for (uint32_t c = from; c <= to && c != 0xFFFF && f.unicode.size() < 100000; c++) {
                uint32_t glyph = c + delta;
                if (offset) {
                    glyph = u16(offsets + 2 * i + offset + 2 * (size_t)(c - from));
                    glyph += glyph ? delta : 0;
                }
                if (glyph & 0xFFFF)
                    f.unicode.push_back({glyph & 0xFFFF, glyph & 0xFFFF, c});
            }
        }
    }
    sort_ranges(f.unicode);
}

void PageFonts::load_simple(const PdfVal& dict, const PdfVal& about, PageFont& f)
{
    const std::string name = file_.get(dict, "BaseFont").name();
    const PdfVal encoding = file_.get(dict, "Encoding"), base = encoding.kind == PdfKind::Dict ? file_.get(encoding, "BaseEncoding") : encoding;
    const bool symbol = name.find("Symbol") != std::string::npos, type1 = file_.get(dict, "Subtype").is("Type1");
    const PdfVal program = file_.get(about, "FontFile");
    for (uint32_t c = 0; c < 256; c++) {
        uint32_t u = c < 32 ? 0 : c;
        if (symbol && !base)
            u = symbol_letter(c);
        else if (c >= 128 && base.is("MacRomanEncoding"))
            u = kMac[c - 128];
        else if (c >= 128 && type1 && !base)
            u = c >= 160 ? kStandard[c - 160] : 0;
        else if (c >= 128) {
            const uint8_t byte = (uint8_t)c;
            u = store(f, decode_text(&byte, 1, Encoding::Windows1252));
        }
        f.letter[c] = u == 0xFB01 ? store(f, "fi") : u == 0xFB02 ? store(f, "fl") : u;
    }
    if (program && !base) { // it says its own codes: "dup 65 /A put"
        std::string text;
        if (file_.stream(program, &text, 16u << 20)) {
            const size_t start = text.find("/Encoding"), end = std::min(text.size(), text.find("eexec"));
            if (start < end) {
                PdfLex lex(text.data() + start, text.data() + end, 0, false);
                for (PdfVal v = lex.next(); v.kind != PdfKind::None; v = lex.next()) {
                    if (v.is("def") || v.is("readonly"))
                        break;
                    if (!v.is("dup"))
                        continue;
                    const PdfVal code = lex.next(), letter = lex.next();
                    if (code.kind == PdfKind::Number && code.number >= 0 && code.number < 256 && letter.kind == PdfKind::Name)
                        f.letter[(int)code.number] = store(f, pdf_letter(letter.name()));
                }
            }
        }
    }
    int code = 0;
    PdfLex changes(encoding.kind == PdfKind::Dict ? file_.get(encoding, "Differences") : PdfVal());
    for (PdfVal v = changes.next(); v.kind != PdfKind::None; v = changes.next()) {
        v = file_.resolve(v);
        if (v.kind == PdfKind::Number)
            code = v.number >= 0 && v.number < 256 ? (int)v.number : 256;
        else if (v.kind == PdfKind::Name && code < 256)
            f.letter[code++] = store(f, pdf_letter(v.name()));
    }
    // Widths
    const PdfVal widths = file_.get(dict, "Widths");
    const float missing = (float)file_.number(about, "MissingWidth");
    if (widths.kind == PdfKind::Array) {
        std::fill(f.width, f.width + 256, missing);
        PdfLex lex(widths);
        for (int c = (int)std::max(0.0, std::min(file_.number(dict, "FirstChar"), 256.0)); c < 256; c++) {
            const PdfVal v = file_.resolve(lex.next());
            if (v.kind == PdfKind::None)
                break;
            f.width[c] = (float)v.number;
        }
    } else {
        const bool serif = name.find("Times") != std::string::npos || pdf_int(file_.number(about, "Flags")) & 2;
        for (int c = 0; c < 256; c++) {
            const uint32_t u = f.letter[c];
            f.width[c] = f.style & kCode ? 600.0f : u >= 32 && u < 127 ? 5.0f * (serif ? kSerif : kSans)[u - 32] : 550.0f;
        }
    }
}

void PageFonts::load(const PdfVal& dict, PageFont& f)
{
    const PdfVal kind = file_.get(dict, "Subtype");
    PdfVal child;
    if (kind.is("Type0")) {
        PdfLex lex(file_.get(dict, "DescendantFonts"));
        child = file_.resolve(lex.next());
    }
    const PdfVal about = file_.get(child ? child : dict, "FontDescriptor");
    std::string name = file_.get(dict, "BaseFont").name();
    if (name.size() > 7 && name[6] == '+')
        name.erase(0, 7);
    const auto has = [&](std::initializer_list<const char*> words) {
        for (const char* w : words)
            if (name.find(w) != std::string::npos)
                return true;
        return false;
    };
    const int flags = pdf_int(file_.number(about, "Flags"));
    f.style = (uint8_t)((flags & 0x40000 || file_.number(about, "FontWeight") >= 600 || has({"Bold", "bold", "BOLD", "Black", "Heavy", "Demi", "CMBX", "CMB1", "SFBX"}) ? kBold : 0) |
                        (flags & 64 || file_.number(about, "ItalicAngle") != 0 || has({"Italic", "italic", "Oblique", "CMTI", "CMSL", "CMMI", "SFTI"}) ? kItalic : 0) |
                        (flags & 1 || has({"Courier", "Mono", "Consol", "CMTT", "Typewriter", "SFTT"}) ? kCode : 0));
    if (!child) {
        load_simple(dict, about, f);
        if (kind.is("Type3")) {
            PdfLex lex(file_.get(dict, "FontMatrix"));
            f.scale = std::abs(file_.resolve(lex.next()).number);
        }
    } else {
        f.wide = true;
        f.missing = (float)file_.number(child, "DW", 1000);
        PdfLex lex(file_.get(child, "W"));
        const auto bits = [](double d) { const float x = (float)d; uint32_t u; memcpy(&u, &x, 4); return u; };
        const auto code = [](double d) { return (uint32_t)std::max(0.0, std::min(d, 1e6)); };
        for (PdfVal v = file_.resolve(lex.next()); v.kind == PdfKind::Number; v = file_.resolve(lex.next())) {
            const uint32_t first = code(v.number);
            v = file_.resolve(lex.next());
            if (v.kind == PdfKind::Array) {
                PdfLex each(v);
                uint32_t c = first;
                for (v = file_.resolve(each.next()); v.kind == PdfKind::Number; v = file_.resolve(each.next()), c++)
                    f.widths.push_back({c, c, bits(v.number)});
            } else {
                f.widths.push_back({first, code(v.number), bits(file_.resolve(lex.next()).number)});
            }
        }
        sort_ranges(f.widths);
        const PdfVal encoding = file_.get(dict, "Encoding");
        if (encoding.kind == PdfKind::Dict) {
            load_map(encoding, f, false);
        } else {
            const std::string e = encoding.name();
            static const struct { const char* name; uint32_t page; } kPages[] = {{"GBK", 936}, {"GB-EUC", 936}, {"GBpc", 936}, {"RKSJ", 932}, {"B5", 950}, {"KSC", 949}, {"UCS2", 1200}, {"UTF16", 1200}};
            for (const auto& k : kPages)
                if (e.find(k.name) != std::string::npos)
                    f.code_page = k.page;
        }
    }
    const PdfVal unicode = file_.get(dict, "ToUnicode");
    if (unicode.kind == PdfKind::Dict)
        load_map(unicode, f, true);
    if (f.wide && f.unicode.empty() && !f.code_page) {
        std::string program;
        const PdfVal data = file_.get(about, "FontFile2");
        if (data && !(file_.get(child, "CIDToGIDMap").kind == PdfKind::Dict) && file_.stream(data, &program, 64u << 20))
            load_truetype(program, f);
    }
    if (!f.wide) {
        for (const PageFont::Range& r : f.unicode)
            for (uint32_t c = r.first; c <= r.last && c < 256; c++)
                if (r.value)
                    f.letter[c] = r.value & kInPool ? r.value : r.value + (c - r.first);
        std::vector<PageFont::Range>().swap(f.unicode);
    }
}

const PageFont* PageFonts::get(const PdfVal& ref)
{
    const uint32_t object = ref.kind == PdfKind::Ref ? (uint32_t)std::min(ref.number, 1e9) : 0;
    for (Known& k : known_)
        if (k.object == object && (object || k.place == ref.p)) {
            k.used = true;
            return k.font.get();
        }
    known_.push_back({object, ref.p, true, std::unique_ptr<PageFont>(new PageFont)});
    PageFont& f = *known_.back().font;
    load(file_.resolve(ref), f);
    return &f;
}

void PageFonts::trim()
{
    const bool many = known_.size() > 48;
    known_.erase(std::remove_if(known_.begin(), known_.end(), [&](const Known& k) { return !k.object || (many && !k.used); }), known_.end());
    for (Known& k : known_)
        k.used = false;
}
