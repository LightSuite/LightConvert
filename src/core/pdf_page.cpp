#include "pdf_page.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "text.h"

static const size_t kMostContent = 128u << 20; // bytes of the content of a page
static const size_t kMostWords = 400000, kMostRules = 40000, kMostPictures = 4000, kMostLinks = 2000;
static const uint64_t kMostSteps = 40000000;   // of a page: forms inside of forms can be endless
static const uint64_t kMostWork = 512u << 20;
static const float kGap = 0.15f;               // of the size of the letters: from here on it is a space

namespace {
struct Matrix {
    double a = 1, b = 0, c = 0, d = 1, e = 0, f = 0;
    Matrix() {}
    Matrix(double a_, double b_, double c_, double d_, double e_, double f_) : a(a_), b(b_), c(c_), d(d_), e(e_), f(f_) {}
    double x(double px, double py) const { return px * a + py * c + e; }
    double y(double px, double py) const { return px * b + py * d + f; }
};

static Matrix operator*(const Matrix& m, const Matrix& n) // first m, then n
{
    return Matrix(m.a * n.a + m.b * n.c, m.a * n.b + m.b * n.d, m.c * n.a + m.d * n.c, m.c * n.b + m.d * n.d, n.x(m.e, m.f), n.y(m.e, m.f));
}

static int four(PdfFile& file, const PdfVal& list, double* to, int count = 4)
{
    PdfLex lex(list.kind == PdfKind::Array ? list : PdfVal());
    for (int i = 0; i < count; i++) {
        const PdfVal v = file.resolve(lex.next());
        if (v.kind != PdfKind::Number)
            return i;
        to[i] = v.number;
    }
    return count;
}

static const PageFont::Range* in_range(const std::vector<PageFont::Range>& list, uint32_t code)
{
    auto i = std::upper_bound(list.begin(), list.end(), code, [](uint32_t c, const PageFont::Range& r) { return c < r.first; });
    for (int k = 0; i != list.begin() && k < 4; k++) // they can overlap
        if ((--i)->last >= code)
            return &*i;
    return nullptr;
}

struct Painter {
    PdfFile& file;
    PageFonts& fonts;
    const std::function<bool()>& stop;
    PageView& page;

    struct State {
        Matrix m;
        const PageFont* font = nullptr;
        double size = 0, spacing = 0, word_spacing = 0, stretch = 1, leading = 0, rise = 0;
        int mode = 0;
        bool white = false, white_line = false; // what is painted cannot be seen on the paper
        float x0 = -1e9f, y0 = -1e9f, x1 = 1e9f, y1 = 1e9f; // what is out of here is not painted
    } s;
    Matrix tm, line;

    PdfWord word = PdfWord(); // the open one
    bool open = false, space = false;
    struct Tag { bool text; bool used; std::string letters; };
    std::vector<Tag> tags;
    struct Point { float x, y; bool start, curve; };
    std::vector<Point> path;
    bool clip = false; // the path that comes to its end is also the limit for what is next
    uint64_t steps = 0, work = 0;
    bool stopped = false;

    Painter(PdfFile& f, PageFonts& fo, const std::function<bool()>& st, PageView& p) : file(f), fonts(fo), stop(st), page(p), work(f.work) {}

    bool over()
    {
        if (!(++steps & 1023) && stop && stop())
            stopped = true;
        page.cut = page.cut || steps > kMostSteps || file.work - work > kMostWork || page.words.size() > kMostWords;
        return stopped || page.cut;
    }

    // ---- Text ----

    void close_word()
    {
        if (open) {
            word.count = (uint32_t)page.text.size() - word.text;
            const bool outside = !word.turn && (word.x1 < 0 || word.x0 > page.width || word.y < 0 || word.y - word.size > page.height);
            if (outside)
                page.text.resize(word.text);
            else if (word.count)
                page.words.push_back(word);
            space = space && (outside || !word.count);
        }
        open = false;
    }

    void letter(uint32_t u)
    {
        std::string& t = page.text;
        page.letters++;
        if (!u) {
            page.unknown++;
            t += "\xEF\xBF\xBD";
        } else if (u & kInPool) {
            t += s.font->pool.c_str() + (u & ~kInPool);
        } else if (u >= 0xFB00 && u <= 0xFB04) {
            static const char kJoined[5][4] = {"ff", "fi", "fl", "ffi", "ffl"};
            t += kJoined[u - 0xFB00];
        } else if (u == 0xAD) {
            t += '-';
        } else if (u >= 32 && u != 127) {
            append_utf8(t, u);
        }
    }

    void show(const std::string& codes)
    {
        const PageFont* f = s.font;
        if (!f || s.size == 0)
            return;
        const Matrix t = tm * s.m;
        const double wide = std::hypot(t.a, t.b), size = std::abs(s.size) * std::hypot(t.c, t.d);
        double dx = t.a, dy = t.b;
        if (!(wide > 1e-9) || !(size > 0.01) || !(size < 1e5)) {
            return;
        }
        const double side = s.size * s.stretch < 0 ? -1 : 1;
        dx *= side / wide;
        dy *= side / wide;
        int turn = 4;
        if (std::abs(dx) > 0.99 || std::abs(dy) > 0.99) {
            turn = std::abs(dx) > 0.99 ? (dx > 0 ? 0 : 2) : dy > 0 ? 1 : 3;
            dx = turn == 0 ? 1 : turn == 2 ? -1 : 0;
            dy = turn == 1 ? 1 : turn == 3 ? -1 : 0;
        }
        const double px = t.x(0, s.rise), py = t.y(0, s.rise);
        const double x = px * dx + py * dy, y = py * dx - px * dy;
        const double k = wide * std::abs(s.stretch), em = std::abs(s.size) * k; // from the space of the text to the one of the page
        const uint8_t style = (uint8_t)(f->style | (s.mode == 2 ? kBold : 0));
        if (!std::isfinite(x) || !std::isfinite(y) || std::abs(x) > 1e6 || std::abs(y) > 1e6)
            return;
        // Space between all the letters is only a style, but in short pieces some programs use it as a space.
        const double loose = codes.size() > (f->wide ? 8 : 4) ? std::max(0.0, s.spacing) * k : 0;
        double at = 0;
        const uint8_t *p = (const uint8_t*)codes.data(), *end = p + codes.size();
        while (p < end) {
            uint32_t code = *p++, u = 0;
            double w;
            const bool one = !f->wide || f->one_byte[code] || (f->code_page && f->code_page != 1200 && (code < 0x81 || (f->code_page == 932 && code >= 0xA0 && code < 0xE0)));
            if (!f->wide) {
                u = f->letter[code];
                w = f->width[code];
            } else {
                const char* from = (const char*)p - 1;
                if (!one)
                    code = code << 8 | (p < end ? *p++ : 0);
                uint32_t glyph = code;
                if (const PageFont::Range* r = in_range(f->glyphs, code))
                    glyph = r->value + (code - r->first);
                const PageFont::Range* r = in_range(f->widths, glyph);
                float width = f->missing;
                if (r)
                    memcpy(&width, &r->value, 4);
                else if (f->code_page && one)
                    width /= 2;
                w = width;
                if ((r = in_range(f->unicode, code)))
                    u = r->value & kInPool ? r->value : r->value ? r->value + (code - r->first) : 0;
                else if (f->code_page == 1200)
                    u = code;
                else if (f->code_page && file.help->decode) {
                    const std::string letters = file.help->decode(f->code_page, from, (size_t)((const char*)p - from));
                    const char* q = letters.data();
                    u = letters.empty() ? 0 : next_utf8(q, q + letters.size());
                }
            }
            const double advance = w * f->scale * em, from = x + at;
            at += advance + (s.spacing + (one && code == 32 ? s.word_spacing : 0)) * k * side;
            Tag* tag = nullptr;
            for (Tag& i : tags)
                if (i.text)
                    tag = &i;
            if (u == ' ' || u == 0xA0 || u == '\t' || u == '\r' || u == '\n' || (u >= 0x2000 && u <= 0x200B) || (u == 0x3000)) {
                close_word();
                space = true;
                continue;
            }
            if (over())
                return;
            const double gap = from - word.x1 - loose;
            const bool near_ = open && word.turn == turn && word.style == style && std::abs(word.size - size) < 0.02 * size && std::abs(word.y - y) < 0.05 * size && gap > -0.35 * size;
            if (!near_ || gap > kGap * size) {
                close_word();
                word = {(float)from, (float)from, (float)y, (float)size, (uint32_t)page.text.size(), 0, 0, style, (uint8_t)turn, space || (near_ && gap > kGap * size)};
                open = true;
            }
            if (!tag) {
                letter(u);
            } else if (!tag->used) { // the file says what all of this reads as
                page.letters++;
                page.text += tag->letters;
                tag->used = true;
            }
            word.x1 = (float)std::max<double>(word.x1, from + advance);
        }
        tm = Matrix(1, 0, 0, 1, at / wide * side, 0) * tm;
    }

    void next_line(double x, double y)
    {
        line = Matrix(1, 0, 0, 1, x, y) * line;
        tm = line;
    }

    // ---- Lines ----

    void add(double x, double y, bool start, bool curve = false)
    {
        if (path.size() < 200000)
            path.push_back({(float)s.m.x(x, y), (float)s.m.y(x, y), start, curve});
    }

    void rule(float from, float to, float at, bool vertical, bool edge)
    {
        if (page.rules.size() < kMostRules && std::isfinite(from) && std::isfinite(to) && std::isfinite(at))
            page.rules.push_back({std::min(from, to), std::max(from, to), at, vertical, edge});
    }

    void paint(bool stroke, bool fill)
    {
        stroke = stroke && !s.white_line;
        for (size_t i = 0, n; i < path.size() && (stroke || fill); i = n) {
            float x0 = path[i].x, x1 = x0, y0 = path[i].y, y1 = y0;
            bool curve = false;
            for (n = i; n < path.size() && (n == i || !path[n].start); n++) {
                x0 = std::min(x0, path[n].x), x1 = std::max(x1, path[n].x);
                y0 = std::min(y0, path[n].y), y1 = std::max(y1, path[n].y);
                curve = curve || path[n].curve;
            }
            const float w = x1 - x0, h = y1 - y0;
            if (w > 1.5f && w < 8 && std::abs(w - h) < 1 && n - i >= 4) {
                if (page.dots.size() < 4000)
                    page.dots.push_back({x0, x1, (y0 + y1) / 2});
                continue;
            }
            bool box = !curve && n - i >= 4;
            for (size_t k = i; k < n && box; k++)
                box = std::min(path[k].x - x0, x1 - path[k].x) < 0.3f && std::min(path[k].y - y0, y1 - path[k].y) < 0.3f;
            if (fill && box) {
                if (y1 - y0 <= 3 && x1 - x0 > y1 - y0) {
                    if (!s.white)
                        rule(x0, x1, (y0 + y1) / 2, false, false);
                } else if (x1 - x0 <= 3) {
                    if (!s.white)
                        rule(y0, y1, (x0 + x1) / 2, true, false);
                } else if (!s.white && !stroke) {
                    rule(x0, x1, y0, false, true), rule(x0, x1, y1, false, true);
                    rule(y0, y1, x0, true, true), rule(y0, y1, x1, true, true);
                }
            }
            for (size_t k = i + 1; stroke && !curve && k < n; k++) {
                const Point &a = path[k - 1], &b = path[k];
                if (std::abs(a.y - b.y) < 0.5f && std::abs(a.x - b.x) >= 0.5f)
                    rule(a.x, b.x, (a.y + b.y) / 2, false, false);
                else if (std::abs(a.x - b.x) < 0.5f && std::abs(a.y - b.y) >= 0.5f)
                    rule(a.y, b.y, (a.x + b.x) / 2, true, false);
                else if (a.x != b.x || a.y != b.y)
                    page.drawn++;
            }
            page.drawn += curve || (fill && !box);
        }
        end_path();
    }

    void end_path()
    {
        if (clip && !path.empty() && std::none_of(path.begin(), path.end(), [](const Point& p) { return p.curve; })) {
            float x0 = path[0].x, x1 = x0, y0 = path[0].y, y1 = y0;
            for (const Point& p : path) {
                x0 = std::min(x0, p.x), x1 = std::max(x1, p.x);
                y0 = std::min(y0, p.y), y1 = std::max(y1, p.y);
            }
            s.x0 = std::max(s.x0, x0), s.x1 = std::min(s.x1, x1);
            s.y0 = std::max(s.y0, y0), s.y1 = std::min(s.y1, y1);
        }
        clip = false;
        path.clear();
    }

    // ---- Content ----

    static constexpr uint32_t op(const char* t, size_t n = 3) // the name of an operator as a number
    {
        uint32_t v = 0;
        for (size_t i = 0; i < n && t[i]; i++)
            v = v << 8 | (uint8_t)t[i];
        return v;
    }

    void draw(const PdfVal& what, const PdfVal& resources, int depth)
    {
        const PdfVal kind = file.get(what, "Subtype");
        if (kind.is("Form") && depth < 12) {
            const State before = s;
            const Matrix t = tm, l = line;
            double m[6];
            if (four(file, file.get(what, "Matrix"), m, 6) == 6)
                s.m = Matrix(m[0], m[1], m[2], m[3], m[4], m[5]) * s.m;
            std::string content;
            const PdfVal own = file.get(what, "Resources");
            if (file.stream(what, &content, kMostContent)) {
                steps += content.size() / 16;
                run(content, own ? own : resources, depth + 1);
            }
            s = before;
            tm = t;
            line = l;
        }
    }

    void run(const std::string& content, const PdfVal& resources, int depth)
    {
        std::vector<State> saved;
        const size_t first_tag = tags.size();
        PdfVal v[32];
        int n = 0;
        const auto num = [&](int i) { return i < n && v[i].kind == PdfKind::Number ? v[i].number : 0.0; };
        // All the numbers are the same: white is 1 for light, and 0 for ink.
        const auto all = [&] {
            const int c = n && v[n - 1].kind == PdfKind::Name ? 0 : n;
            for (int i = 0; i < c; i++)
                if (num(i) != (c == 4 ? 0 : 1))
                    return false;
            return c > 0;
        };
        PdfLex lex(content.data(), content.data() + content.size(), 0, false);
        for (PdfVal t = lex.next(); t.kind != PdfKind::None; t = lex.next()) {
            if (t.kind != PdfKind::Word) {
                if (n == 32) {
                    std::move(v + 1, v + 32, v);
                    n--;
                }
                v[n++] = t;
                continue;
            }
            if (over())
                return;
            switch (t.n > 3 ? 0 : op(t.p, t.n)) {
            case 'q':
                if (saved.size() < 512)
                    saved.push_back(s);
                break;
            case 'Q':
                if (!saved.empty()) {
                    s = saved.back();
                    saved.pop_back();
                }
                break;
            case op("cm"): s.m = Matrix(num(0), num(1), num(2), num(3), num(4), num(5)) * s.m; break;
            case op("BT"): tm = line = Matrix(); break;
            case op("Tf"):
                if (n >= 2) {
                    const PdfVal list = file.get(resources, "Font"), ref = file.raw(list, v[n - 2].name().c_str());
                    s.font = ref ? fonts.get(ref) : nullptr;
                    s.size = num(n - 1);
                }
                break;
            case op("Tc"): s.spacing = num(0); break;
            case op("Tw"): s.word_spacing = num(0); break;
            case op("Tz"): s.stretch = num(0) / 100; break;
            case op("TL"): s.leading = num(0); break;
            case op("Ts"): s.rise = num(0); break;
            case op("Tr"): s.mode = (int)std::max(0.0, std::min(num(0), 7.0)); break;
            case op("Td"): next_line(num(0), num(1)); break;
            case op("TD"): s.leading = -num(1); next_line(num(0), num(1)); break;
            case op("Tm"): tm = line = Matrix(num(0), num(1), num(2), num(3), num(4), num(5)); break;
            case op("T*"): next_line(0, -s.leading); break;
            case '"':
                s.word_spacing = num(0);
                s.spacing = num(1);
                // fall through
            case '\'':
                next_line(0, -s.leading);
                // fall through
            case op("Tj"):
                if (n)
                    show(file.bytes(v[n - 1]));
                break;
            case op("TJ"): {
                PdfLex pieces(n ? v[n - 1] : PdfVal());
                pieces.refs = false;
                for (PdfVal i = pieces.next(); i.kind != PdfKind::None && !stopped; i = pieces.next()) {
                    if (i.kind == PdfKind::String)
                        show(file.bytes(i));
                    else if (i.kind == PdfKind::Number)
                        tm = Matrix(1, 0, 0, 1, -i.number / 1000 * s.size * s.stretch, 0) * tm;
                }
                break;
            }
            case op("BDC"):
            case op("BMC"): {
                Tag tag = {false, false, ""};
                if (n >= 2) {
                    PdfVal about = v[n - 1];
                    if (about.kind == PdfKind::Name)
                        about = file.get(file.get(resources, "Properties"), about.name().c_str());
                    const PdfVal text = file.get(about, "ActualText");
                    if (text.kind == PdfKind::String) {
                        tag.text = true;
                        tag.letters = file.text(text);
                        std::replace(tag.letters.begin(), tag.letters.end(), '\r', ' ');
                        std::replace(tag.letters.begin(), tag.letters.end(), '\n', ' ');
                    }
                }
                if (tags.size() < 64)
                    tags.push_back(std::move(tag));
                break;
            }
            case op("EMC"):
                if (tags.size() > first_tag)
                    tags.pop_back();
                break;
            case op("Do"): {
                const PdfVal ref = n ? file.raw(file.get(resources, "XObject"), v[n - 1].name().c_str()) : PdfVal(), what = file.resolve(ref);
                if (file.get(what, "Subtype").is("Image")) {
                    const Matrix& m = s.m;
                    const double x[] = {m.x(0, 0), m.x(1, 0), m.x(0, 1), m.x(1, 1)}, y[] = {m.y(0, 0), m.y(1, 0), m.y(0, 1), m.y(1, 1)};
                    const PdfPicture seen = {(uint32_t)ref.number, std::max(s.x0, (float)*std::min_element(x, x + 4)), std::max(s.y0, (float)*std::min_element(y, y + 4)), std::min(s.x1, (float)*std::max_element(x, x + 4)), std::min(s.y1, (float)*std::max_element(y, y + 4))};
                    if (ref.kind == PdfKind::Ref && page.pictures.size() < kMostPictures && seen.x0 < seen.x1 && seen.y0 < seen.y1)
                        page.pictures.push_back(seen);
                } else {
                    draw(what, resources, depth);
                }
                break;
            }
            case op("BI"): // a small image inside of the content
                while (true) {
                    t = lex.next();
                    if (t.kind == PdfKind::None || t.is("ID"))
                        break;
                }
                for (const char* p = lex.p; ; p++) {
                    p = p < lex.end ? (const char*)memchr(p, 'E', (size_t)(lex.end - p)) : nullptr;
                    if (!p || p + 2 >= lex.end) {
                        lex.p = lex.end;
                        break;
                    }
                    if (p[1] == 'I' && strchr(" \n\r\t", p[-1]) && strchr(" \n\r\t", p[2])) {
                        bool text = true;
                        for (const char* q = p + 2; q < lex.end && q < p + 12; q++)
                            text = text && (*q >= 32 || strchr("\n\r\t", *q));
                        if (text) {
                            lex.p = p + 2;
                            break;
                        }
                    }
                }
                break;
            case 'm': add(num(0), num(1), true); break;
            case 'l': add(num(0), num(1), path.empty()); break;
            case 'c': add(num(4), num(5), path.empty(), true); break;
            case 'v':
            case 'y': add(num(2), num(3), path.empty(), true); break;
            case 'h':
                for (size_t i = path.size(); i--;)
                    if (path[i].start) {
                        Point first = path[i];
                        first.start = false;
                        path.push_back(first);
                        break;
                    }
                break;
            case op("re"): {
                const double x = num(0), y = num(1), w = num(2), h = num(3);
                add(x, y, true), add(x + w, y, false), add(x + w, y + h, false), add(x, y + h, false), add(x, y, false);
                break;
            }
            case 'S':
            case 's': paint(true, false); break;
            case 'f':
            case 'F':
            case op("f*"): paint(false, true); break;
            case 'B':
            case op("B*"):
            case 'b':
            case op("b*"): paint(true, true); break;
            case 'W':
            case op("W*"): clip = true; break;
            case 'n': end_path(); break;
            case 'g':
            case op("rg"):
            case 'k':
            case op("sc"):
            case op("scn"): s.white = all(); break;
            case 'G':
            case op("RG"):
            case 'K':
            case op("SC"):
            case op("SCN"): s.white_line = all(); break;
            case op("cs"): s.white = false; break;
            case op("CS"): s.white_line = false; break;
            default: break;
            }
            n = 0;
        }
        close_word();
        tags.resize(std::min(tags.size(), first_tag));
    }
};

} // namespace

bool read_pdf_page(PdfFile& file, PageFonts& fonts, uint32_t object, const std::function<bool()>& stop, PageView* out)
{
    const PdfVal page = file.object(object);
    const auto inherited = [&](const char* key) {
        PdfVal node = page, v;
        for (int i = 0; i < 64 && node && !(v = file.get(node, key)); i++)
            node = file.get(node, "Parent");
        return v;
    };
    double box[4] = {0, 0, 612, 792}, crop[4];
    four(file, inherited("MediaBox"), box);
    if (four(file, inherited("CropBox"), crop) == 4 && crop[0] != crop[2] && crop[1] != crop[3])
        std::copy(crop, crop + 4, box);
    for (double& i : box)
        i = std::max(-1e5, std::min(i, 1e5));
    if (box[0] > box[2])
        std::swap(box[0], box[2]);
    if (box[1] > box[3])
        std::swap(box[1], box[3]);
    const int turn = (((int)std::max(-1e6, std::min(inherited("Rotate").number, 1e6)) / 90) % 4 + 4) % 4;
    Painter p(file, fonts, stop, *out);
    p.s.m = turn == 0 ? Matrix(1, 0, 0, -1, -box[0], box[3]) : turn == 1 ? Matrix(0, 1, 1, 0, -box[1], -box[0]) : turn == 2 ? Matrix(-1, 0, 0, 1, box[2], -box[1]) : Matrix(0, -1, -1, 0, box[3], box[2]);
    out->width = (float)(turn & 1 ? box[3] - box[1] : box[2] - box[0]);
    out->height = (float)(turn & 1 ? box[2] - box[0] : box[3] - box[1]);
    const Painter::State start = p.s;

    const PdfVal contents = file.get(page, "Contents"), resources = inherited("Resources");
    std::string content;
    if (contents.kind == PdfKind::Array) { // pieces of only one
        PdfLex lex(contents);
        std::string piece;
        for (PdfVal v = lex.next(); v.kind != PdfKind::None && content.size() < kMostContent; v = lex.next())
            if (file.stream(file.resolve(v), &piece, kMostContent))
                content += piece + "\n";
    } else {
        file.stream(contents, &content, kMostContent);
    }
    out->cut = content.size() >= kMostContent;
    p.run(content, resources, 0);
    std::string().swap(content);

    // Forms that were filled in, notes and links.
    PdfLex notes(file.get(page, "Annots"));
    for (PdfVal v = notes.next(); v.kind != PdfKind::None && !p.over(); v = notes.next()) {
        const PdfVal a = file.resolve(v), kind = file.get(a, "Subtype");
        double r[4];
        if (pdf_int(file.number(a, "F")) & (2 | 32) || four(file, file.get(a, "Rect"), r) != 4)
            continue;
        if (kind.is("Link")) {
            const std::string url = file.bytes(file.get(file.get(a, "A"), "URI"));
            if (url.empty() || out->links.size() >= kMostLinks)
                continue;
            out->links.push_back(url);
            float x[] = {(float)start.m.x(r[0], r[1]), (float)start.m.x(r[2], r[3])}, y[] = {(float)start.m.y(r[0], r[1]), (float)start.m.y(r[2], r[3])};
            std::sort(x, x + 2), std::sort(y, y + 2);
            p.steps += out->words.size() / 16;
            for (size_t i = 0; i < out->words.size(); i++) {
                PdfWord& w = out->words[i];
                const float at = (w.x0 + w.x1) / 2, up = w.y - w.size / 3;
                if (w.turn || at < x[0] || at > x[1] || up < y[0] || up > y[1])
                    continue;
                w.link = (uint16_t)out->links.size();
                // The comma that comes after the link is not a part of it.
                if (w.count > 1 && strchr(".,;:!?)", out->text[w.text + w.count - 1]) && x[1] < w.x1 - 0.1f * w.size && x[1] > w.x0) {
                    PdfWord rest = w;
                    w.x1 = rest.x0 = x[1];
                    rest.text += --w.count;
                    rest.count = 1;
                    rest.link = 0;
                    rest.space = false;
                    out->words.insert(out->words.begin() + (ptrdiff_t)++i, rest);
                }
            }
        } else if (!kind.is("Popup")) {
            PdfVal look = file.get(file.get(a, "AP"), "N");
            const PdfVal state = file.get(a, "AS");
            if (state.kind == PdfKind::Name && !file.get(look, "BBox"))
                look = file.get(look, state.name().c_str());
            double b[4], m[6];
            if (four(file, file.get(look, "BBox"), b) != 4)
                continue;
            Matrix own;
            if (four(file, file.get(look, "Matrix"), m, 6) == 6)
                own = Matrix(m[0], m[1], m[2], m[3], m[4], m[5]);
            const double x[] = {own.x(b[0], b[1]), own.x(b[2], b[1]), own.x(b[0], b[3]), own.x(b[2], b[3])}, y[] = {own.y(b[0], b[1]), own.y(b[2], b[1]), own.y(b[0], b[3]), own.y(b[2], b[3])};
            const double x0 = *std::min_element(x, x + 4), x1 = *std::max_element(x, x + 4), y0 = *std::min_element(y, y + 4), y1 = *std::max_element(y, y + 4);
            const double sx = x1 > x0 ? (std::abs(r[2] - r[0])) / (x1 - x0) : 1, sy = y1 > y0 ? (std::abs(r[3] - r[1])) / (y1 - y0) : 1;
            p.s = start;
            p.s.m = Matrix(sx, 0, 0, sy, std::min(r[0], r[2]) - x0 * sx, std::min(r[1], r[3]) - y0 * sy) * start.m;
            p.draw(look, resources, 0);
        }
    }
    file.trim();
    fonts.trim();
    return !p.stopped;
}
