#include "svg_prepare.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>

#include "pdf_writer.h"
#include "text.h"
#include "xml.h"

using Attributes = std::vector<std::pair<std::string, std::string>>;

static bool space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f'; }

static std::string trim(const std::string& s)
{
    size_t a = 0, b = s.size();
    while (a < b && space(s[a]))
        a++;
    while (b > a && space(s[b - 1]))
        b--;
    return s.substr(a, b - a);
}

static const std::string* find(const Attributes& list, const char* name)
{
    for (const auto& a : list)
        if (a.first == name)
            return &a.second;
    return nullptr;
}

// Pixels. whole is what "%" is relative to, and em what "em" is.
static double length(const std::string* s, double otherwise, double whole, double em = 16)
{
    if (!s)
        return otherwise;
    char* end = nullptr;
    const double v = strtod(s->c_str(), &end);
    if (end == s->c_str())
        return otherwise;
    static const struct { const char* unit; double k; } units[] = {{"px", 1}, {"pt", 96.0 / 72}, {"pc", 16}, {"mm", 96 / 25.4}, {"cm", 96 / 2.54}, {"in", 96}};
    for (const auto& u : units)
        if (!strncmp(end, u.unit, 2))
            return v * u.k;
    if (!strncmp(end, "rem", 3))
        return v * 16;
    if (!strncmp(end, "em", 2))
        return v * em;
    if (!strncmp(end, "ex", 2))
        return v * em / 2;
    return *end == '%' ? v * whole / 100 : v;
}

// ---- Style sheet ----

namespace {

struct Rule {
    std::string tag, id;
    std::vector<std::string> classes;
    std::shared_ptr<const std::string> properties; // the same for every selector of a list
    int weight = 0;
};

static const size_t kMostStyle = 1 << 20; // of one element

struct Styles {
    std::vector<Rule> rules;
    bool ignored = false; // some selector is too complex

    void add(const std::string& css);
    std::string match(const std::string& tag, const Attributes& a) const;
};

void Styles::add(const std::string& source)
{
    std::string css;
    for (size_t i = 0; i < source.size();) {
        if (!source.compare(i, 2, "/*")) {
            const size_t e = source.find("*/", i + 2);
            i = e == std::string::npos ? source.size() : e + 2;
        } else {
            css += source[i++];
        }
    }
    size_t at = 0;
    while (at < css.size() && rules.size() < 5000) {
        const size_t open = css.find('{', at);
        if (open == std::string::npos)
            break;
        std::string selectors = trim(css.substr(at, open - at));
        // "@import ...;" and the like end without a block.
        const size_t semi = selectors.rfind(';');
        if (semi != std::string::npos)
            selectors = trim(selectors.substr(semi + 1));
        size_t close = open + 1;
        for (int level = 1; close < css.size(); close++) {
            level += css[close] == '{' ? 1 : css[close] == '}' ? -1 : 0;
            if (!level)
                break;
        }
        const auto body = std::make_shared<const std::string>(trim(css.substr(open + 1, close - open - 1)));
        at = close + 1;
        if (selectors.empty() || selectors[0] == '@') {
            ignored = ignored || selectors.compare(0, 10, "@font-face");
            continue;
        }
        for (size_t s = 0; s <= selectors.size() && rules.size() < 5000;) {
            const size_t comma = std::min(selectors.find(',', s), selectors.size());
            const std::string sel = trim(selectors.substr(s, comma - s));
            s = comma + 1;
            Rule r;
            r.properties = body;
            bool simple = !sel.empty();
            for (size_t i = 0; i < sel.size() && simple;) {
                const char kind = sel[i] == '.' || sel[i] == '#' ? sel[i++] : 0;
                const size_t from = i;
                while (i < sel.size() && (isalnum((unsigned char)sel[i]) || sel[i] == '-' || sel[i] == '_' || (sel[i] & 0x80) || (sel[i] == '*' && !kind)))
                    i++;
                if (i == from)
                    simple = false;
                const std::string word = sel.substr(from, i - from);
                if (kind == '.') {
                    r.classes.push_back(word);
                    r.weight += 10;
                } else if (kind == '#') {
                    r.id = word;
                    r.weight += 100;
                } else if (word != "*") {
                    r.tag = word;
                    r.weight++;
                }
            }
            if (simple)
                rules.push_back(std::move(r));
            else
                ignored = true;
        }
    }
    std::stable_sort(rules.begin(), rules.end(), [](const Rule& a, const Rule& b) { return a.weight < b.weight; });
}

std::string Styles::match(const std::string& tag, const Attributes& a) const
{
    if (rules.empty())
        return "";
    const std::string *id = find(a, "id"), *list = find(a, "class");
    const std::string classes = list ? " " + *list + " " : "";
    std::string out;
    for (const Rule& r : rules) {
        if ((!r.tag.empty() && r.tag != tag) || (!r.id.empty() && (!id || *id != r.id)))
            continue;
        bool all = true;
        for (const std::string& c : r.classes) {
            size_t p = classes.find(c);
            while (p != std::string::npos && !(space(classes[p - 1]) && space(classes[p + c.size()])))
                p = classes.find(c, p + 1);
            all = all && p != std::string::npos;
        }
        if (all && out.size() <= kMostStyle)
            (out += *r.properties) += ';';
    }
    return out;
}

// How much there is to draw once each <use> puts its copy. Ten that use ten that use ten... take
// a file of 1 KB to billions of elements.
class Copies {
public:
    void open(const std::string* id)
    {
        open_.push_back(id ? named(*id) : open_.empty() ? named("") : open_.back());
        if (open_.size() > 1 && open_.back() != open_[open_.size() - 2])
            parts_[open_[open_.size() - 2]].links.push_back(open_.back());
        parts_[open_.back()].own++;
        written_++;
    }
    void close() { open_.pop_back(); }
    void use(const std::string& id)
    {
        const size_t target = named(id); // first, because it can move the parts
        parts_[open_.back()].links.push_back(target);
    }
    double all() { return parts_.empty() ? 0 : count(0, 0) - written_; }

private:
    struct Part {
        double own = 0, total = -1;
        std::vector<size_t> links;
        bool busy = false;
    };
    size_t named(const std::string& id)
    {
        const auto at = names_.emplace(id, parts_.size());
        if (at.second)
            parts_.emplace_back();
        return at.first->second;
    }
    double count(size_t i, int level)
    {
        Part& p = parts_[i];
        if (p.total >= 0)
            return p.total;
        if (p.busy || level > 500) // a circle draws nothing; a chain this long is not a drawing
            return p.busy ? 0 : 1e30;
        p.busy = true;
        double n = p.own;
        for (const size_t k : p.links)
            n += count(k, level + 1);
        p.busy = false;
        return p.total = n;
    }
    std::map<std::string, size_t> names_;
    std::vector<Part> parts_;
    std::vector<size_t> open_;
    double written_ = 0;
};

// What a text inherits from the elements around it.
struct Inherited {
    SvgFont font;
    std::string anchor = "start";
    bool keep_spaces = false;
};

struct Piece { // of a text
    std::string text;
    SvgFont font;
    std::string groups; // with the colors of each tspan around it
    int levels = 0;     // how many
    bool keep_spaces = false;
    bool has_x = false, has_y = false;
    double x = 0, y = 0, dx = 0, dy = 0;
    std::string anchor;
};

} // namespace

// "url(#name)" gives "name".
static std::string url_target(const std::string& value)
{
    const size_t a = value.find("url(#"), b = value.find(')', a);
    return a == std::string::npos || b == std::string::npos ? "" : value.substr(a + 5, b - a - 5);
}

// lost becomes true with what Direct2D does not draw. clip gets the name of the clip path.
static void inherit(Inherited& i, const Attributes& a, const std::string& style, bool* lost, std::string* clip)
{
    auto set = [&](std::string name, const std::string& raw) {
        const std::string value = trim(raw.substr(0, raw.find("!important")));
        if (value.empty() || value == "inherit")
            return;
        if (name == "font-family")
            i.font.family = value;
        else if (name == "font-size")
            i.font.size = length(&value, i.font.size, i.font.size, i.font.size);
        else if (name == "font-weight")
            i.font.weight = value == "bold" ? 700 : value == "bolder" ? std::min(900, i.font.weight + 300) : value == "lighter" ? 300 : value == "normal" ? 400 : std::max(1, std::min(999, atoi(value.c_str())));
        else if (name == "font-style")
            i.font.italic = value != "normal";
        else if (name == "text-anchor")
            i.anchor = value;
        else if (name == "xml:space")
            i.keep_spaces = value == "preserve";
        else if (name == "white-space")
            i.keep_spaces = value.compare(0, 3, "pre") == 0;
        else if (name == "clip-path")
            *clip = url_target(value);
        else if (value != "none" && value != "normal" && value != "0")
            for (const char* n : {"filter", "mask", "marker", "marker-start", "marker-mid", "marker-end", "text-decoration", "letter-spacing", "word-spacing", "mix-blend-mode"})
                *lost = *lost || name == n;
    };
    for (const auto& p : a)
        set(p.first, p.second);
    for (size_t at = 0; at < style.size();) {
        const size_t semi = std::min(style.find(';', at), style.size()), colon = style.find(':', at);
        if (colon < semi)
            set(trim(style.substr(at, colon - at)), style.substr(colon + 1, semi - colon - 1));
        at = semi + 1;
    }
}

static void put(std::string& out, const std::string& name, const std::string& value)
{
    out += ' ';
    out += name;
    out += "=\"";
    append_xml(out, value, true);
    out += '"';
}

// ---- Rewrite ----

SvgPrepared prepare_svg(const std::string& svg, const SvgOutline& outline, const std::function<bool()>& cancelled)
{
    // Direct2D needs some seconds for this many, and cannot be stopped.
    static const double kMostCopies = 200000;
    static const size_t kMostText = 256u << 20;
    SvgPrepared result, too_complex;
    too_complex.too_complex = true;
    Copies copies;
    Styles styles;
    for (XmlReader x(svg);;) {
        const XmlReader::Token t = x.next();
        if (t == XmlReader::End)
            break;
        if (t == XmlReader::Open && x.is("style"))
            styles.add(x.inner_text());
    }

    XmlReader x(svg);
    std::string& out = result.xml;
    std::vector<Inherited> stack(1);
    std::vector<std::string> open; // names of what was written
    std::vector<Piece> pieces;
    int text_depth = 0;
    bool lost = styles.ignored, curved = false;
    std::vector<Piece> parents;
    out.reserve(svg.size() + svg.size() / 4);

    auto finish_text = [&] {
        // The space between two pieces counts once, and the ones at the ends do not count.
        bool after_space = true;
        Piece* last = nullptr;
        for (Piece& p : pieces) {
            if (p.has_x)
                after_space = true;
            std::string clean;
            for (const char c : p.text) {
                const bool s = space(c);
                if (p.keep_spaces)
                    clean += s ? ' ' : c;
                else if (!s || !after_space)
                    clean += s ? ' ' : c;
                after_space = s && !p.keep_spaces;
            }
            p.text = clean;
            if (!clean.empty())
                last = &p;
        }
        if (last && !last->keep_spaces && last->text.back() == ' ')
            last->text.pop_back();

        double x0 = 0, y0 = 0;
        for (size_t a = 0; a < pieces.size();) {
            size_t b = a + 1;
            while (b < pieces.size() && !pieces[b].has_x)
                b++;
            std::vector<std::string> paths;
            std::vector<double> widths;
            double total = 0;
            for (size_t i = a; i < b; i++) {
                double w = 0;
                paths.push_back(pieces[i].text.empty() ? "" : outline(pieces[i].text, pieces[i].font, &w));
                widths.push_back(w);
                total += w + pieces[i].dx;
            }
            if (pieces[a].has_x)
                x0 = pieces[a].x;
            const std::string& how = pieces[a].anchor;
            x0 -= how == "middle" ? total / 2 : how == "end" ? total : 0;
            for (size_t i = a; i < b; i++) {
                const Piece& p = pieces[i];
                if (p.has_y)
                    y0 = p.y;
                x0 += p.dx;
                y0 += p.dy;
                if (!paths[i - a].empty()) {
                    out += p.groups + "<path transform=\"translate(" + pdf_number(x0) + " " + pdf_number(y0) + ")\" d=\"" + paths[i - a] + "\"/>";
                    for (int k = 0; k < p.levels; k++)
                        out += "</g>";
                }
                x0 += widths[i - a];
            }
            a = b;
        }
        pieces.clear();
    };

    double view_w = 100, view_h = 100;
    for (;;) {
        const XmlReader::Token t = x.next();
        if (t == XmlReader::End)
            break;
        if (t == XmlReader::Close) {
            if (open.empty())
                continue;
            if (text_depth && x.depth() < text_depth) {
                finish_text();
                text_depth = 0;
                parents.clear();
            } else if (text_depth && parents.size() > 1) {
                parents.pop_back();
            }
            if (!open.back().empty())
                out += "</" + open.back() + ">";
            open.pop_back();
            stack.pop_back();
            copies.close();
            continue;
        }
        if (out.size() > kMostText)
            return too_complex;
        if (cancelled && cancelled())
            return SvgPrepared();
        if (t == XmlReader::Text) {
            if (text_depth) {
                Piece p = parents.back();
                p.text = x.text();
                pieces.push_back(p);
                // The position is only for the first letters.
                for (Piece& q : parents) {
                    q.has_x = q.has_y = false;
                    q.dx = q.dy = 0;
                }
            }
            continue;
        }

        const std::string tag = x.local();
        const Attributes& a = x.attributes();
        if (open.empty() && tag != "svg")
            return SvgPrepared();
        const std::string* inline_style = find(a, "style");
        const std::string sheet = styles.match(tag, a);
        if (sheet.size() > kMostStyle)
            return too_complex;
        const std::string style = sheet + (inline_style ? *inline_style : "");
        Inherited now = stack.back();
        std::string clip;
        inherit(now, a, style, &lost, &clip);
        lost = lost || tag == "pattern";

        if (tag == "style" || tag == "script" || tag == "title" || tag == "desc" || tag == "metadata" || tag == "foreignObject" || !tag.compare(0, 7, "animate") || tag == "textPath" ||
            open.size() > 200) {
            lost = lost || tag == "foreignObject" || open.size() > 200;
            curved = curved || tag == "textPath";
            x.skip();
            continue;
        }

        const bool first = open.empty(), is_text = tag == "text";
        std::string attributes, target;
        if (first)
            attributes = " xmlns=\"http://www.w3.org/2000/svg\" xmlns:xlink=\"http://www.w3.org/1999/xlink\"";
        for (const auto& p : a) {
            const std::string& n = p.first;
            if (n == "style" || n == "class" || !n.compare(0, 5, "xmlns") || (first && (n == "width" || n == "height" || n == "x" || n == "y")))
                continue;
            if ((is_text || text_depth) && (n == "x" || n == "y" || n == "dx" || n == "dy" || n == "rotate" || !n.compare(0, 4, "font") || !n.compare(0, 4, "text")))
                continue;
            if (n == "href" || n == "xlink:href") {
                // Nothing outside the file is opened.
                if (p.second.empty() || (p.second[0] != '#' && p.second.compare(0, 5, "data:"))) {
                    lost = true;
                    continue;
                }
                if (n == "xlink:href" && find(a, "href"))
                    continue;
                if (tag == "use" && p.second[0] == '#')
                    target = p.second.substr(1);
                put(attributes, "xlink:href", p.second);
                continue;
            }
            if (n.find(':') == std::string::npos)
                put(attributes, n, p.second);
        }
        if (!style.empty())
            put(attributes, "style", style);

        if (first) {
            const std::string* box = find(a, "viewBox");
            double v[4] = {0, 0, 0, 0};
            if (box) {
                const char* p = box->c_str();
                for (double& d : v) {
                    while (*p == ',' || space(*p))
                        p++;
                    char* end = nullptr;
                    d = strtod(p, &end);
                    p = end;
                }
            }
            const bool good = v[2] > 0 && v[3] > 0;
            const std::string *sw = find(a, "width"), *sh = find(a, "height");
            // "100%" of nothing says no size.
            const bool has_w = sw && sw->find('%') == std::string::npos, has_h = sh && sh->find('%') == std::string::npos;
            double w = has_w ? length(sw, 0, 0) : 0, h = has_h ? length(sh, 0, 0) : 0;
            if (w <= 0 && h <= 0) {
                w = good ? v[2] : 300;
                h = good ? v[3] : 150;
            } else if (w <= 0) {
                w = good ? h * v[2] / v[3] : h;
            } else if (h <= 0) {
                h = good ? w * v[3] / v[2] : w;
            }
            result.width = w;
            result.height = h;
            if (!good)
                put(attributes, "viewBox", "0 0 " + pdf_number(w) + " " + pdf_number(h));
            view_w = good ? v[2] : w;
            view_h = good ? v[3] : h;
        }

        stack.push_back(now);
        copies.open(find(a, "id"));
        for (const std::string* name : {&target, &clip})
            if (!name->empty())
                copies.use(*name);
        if (is_text || text_depth) {
            Piece p = parents.empty() ? Piece() : parents.back();
            p.font = now.font;
            p.anchor = now.anchor;
            p.keep_spaces = now.keep_spaces;
            if (!is_text) {
                p.groups += "<g" + attributes + ">";
                p.levels++;
            }
            const std::string *px = find(a, "x"), *py = find(a, "y");
            if (px || is_text) {
                p.has_x = true;
                p.x = length(px, 0, view_w, now.font.size);
            }
            if (py || is_text) {
                p.has_y = true;
                p.y = length(py, 0, view_h, now.font.size);
            }
            p.dx += length(find(a, "dx"), 0, view_w, now.font.size);
            p.dy += length(find(a, "dy"), 0, view_h, now.font.size);
            parents.push_back(p);
            if (is_text) {
                text_depth = x.depth();
                out += "<g" + attributes + ">";
                open.push_back("g");
            } else {
                open.push_back("");
            }
            continue;
        }
        out += "<" + tag + attributes + ">";
        open.push_back(tag);
    }
    while (!open.empty()) {
        if (!open.back().empty())
            out += "</" + open.back() + ">";
        open.pop_back();
    }
    if (copies.all() > kMostCopies)
        return too_complex;
    if (lost)
        result.notes.push_back(L"Some advanced effects of the drawing were left out");
    if (curved)
        result.notes.push_back(L"Text that follows a curve was left out");
    return result;
}
