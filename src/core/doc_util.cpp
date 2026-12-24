#include "doc_util.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "deflate.h"
#include "jpeg_info.h"
#include "text.h"

static bool alnum(char c) { return (c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'z'); }

void DocInput::note(const wchar_t* text)
{
    for (const std::wstring& n : doc.notes)
        if (n == text)
            return;
    doc.notes.push_back(text);
}

int find_name(const char* const* names, int count, const char* s, size_t n)
{
    int lo = 0, hi = count - 1;
    while (lo <= hi) {
        const int mid = (lo + hi) / 2;
        int c = strncmp(names[mid], s, n);
        if (!c && names[mid][n])
            c = 1;
        if (!c)
            return mid;
        if (c < 0)
            lo = mid + 1;
        else
            hi = mid - 1;
    }
    return -1;
}

// ---- Text ----

void add_text(std::vector<Span>& spans, const char* s, size_t n, uint8_t style, const std::string& link)
{
    if (!n)
        return;
    if (spans.empty() || spans.back().image >= 0 || spans.back().style != style || spans.back().link != link) {
        spans.emplace_back();
        spans.back().style = style;
        spans.back().link = link;
    }
    spans.back().text.append(s, n);
}

void append_spans(std::vector<Span>& to, std::vector<Span>&& from)
{
    for (Span& s : from)
        if (s.image >= 0 || (to.empty() && !s.text.empty()))
            to.push_back(std::move(s));
        else
            add_text(to, s.text, s.style, s.link);
}

std::string plain_text(const std::vector<Span>& spans)
{
    std::string out;
    for (const Span& s : spans)
        out += s.text;
    return out;
}

void cat(std::string& out, std::initializer_list<Piece> parts)
{
    for (const Piece& p : parts)
        if (p.s) {
            out.append(p.s, p.n == Piece::kToEnd ? strlen(p.s) : p.n);
        } else {
            char b[24];
            out.append(b, (size_t)snprintf(b, sizeof b, "%lld", (long long)p.n));
        }
}

const char* style_tag(uint8_t bit)
{
    switch (bit) {
    case kBold: return "strong";
    case kItalic: return "em";
    case kCode: return "code";
    case kStrike: return "s";
    case kUnderline: return "u";
    case kSuper: return "sup";
    case kSub: return "sub";
    default: return "a";
    }
}

// Each name goes before its character.
static const char kLatin1[] = // these also work without ";"
    "nbsp\u00A0iexcl¡cent¢pound£curren¤yen¥brvbar¦sect§uml¨copy©ordfªlaquo«not¬shy\u00ADreg®macr¯deg°plusmn±sup2²sup3³acute´micro"
    "µpara¶middot·cedil¸sup1¹ordmºraquo»frac14¼frac12½frac34¾iquest¿AgraveÀAacuteÁAcircÂAtildeÃAumlÄAringÅAEligÆCcedilÇEgraveÈ"
    "EacuteÉEcircÊEumlËIgraveÌIacuteÍIcircÎIumlÏETHÐNtildeÑOgraveÒOacuteÓOcircÔOtildeÕOumlÖtimes×OslashØUgraveÙUacuteÚUcircÛUumlÜ"
    "YacuteÝTHORNÞszligßagraveàaacuteáacircâatildeãaumläaringåaeligæccedilçegraveèeacuteéecircêeumlëigraveìiacuteíicircîiumlïethð"
    "ntildeñograveòoacuteóocircôotildeõoumlödivide÷oslashøugraveùuacuteúucircûuumlüyacuteýthornþyumlÿ";
static const char kOthers[] =
    "ndash–mdash—lsquo‘rsquo’sbquo‚ldquo“rdquo”bdquo„bull•hellip…trade™euro€rarr→larr←uarr↑darr↓harr↔rArr⇒lArr⇐hArr⇔lsaquo‹rsaquo›"
    "dagger†Dagger‡permil‰prime′Prime″ensp\u2002emsp\u2003thinsp\u2009zwnj\u200Czwj\u200Dlrm\u200Erlm\u200FOEligŒoeligœScaronŠscaronš"
    "YumlŸfnofƒcircˆtilde˜minus−ne≠le≤ge≥asymp≈equiv≡infin∞sum∑prod∏radic√part∂int∫forall∀exist∃empty∅isin∈notin∉cap∩cup∪sub⊂sup⊃"
    "and∧or∨nabla∇there4∴prop∝ang∠perp⊥oplus⊕otimes⊗sdot⋅lceil⌈rceil⌉lfloor⌊rfloor⌋loz◊spades♠clubs♣hearts♥diams♦check✓star☆phone☎"
    "AlphaΑBetaΒGammaΓDeltaΔEpsilonΕZetaΖEtaΗThetaΘIotaΙKappaΚLambdaΛMuΜNuΝXiΞOmicronΟPiΠRhoΡSigmaΣTauΤUpsilonΥPhiΦChiΧPsiΨOmegaΩ"
    "alphaαbetaβgammaγdeltaδepsilonεzetaζetaηthetaθiotaιkappaκlambdaλmuμnuνxiξomicronοpiπrhoρsigmafςsigmaσtauτupsilonυphiφchiχpsiψomegaω"
    "frasl⁄oline‾image\u2111real\u211Calefsym\u2135crarr↵";

size_t html_entity(const char* p, const char* end, std::string& out)
{
    const char* q = p + 1;
    if (q < end && *q == '#') {
        q++;
        const bool hex = q < end && (*q | 32) == 'x';
        q += hex;
        const char* digits = q;
        uint32_t cp = 0;
        for (; q < end; q++) {
            const char d = (char)(*q | 32);
            const int v = *q >= '0' && *q <= '9' ? *q - '0' : hex && d >= 'a' && d <= 'f' ? d - 'a' + 10 : -1;
            if (v < 0)
                break;
            cp = cp > 0x10FFFF ? cp : cp * (hex ? 16 : 10) + (uint32_t)v;
        }
        if (q == digits)
            return 0;
        if (cp >= 128 && cp < 160) { // written by programs that think in Windows-1252
            const uint8_t byte = (uint8_t)cp;
            out += decode_text(&byte, 1, Encoding::Windows1252);
        } else {
            append_utf8(out, cp ? cp : 0xFFFD);
        }
        return (size_t)(q - p) + (q < end && *q == ';');
    }
    while (q < end && q - p < 12 && alnum(*q))
        q++;
    const size_t n = (size_t)(q - p) - 1;
    if (!n)
        return 0;
    const bool semi = q < end && *q == ';', loose = semi || (q < end ? *q != '=' : true);
    static const struct { const char* name; char c; } basic[] = {{"amp", '&'}, {"lt", '<'}, {"gt", '>'}, {"quot", '"'}, {"apos", '\''}, {"colon", ':'}, {"Tab", '\t'}, {"NewLine", '\n'}};
    for (const auto& b : basic)
        if (strlen(b.name) == n && !memcmp(b.name, p + 1, n) && loose) {
            out += b.c;
            return n + 1 + semi;
        }
    for (const char* t : {kLatin1, semi ? kOthers : ""})
        while (*t) {
            const char* name = t;
            while (alnum(*t))
                t++;
            const char* c = t;
            next_utf8(t, t + 4);
            if ((size_t)(c - name) == n && !memcmp(name, p + 1, n) && loose) {
                out.append(c, t);
                return n + 1 + semi;
            }
        }
    return 0;
}

// ---- Images ----

const char* image_mime(const uint8_t* d, size_t size)
{
    const auto has = [&](size_t at, const char* s, size_t n) { return size >= at + n && !memcmp(d + at, s, n); };
    if (has(0, "\x89PNG\r\n\x1A\n", 8))
        return "image/png";
    if (has(0, "\xFF\xD8\xFF", 3))
        return "image/jpeg";
    if (has(0, "GIF8", 4))
        return "image/gif";
    if (has(0, "BM", 2) && size > 26)
        return "image/bmp";
    if (has(0, "RIFF", 4) && has(8, "WEBP", 4))
        return "image/webp";
    if (has(0, "II*\0", 4) || has(0, "MM\0*", 4))
        return "image/tiff";
    if (has(4, "ftypavif", 8))
        return "image/avif";
    const std::string head((const char*)d, size < 2048 ? size : 2048);
    const size_t at = head.find_first_not_of(" \t\r\n\xEF\xBB\xBF");
    if (at != std::string::npos && head[at] == '<' && head.find("<svg") != std::string::npos)
        return "image/svg+xml";
    return nullptr;
}

bool image_points(const DocImage& image, float* width, float* height)
{
    const uint8_t* d = image.data.data();
    const size_t n = image.data.size();
    const auto u32 = [&](size_t at) { return (uint32_t)d[at] << 24 | (uint32_t)d[at + 1] << 16 | (uint32_t)d[at + 2] << 8 | d[at + 3]; };
    double w = 0, h = 0;
    JpegInfo j;
    if (image.mime == "image/png" && n > 24) {
        w = u32(16);
        h = u32(20);
    } else if (image.mime == "image/gif" && n > 10) {
        w = d[6] | d[7] << 8;
        h = d[8] | d[9] << 8;
    } else if (image.mime == "image/bmp" && n > 26) {
        w = d[18] | d[19] << 8 | d[20] << 16;
        h = (int32_t)((uint32_t)d[22] | (uint32_t)d[23] << 8 | (uint32_t)d[24] << 16 | (uint32_t)d[25] << 24);
        h = h < 0 ? -h : h;
    } else if (image.mime == "image/jpeg" && read_jpeg_info(d, n, &j)) {
        w = j.orientation > 4 ? j.height : j.width;
        h = j.orientation > 4 ? j.width : j.height;
    }
    const bool known = w > 0 && h > 0 && w < 1e6 && h < 1e6;
    w = known ? w * 0.75 : 0; // 96 pixels per inch
    h = known ? h * 0.75 : 0;
    // The document can give one side, both or none.
    if (image.width > 0 && image.height > 0) {
        *width = image.width;
        *height = image.height;
    } else if (image.width > 0 && known) {
        *width = image.width;
        *height = (float)(image.width * h / w);
    } else if (image.height > 0 && known) {
        *height = image.height;
        *width = (float)(image.height * w / h);
    } else {
        *width = (float)w;
        *height = (float)h;
    }
    return *width > 0 && *height > 0;
}

void append_base64(std::string& out, const uint8_t* d, size_t size)
{
    static const char abc[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const size_t start = out.size();
    out.resize(start + (size + 2) / 3 * 4, '=');
    char* to = &out[start];
    for (size_t i = 0; i < size; i += 3) {
        const uint32_t v = (uint32_t)d[i] << 16 | (i + 1 < size ? (uint32_t)d[i + 1] << 8 : 0) | (i + 2 < size ? d[i + 2] : 0);
        *to++ = abc[v >> 18];
        *to++ = abc[v >> 12 & 63];
        if (i + 1 < size)
            *to++ = abc[v >> 6 & 63];
        if (i + 2 < size)
            *to++ = abc[v & 63];
    }
}

static std::vector<uint8_t> decode_base64(const char* s, size_t n)
{
    std::vector<uint8_t> out;
    out.reserve(n / 4 * 3 + 3);
    uint32_t v = 0;
    int bits = 0;
    for (size_t i = 0; i < n; i++) {
        const char c = s[i];
        const int d = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' || c == '-' ? 62 : c == '/' || c == '_' ? 63 : -1;
        if (d < 0)
            continue;
        v = v << 6 | (uint32_t)d;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back((uint8_t)(v >> bits));
        }
    }
    return out;
}

std::string unescape_url(const std::string& s)
{
    std::string out;
    out.reserve(s.size());
    const auto hex = [](char c) { return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1; };
    for (size_t i = 0; i < s.size(); i++)
        if (s[i] == '%' && i + 2 < s.size() && hex(s[i + 1]) >= 0 && hex(s[i + 2]) >= 0) {
            out += (char)(hex(s[i + 1]) << 4 | hex(s[i + 2]));
            i += 2;
        } else {
            out += s[i];
        }
    return out;
}

int add_image_data(Doc& doc, std::vector<uint8_t>&& data, float width, float height)
{
    const char* mime = image_mime(data.data(), data.size());
    if (!mime)
        return -1;
    DocImage i;
    i.mime = mime;
    i.data = std::move(data);
    i.width = width;
    i.height = height;
    doc.images.push_back(std::move(i));
    return (int)doc.images.size() - 1;
}

static bool starts(const std::string& s, const char* with)
{
    size_t i = 0;
    for (; with[i]; i++)
        if (i >= s.size() || (s[i] >= 'A' && s[i] <= 'Z' ? s[i] | 32 : s[i]) != with[i])
            return false;
    return true;
}

void add_image(DocInput& in, std::vector<Span>& spans, const std::string& src, const std::string& alt, uint8_t style, const std::string& link, float width, float height)
{
    int index = -1;
    if (starts(src, "data:")) {
        const size_t comma = src.find(',');
        // The same picture again, which Markdown can do.
        const std::string key = "data " + std::to_string(src.size()) + " " + std::to_string(crc32(0, src.data(), src.size()));
        const auto seen = in.images.find(key);
        if (seen != in.images.end()) {
            index = seen->second;
        } else if (comma != std::string::npos) {
            if (src.compare(comma < 7 ? 0 : comma - 7, 7, ";base64") == 0) {
                index = add_image_data(in.doc, decode_base64(src.data() + comma + 1, src.size() - comma - 1), width, height);
            } else {
                const std::string raw = unescape_url(src.substr(comma + 1));
                index = add_image_data(in.doc, std::vector<uint8_t>(raw.begin(), raw.end()), width, height);
            }
            in.images[key] = index;
        }
    } else if (starts(src, "http:") || starts(src, "https:") || !src.compare(0, 2, "//")) {
        in.note(L"Images from the internet were not downloaded. They are links now");
        std::string name = alt;
        if (name.empty()) {
            const std::string path = src.substr(0, src.find_first_of("?#"));
            name = path.substr(path.rfind('/') + 1);
        }
        add_text(spans, name.empty() ? "image" : name, style, link.empty() ? src : link);
        return;
    } else if (!src.empty()) {
        // The same file with another size is another image.
        const std::string key = src + "\n" + std::to_string((int)width) + "x" + std::to_string((int)height);
        const auto seen = in.images.find(key);
        if (seen != in.images.end()) {
            index = seen->second;
        } else {
            std::vector<uint8_t> data;
            if (in.load && in.load(src, &data))
                index = add_image_data(in.doc, std::move(data), width, height);
            in.images[key] = index;
        }
    }
    if (index < 0) {
        in.note(L"Some images could not be read. Their description is in their place");
        add_text(spans, alt, style, link);
        return;
    }
    Span s;
    s.text = alt;
    s.style = style;
    s.link = link;
    s.image = index;
    spans.push_back(std::move(s));
}

// ---- Links ----

// False when the link could do something else than open a page or write a message.
static bool clean_link(std::string& s)
{
    s.erase(std::remove_if(s.begin(), s.end(), [](char c) { return (uint8_t)c < 32 || c == 127; }), s.end());
    s.erase(0, std::min(s.find_first_not_of(' '), s.size()));
    while (!s.empty() && s.back() == ' ')
        s.pop_back();
    if (s.empty())
        return false;
    // Two slashes are another computer, for a browser and for Windows.
    if (s.size() > 1 && (s[0] == '/' || s[0] == '\\') && (s[1] == '/' || s[1] == '\\')) {
        if (s[0] != '/' || s[1] != '/')
            return false;
        s.insert(0, "https:");
    }
    const size_t end = s.find_first_of(":/?#");
    if (end == std::string::npos || s[end] != ':')
        return true;
    for (const char* good : {"https:", "http:", "mailto:", "tel:", "ftp:", "sms:"})
        if (starts(s, good) && s.size() > end + 1)
            return true;
    return false;
}

template <class F> static void each_text(Doc& doc, const F& f)
{
    for (Block& b : doc.blocks) {
        f(b.spans, b.kind == BlockKind::Code);
        for (auto& row : b.rows)
            for (TableCell& c : row)
                f(c.spans, false);
    }
}

void finish_doc(Doc& doc)
{
    bool dropped = false;
    each_text(doc, [&](std::vector<Span>& spans, bool code) {
        for (Span& s : spans) {
            if (!s.link.empty() && !clean_link(s.link)) {
                s.link.clear();
                dropped = true;
            }
            // XML does not accept U+FFFE and U+FFFF, not even escaped.
            for (size_t at = 0; (at = s.text.find("\xEF\xBF", at)) != std::string::npos; at += 3)
                if (at + 2 < s.text.size() && (uint8_t)s.text[at + 2] >= 0xBE)
                    s.text[at + 2] = '\xBD';
        }
        if (code)
            return;
        while (!spans.empty() && spans.front().image < 0) {
            std::string& t = spans.front().text;
            t.erase(0, std::min(t.find_first_not_of(" \n"), t.size()));
            if (!t.empty())
                break;
            spans.erase(spans.begin());
        }
        while (!spans.empty() && spans.back().image < 0) {
            std::string& t = spans.back().text;
            while (!t.empty() && (t.back() == ' ' || t.back() == '\n'))
                t.pop_back();
            if (!t.empty())
                break;
            spans.pop_back();
        }
    });
    if (dropped) {
        DocInput in(doc);
        in.note(L"Links that are not web or mail addresses were removed");
    }
}

std::vector<std::string> heading_names(const Doc& doc)
{
    std::vector<std::string> out(doc.blocks.size());
    Names seen;
    for (size_t i = 0; i < doc.blocks.size(); i++) {
        if (doc.blocks[i].kind != BlockKind::Heading)
            continue;
        std::string name;
        for (const char c : plain_text(doc.blocks[i].spans))
            if (c == ' ' || c == '-')
                name += '-';
            else if (alnum(c) || c == '_' || (uint8_t)c >= 128)
                name += c >= 'A' && c <= 'Z' ? (char)(c | 32) : c;
        const int n = seen[name]++;
        out[i] = n ? name + "-" + std::to_string(n) : name;
    }
    return out;
}

void resolve_anchors(DocInput& in)
{
    std::vector<std::string> names;
    each_text(in.doc, [&](std::vector<Span>& spans, bool) {
        for (Span& s : spans) {
            if (s.link.empty() || s.link[0] != '#')
                continue;
            if (names.empty())
                names = heading_names(in.doc);
            auto found = in.anchors.find(s.link.substr(1));
            if (found == in.anchors.end())
                found = in.anchors.find(unescape_url(s.link.substr(1)));
            size_t at = found == in.anchors.end() ? names.size() : (size_t)found->second;
            at += at + 1 < names.size() && in.doc.blocks[at].kind == BlockKind::PageBreak;
            s.link = at < names.size() && !names[at].empty() ? "#" + names[at] : "";
        }
    });
}

// ---- Tables ----

static const size_t kMostColumns = 4096;
static const size_t kMostExtraCells = 1000000;

void limit_spans(Block& table)
{
    size_t extra = 0;
    for (size_t r = 0; r < table.rows.size(); r++) {
        size_t column = 0;
        for (TableCell& c : table.rows[r]) {
            c.rowspan = (uint16_t)std::max<size_t>(1, std::min<size_t>(c.rowspan, table.rows.size() - r));
            c.colspan = std::max<uint16_t>(1, c.colspan);
            column += c.colspan;
            if (column > kMostColumns)
                c.colspan = 1;
            extra += (size_t)c.colspan * c.rowspan - 1;
            if (extra > kMostExtraCells)
                c.colspan = c.rowspan = 1;
        }
    }
}

Grid make_grid(const Block& table)
{
    Grid g;
    g.rows.resize(table.rows.size());
    size_t extra = 0;
    for (size_t r = 0; r < table.rows.size(); r++) {
        size_t column = 0;
        for (const TableCell& c : table.rows[r]) {
            while (column < g.rows[r].size() && g.rows[r][column].cell)
                column++;
            size_t wide = std::max<size_t>(1, c.colspan), tall = std::max<size_t>(1, std::min<size_t>(c.rowspan, table.rows.size() - r));
            extra += wide * tall - 1;
            if (extra > kMostExtraCells || column + wide > kMostColumns)
                wide = tall = 1;
            g.merged = g.merged || wide * tall > 1;
            for (size_t y = r; y < r + tall; y++) {
                std::vector<GridCell>& row = g.rows[y];
                if (row.size() < column + wide)
                    row.resize(column + wide);
                for (size_t x = column; x < column + wide; x++)
                    if (!row[x].cell)
                        row[x].cell = &c;
            }
            g.rows[r][column].first = true;
            if (g.align.size() < column + 1)
                g.align.resize(column + 1, 0xFF);
            if (g.align[column] == 0xFF && !c.spans.empty() && (r || !table.header || table.rows.size() == 1 || c.align))
                g.align[column] = c.align;
            column += wide;
        }
        g.columns = std::max(g.columns, g.rows[r].size());
    }
    g.align.resize(g.columns, 0);
    for (uint8_t& a : g.align)
        a = a == 0xFF ? 0 : a;
    return g;
}

// ---- Walking ----

void walk_spans(const std::vector<Span>& spans, InlineSink& to)
{
    uint8_t open[8];
    int count = 0;
    const std::string* link = nullptr;
    for (size_t i = 0; i <= spans.size(); i++) {
        const Span* s = i < spans.size() ? &spans[i] : nullptr;
        if (s && s->text.empty() && s->image < 0)
            continue;
        uint8_t want = s ? (uint8_t)((s->style & 127) | (s->link.empty() ? 0 : kLinkBit)) : 0;
        const auto wanted = [&](uint8_t bit) { return (want & bit) && (bit != kLinkBit || *link == s->link); };
        int keep = 0;
        while (keep < count && wanted(open[keep]))
            keep++;
        uint8_t have = 0;
        for (int k = 0; k < keep; k++)
            have |= open[k];
        // Nothing can open inside of code.
        if (keep && open[keep - 1] == kCode && have != want)
            have &= (uint8_t)~open[--keep];
        while (count > keep)
            to.close(open[--count]);
        // First the style that lasts longest, so the others fit inside.
        while (have != want) {
            uint8_t best = 0;
            size_t best_length = 0;
            for (int bit = 1; bit < 256; bit <<= 1) {
                if (!(want & bit) || (have & bit))
                    continue;
                size_t n = 1;
                while (bit != kCode && n < 32 && i + n < spans.size() && (bit == kLinkBit ? spans[i + n].link == s->link : (spans[i + n].style & bit) != 0))
                    n++;
                if (bit == kCode)
                    n = 0;
                if (!best || n > best_length) {
                    best = (uint8_t)bit;
                    best_length = n;
                }
            }
            if (best == kLinkBit)
                link = &s->link;
            to.open(best, *s);
            open[count++] = best;
            have |= best;
        }
        if (s)
            to.text(*s);
    }
}

int Nesting::quotes() const
{
    int n = 0;
    for (const Level& l : levels)
        n += l.quote;
    return n;
}

bool Nesting::move_to(const Block& b, const std::function<void(const Level&)>& opened, const std::function<void(const Level&)>& closed)
{
    const bool item = b.kind == BlockKind::ListItem;
    const int limit = (b.kind == BlockKind::Heading ? 0 : b.level) + item; // lists of this level and more end here
    const int quote = std::min<int>(b.quote, kMaxQuote);
    const auto pop = [&] {
        const Level l = levels.back();
        levels.pop_back();
        closed(l);
    };
    const auto last_list = [&]() -> const Level* {
        for (size_t i = levels.size(); i--;)
            if (!levels[i].quote)
                return &levels[i];
        return nullptr;
    };
    const Level* list;
    while (!levels.empty() && (quotes() > quote || ((list = last_list()) && list->level >= limit)))
        pop();
    bool same = false;
    if (item && (list = last_list()) && list->level == b.level) {
        while (levels.back().quote)
            pop();
        const Level& top = levels.back();
        same = quotes() == quote && top.ordered == b.ordered && (!b.ordered || top.number + 1 == b.number);
        if (!same)
            pop();
    }
    while (quotes() < quote) {
        levels.push_back({true, false, 0, 0, 0, 0});
        opened(levels.back());
    }
    return same;
}
