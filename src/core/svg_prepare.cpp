#include "svg_prepare.h"

#include <algorithm>
#include <cmath>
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

// Without the difference between big and small letters. what is in small ones.
static bool has(const std::string& s, const char* what)
{
    const size_t n = strlen(what);
    for (size_t i = 0; i + n <= s.size(); i++) {
        size_t k = 0;
        while (k < n && (s[i + k] >= 'A' && s[i + k] <= 'Z' ? s[i + k] + 32 : s[i + k]) == what[k])
            k++;
        if (k == n)
            return true;
    }
    return false;
}

static const std::string* find(const Attributes& list, const char* name)
{
    for (const auto& a : list)
        if (a.first == name)
            return &a.second;
    return nullptr;
}

// "nan", "inf" and numbers that are too long for a double are not sizes.
static double finite(double v, double otherwise) { return std::isfinite(v) ? v : otherwise; }

// Pixels. whole is what "%" is relative to, and em what "em" is.
static double length(const std::string* s, double otherwise, double whole, double em = 16)
{
    if (!s)
        return otherwise;
    char* end = nullptr;
    const double v = strtod(s->c_str(), &end);
    if (end == s->c_str() || !std::isfinite(v))
        return otherwise;
    static const struct { const char* unit; double k; } units[] = {{"px", 1}, {"pt", 96.0 / 72}, {"pc", 16}, {"mm", 96 / 25.4}, {"cm", 96 / 2.54}, {"in", 96}};
    for (const auto& u : units)
        if (!strncmp(end, u.unit, 2))
            return finite(v * u.k, otherwise);
    if (!strncmp(end, "rem", 3))
        return finite(v * 16, otherwise);
    if (!strncmp(end, "em", 2))
        return finite(v * em, otherwise);
    if (!strncmp(end, "ex", 2))
        return v * em / 2;
    return *end == '%' ? finite(v * whole / 100, otherwise) : v;
}

// ---- Style sheet ----

namespace {

struct Rule {
    std::string tag, id;
    std::vector<std::string> classes;
    std::shared_ptr<const std::string> properties; // the same for every selector of a list
    int weight = 0;
};

static const size_t kMostStyle = 1 << 20;  // of one element
static const size_t kMostRules = 20000;    // the biggest real sheets have some hundreds
static const size_t kMostClasses = 200;    // of one element
static const double kMostSteps = 3e8;      // to match all the rules: some seconds

class Styles {
public:
    bool ignored = false; // some selector is too complex

    void add(const std::string& css, const std::function<bool()>& cancelled);
    void finish();
    std::string match(const std::string& tag, const Attributes& a);
    bool too_slow() const { return steps_ > kMostSteps; }

private:
    std::vector<Rule> rules_;
    std::map<std::string, std::vector<uint32_t>> index_; // the rules that need each "#id", ".class" or "tag"
    std::vector<uint32_t> found_;
    double steps_ = 0;
};

void Styles::add(const std::string& source, const std::function<bool()>& cancelled)
{
    std::string css;
    for (size_t i = 0; i < source.size();) {
        const size_t open = std::min(source.find("/*", i), source.size());
        css.append(source, i, open - i);
        const size_t e = open < source.size() ? source.find("*/", open + 2) : std::string::npos;
        i = e == std::string::npos ? source.size() : e + 2;
    }
    size_t at = 0;
    while (at < css.size() && !cancelled()) {
        const size_t open = css.find('{', at);
        if (open == std::string::npos)
            break;
        if (rules_.size() >= kMostRules) {
            ignored = true;
            break;
        }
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
        for (size_t s = 0; s <= selectors.size() && rules_.size() < kMostRules && !cancelled();) {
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
                if (i == from || r.classes.size() > 30)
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
                rules_.push_back(std::move(r));
            else
                ignored = true;
        }
    }
}

// Once, when all the rules are there.
void Styles::finish()
{
    // The number of a rule starts with its weight, of some hundreds, so that sorting them gives the
    // order in which they apply.
    static_assert(kMostRules < 1 << 16, "it takes 16 bits");
    for (size_t i = 0; i < rules_.size(); i++) {
        const Rule& r = rules_[i];
        index_[!r.id.empty() ? "#" + r.id : !r.classes.empty() ? "." + r.classes[0] : r.tag].push_back((uint32_t)r.weight << 16 | (uint32_t)i);
    }
}

std::string Styles::match(const std::string& tag, const Attributes& a)
{
    std::string out;
    if (rules_.empty())
        return out;
    const std::string *id = find(a, "id"), *list = find(a, "class");
    std::vector<std::string> classes;
    for (size_t at = 0; list && at < list->size() && classes.size() < kMostClasses;) {
        size_t end = at;
        while (end < list->size() && !space((*list)[end]))
            end++;
        if (end > at)
            classes.push_back(list->substr(at, end - at));
        at = end + 1;
    }
    found_.clear();
    const auto look = [&](const std::string& key) {
        const auto at = index_.find(key);
        if (at != index_.end())
            found_.insert(found_.end(), at->second.begin(), at->second.end());
    };
    look("");
    look(tag);
    if (id)
        look("#" + *id);
    for (const std::string& c : classes)
        look("." + c);
    std::sort(found_.begin(), found_.end()); // the last one wins
    found_.erase(std::unique(found_.begin(), found_.end()), found_.end());
    for (const uint32_t i : found_) {
        const Rule& r = rules_[i & 0xFFFF];
        steps_ += 1.0 + r.classes.size() * classes.size();
        if ((!r.tag.empty() && r.tag != tag) || (!r.id.empty() && (!id || *id != r.id)))
            continue;
        bool all = true;
        for (const std::string& c : r.classes)
            all = all && std::find(classes.begin(), classes.end(), c) != classes.end();
        if (all && out.size() <= kMostStyle)
            (out += *r.properties) += ';';
    }
    return out;
}

// How much there is to draw once each <use> puts its copy. Ten that use ten that use ten... take
// a file of 1 KB to billions of elements.
class Copies {
public:
    struct Cost {
        double elements = 0, path = 0, pixels = 0;
        void add(const Cost& c)
        {
            elements += c.elements;
            path += c.path;
            pixels += c.pixels;
        }
    };
    void open(const std::string* id)
    {
        const size_t before = parts_.size();
        open_.push_back(id ? named(*id) : open_.empty() ? named("") : open_.back());
        Part& p = parts_[open_.back()];
        p.twice = p.twice || (id && parts_.size() == before && p.own.elements > 0);
        if (open_.size() > 1 && open_.back() != open_[open_.size() - 2])
            parts_[open_[open_.size() - 2]].links.push_back(open_.back());
        parts_[open_.back()].own.elements++;
        written_++;
    }
    void close() { open_.pop_back(); }
    void add(const Cost& c) { parts_[open_.back()].own.add(c); } // to the last one that is open
    void use(const std::string& id)
    {
        const size_t target = named(id); // first, because it can move the parts
        parts_[open_.back()].links.push_back(target);
        parts_[target].used = true;
    }
    Cost all()
    {
        for (const Part& p : parts_) // Direct2D would take one of the two that have this name
            unsure = unsure || (p.used && (p.twice || odd_));
        return parts_.empty() ? Cost() : count(0, 0);
    }
    double written() const { return written_; }
    bool unsure = false;

private:
    struct Part {
        Cost own, total;
        std::vector<size_t> links;
        bool busy = false, done = false, twice = false, used = false;
    };
    // Only plain names are for sure the same for Direct2D.
    size_t named(const std::string& id)
    {
        for (const char c : id)
            odd_ = odd_ || !(isalnum((unsigned char)c) || c == '-' || c == '_' || c == '.' || c == ':');
        const auto at = names_.emplace(id, parts_.size());
        if (at.second)
            parts_.emplace_back();
        return at.first->second;
    }
    Cost count(size_t i, int level)
    {
        Part& p = parts_[i];
        if (p.done)
            return p.total;
        Cost n;
        if (p.busy || level > 500) { // a circle draws nothing; a chain this long is not a drawing
            unsure = true;
            n.elements = p.busy ? 0 : 1e30;
            return n;
        }
        p.busy = true;
        n = p.own;
        for (const size_t k : p.links)
            n.add(count(k, level + 1));
        p.busy = false;
        p.done = true;
        return p.total = n;
    }
    std::map<std::string, size_t> names_;
    std::vector<Part> parts_;
    std::vector<size_t> open_;
    double written_ = 0;
    bool odd_ = false;
};

// What a text inherits from the elements around it.
struct Inherited {
    SvgFont font;
    std::string anchor = "start";
    bool keep_spaces = false;
};

struct Group { // a tspan with its colors, inside of another
    std::string open;
    std::shared_ptr<const Group> around;
};

struct Piece { // of a text
    std::string text;
    SvgFont font;
    std::shared_ptr<const Group> group;
    bool keep_spaces = false;
    bool has_x = false, has_y = false;
    double x = 0, y = 0, dx = 0, dy = 0;
    std::string anchor;
};

} // namespace

// The names in "url(#name)", also with quotes.
static void url_targets(const std::string& value, std::vector<std::string>* out, bool* unsure)
{
    for (size_t at = 0; has(value.substr(at), "url");) {
        const size_t open = value.find('(', at);
        size_t a = open == std::string::npos ? value.size() : open + 1;
        while (a < value.size() && (space(value[a]) || value[a] == '"' || value[a] == '\''))
            a++;
        size_t b = a;
        while (b < value.size() && !space(value[b]) && value[b] != '"' && value[b] != '\'' && value[b] != ')')
            b++;
        if (a >= value.size() || value[a] != '#') {
            *unsure = true;
            return;
        }
        out->push_back(value.substr(a + 1, b - a - 1));
        at = b;
    }
}

static const size_t kMostFamily = 2000; // letters of a list of fonts; real ones have less than 600

// What an element says about how long it takes to draw.
struct Hints {
    bool lost = false;    // Direct2D does not draw something of it
    bool stroked = false; // it draws lines
    bool unsure = false;
    std::vector<std::string> clips; // names of the clip paths
};

static void inherit(Inherited& i, const Attributes& a, const std::string& style, Hints* h)
{
    auto set = [&](std::string name, const std::string& raw) {
        const std::string value = trim(raw.substr(0, raw.find("!important")));
        if (value.empty() || value == "inherit")
            return;
        if (name == "font-family")
            i.font.family = value.substr(0, kMostFamily);
        else if (name == "font-size")
            i.font.size = length(&value, i.font.size, i.font.size, i.font.size);
        else if (name == "font-weight")
            i.font.weight = value == "bold" ? 700 : value == "bolder" ? std::min(900, i.font.weight + 300) : value == "lighter" ? 300 : value == "normal" ? 400 : std::max(1, std::min(999, atoi(value.c_str())));
        else if (name == "font-style")
            i.font.italic = value != "normal";
        else if (name == "text-anchor")
            i.anchor = value.substr(0, 8);
        else if (name == "xml:space")
            i.keep_spaces = value == "preserve";
        else if (name == "white-space")
            i.keep_spaces = value.compare(0, 3, "pre") == 0;
        for (const char* n : {"filter", "mask", "marker", "marker-start", "marker-mid", "marker-end", "text-decoration", "letter-spacing", "word-spacing", "mix-blend-mode"})
            if (name == n) {
                h->lost = h->lost || (value != "none" && value != "normal" && value != "0");
                return;
            }
        for (const char* n : {"id", "href", "xlink:href", "fill", "stroke"})
            if (name == n) {
                h->stroked = h->stroked || (name == "stroke" && value != "none");
                return;
            }
        // Whatever the name is, because CSS has more than one way to write "clip-path".
        if (value.size() > 10000)
            h->unsure = true;
        else if (has(value, "url"))
            url_targets(value, &h->clips, &h->unsure);
        if (has(name, "stroke") && value != "none") {
            h->stroked = true;
            h->unsure = h->unsure || has(name, "dasharray"); // a dash can be as short as it wants
        }
    };
    for (const auto& p : a)
        if (p.first != "style" && p.first != "d" && p.first != "points" && p.first.compare(0, 5, "xmlns") != 0)
            set(p.first, p.second);
    h->unsure = h->unsure || style.find('\\') != std::string::npos || style.find("/*") != std::string::npos;
    for (size_t at = 0; at < style.size();) {
        const size_t semi = std::min(style.find(';', at), style.size());
        const char* colon = static_cast<const char*>(memchr(style.data() + at, ':', semi - at));
        if (colon) {
            const size_t k = (size_t)(colon - style.data());
            set(trim(style.substr(at, k - at)), style.substr(k + 1, semi - k - 1));
        }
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

// From "data:image/png;base64,iVBO..." to its bytes. Empty when it is written in another way.
static std::string embedded(const std::string& uri)
{
    const size_t comma = uri.find(',');
    std::string out;
    if (comma == std::string::npos || !has(uri.substr(0, comma), ";base64"))
        return out;
    out.reserve((uri.size() - comma) * 3 / 4);
    uint32_t bits = 0, n = 0;
    for (size_t i = comma + 1; i < uri.size() && uri[i] != '='; i++) {
        const char c = uri[i];
        const int v = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1;
        if (v < 0) {
            if (space(c))
                continue;
            break;
        }
        bits = bits << 6 | (uint32_t)v;
        if ((n += 6) >= 8)
            out += (char)(bits >> (n -= 8));
    }
    return out;
}

// Measured with Direct2D in one core, in pictures of 250 to 4000 pixels. An element takes up to
// 6 ns for each pixel of the picture: a circle with gradients and transparency. The worst path of
// 20 KB takes 0.2 s when it is filled, and one of 4 KB when it has a line; it grows with the
// square of the size.
bool SvgPrepared::quick(int width, int height) const
{
    const double pixels = std::max(50000.0, (double)width * height);
    return !unsure && pixels <= 8e6 && elements * pixels <= 1e8 && path <= 4e8 && image_pixels <= 8e6;
}

SvgPrepared prepare_svg(const std::string& svg, const SvgOutline& outline, const std::function<bool()>& stop, const SvgImage& image)
{
    // The biggest real drawings are maps, with some ten thousands of copies of their symbols.
    static const double kMostCopies = 200000;
    static const size_t kMostText = 256u << 20; // a file has up to 100 MB
    static const double kMostImages = 1u << 29; // pixels: 2.4 GB for Direct2D
    static const size_t kMostAttributes = 1000; // of one element. SVG has some 200 names
    static const size_t kLongText = 500;        // bytes of text in one path
    const auto cancelled = [&] { return stop && stop(); };
    SvgPrepared result, none, too_complex;
    too_complex.why = SvgPrepared::TooComplex;
    Copies copies;
    Styles styles;
    for (XmlReader x(svg);;) {
        XmlReader::Token t = x.next();
        if (t == XmlReader::End)
            break;
        if (cancelled())
            return none;
        if (t != XmlReader::Open || !x.is("style"))
            continue;
        std::string css;
        for (const int level = x.depth(); (t = x.next()) != XmlReader::End && !(t == XmlReader::Close && x.depth() < level) && !cancelled();)
            if (t == XmlReader::Text)
                css += x.text();
        styles.add(css, cancelled);
    }
    styles.finish();

    XmlReader x(svg);
    std::string& out = result.xml;
    std::vector<Inherited> stack(1);
    std::vector<std::string> open; // names of what was written
    std::vector<Piece> pieces;
    size_t pieces_size = 0;
    bool too_long = false;
    int text_depth = 0, links = 0;
    bool curved = false, joined = false; // the next text goes on with the last piece
    Hints hints;
    hints.lost = styles.ignored;
    std::vector<Piece> parents;
    out.reserve(svg.size() + svg.size() / 4);

    // A path with a million letters takes hours, and the same letters in many paths some seconds.
    // No line of a real drawing is this long.
    const auto outlines = [&](const Piece& p, std::vector<std::string>* paths, std::vector<double>* widths) {
        for (size_t at = 0; at < p.text.size();) {
            size_t end = p.text.size();
            if (end - at > kLongText) {
                end = p.text.rfind(' ', at + kLongText);
                if (end == std::string::npos || end < at + kLongText / 2)
                    for (end = at + kLongText; end > at + 1 && (p.text[end] & 0xC0) == 0x80;)
                        end--;
                else
                    end++;
            }
            double w = 0;
            paths->push_back(outline(at || end < p.text.size() ? p.text.substr(at, end - at) : p.text, p.font, &w));
            widths->push_back(finite(w, 0));
            pieces_size += paths->back().size();
            at = end;
            too_long = too_long || pieces_size + out.size() > kMostText;
            if (too_long || cancelled())
                break;
        }
    };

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
        for (size_t a = 0; a < pieces.size() && !too_long && !cancelled();) {
            size_t b = a + 1;
            while (b < pieces.size() && !pieces[b].has_x)
                b++;
            std::vector<std::string> paths;
            std::vector<double> widths;
            std::vector<size_t> ends; // of the paths of each piece
            double total = 0;
            for (size_t i = a; i < b; i++) {
                outlines(pieces[i], &paths, &widths);
                ends.push_back(paths.size());
                total += pieces[i].dx;
            }
            for (const double w : widths)
                total += w;
            if (pieces[a].has_x)
                x0 = pieces[a].x;
            const std::string& how = pieces[a].anchor;
            x0 -= how == "middle" ? total / 2 : how == "end" ? total : 0;
            size_t k = 0;
            for (size_t i = a; i < b && !too_long; i++) {
                const Piece& p = pieces[i];
                if (p.has_y)
                    y0 = p.y;
                x0 += p.dx;
                y0 += p.dy;
                for (; k < ends[i - a] && !too_long; k++) {
                    if (!paths[k].empty()) {
                        std::vector<const std::string*> groups;
                        for (const Group* g = p.group.get(); g; g = g->around.get())
                            groups.push_back(&g->open);
                        for (size_t g = groups.size(); g--;)
                            out += *groups[g];
                        out += "<path transform=\"translate(" + pdf_number(x0) + " " + pdf_number(y0) + ")\" d=\"";
                        out += paths[k];
                        out += "\"/>";
                        for (size_t g = groups.size(); g--;)
                            out += "</g>";
                        // The numbers of a letter are four times longer than they could be.
                        Copies::Cost cost;
                        cost.elements = 1.0 + (double)groups.size();
                        cost.path = std::pow(paths[k].size() / 4.0, 2);
                        copies.add(cost);
                        pieces_size -= paths[k].size();
                        paths[k] = std::string();
                    }
                    x0 += widths[k];
                    too_long = out.size() > kMostText; // the groups around each piece add up
                }
            }
            a = b;
        }
        pieces.clear();
        pieces_size = 0;
    };

    double view_w = 100, view_h = 100;
    for (;;) {
        const XmlReader::Token t = x.next();
        if (t == XmlReader::End)
            break;
        if (cancelled())
            return none;
        if (too_long || out.size() > kMostText || pieces_size > kMostText)
            return too_complex;
        if (t == XmlReader::Close) {
            if (open.empty())
                continue;
            joined = false;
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
        if (t == XmlReader::Text) {
            if (text_depth) {
                pieces_size += x.text().size();
                if (joined) { // there was only a comment between them
                    pieces.back().text += x.text();
                    continue;
                }
                Piece p = parents.back();
                p.text = x.text();
                pieces_size += sizeof p + p.font.family.size();
                pieces.push_back(std::move(p));
                joined = true;
                // The position is only for the first letters.
                for (Piece& q : parents) {
                    q.has_x = q.has_y = false;
                    q.dx = q.dy = 0;
                }
            }
            continue;
        }

        joined = false;
        const std::string tag = x.local();
        const Attributes& a = x.attributes();
        if (open.empty() && tag != "svg")
            return none;
        if (a.size() > kMostAttributes)
            return too_complex;
        const std::string* inline_style = find(a, "style");
        const std::string sheet = styles.match(tag, a);
        if (sheet.size() > kMostStyle || styles.too_slow())
            return too_complex;
        const std::string style = sheet + (inline_style ? *inline_style : "");
        Inherited now = stack.back();
        hints.clips.clear();
        inherit(now, a, style, &hints);
        hints.lost = hints.lost || tag == "pattern";

        if (tag == "style" || tag == "script" || tag == "title" || tag == "desc" || tag == "metadata" || tag == "foreignObject" || !tag.compare(0, 7, "animate") || tag == "textPath" ||
            open.size() > 200) {
            hints.lost = hints.lost || tag == "foreignObject" || open.size() > 200;
            curved = curved || tag == "textPath";
            XmlReader::Token s;
            for (const int level = x.depth(); (s = x.next()) != XmlReader::End && !(s == XmlReader::Close && x.depth() < level) && !cancelled();)
                ;
            continue;
        }

        const bool first = open.empty(), is_text = tag == "text";
        std::string attributes, target;
        Copies::Cost cost;
        size_t bytes = 0; // without pictures
        if (first)
            attributes = " xmlns=\"http://www.w3.org/2000/svg\" xmlns:xlink=\"http://www.w3.org/1999/xlink\"";
        const bool plain_href = find(a, "href");
        for (const auto& p : a) {
            const std::string& n = p.first;
            if (n == "style" || n == "class" || !n.compare(0, 5, "xmlns") || (first && (n == "width" || n == "height" || n == "x" || n == "y")))
                continue;
            if (text_depth && n == "id") // each piece has its own copy of this
                continue;
            if ((is_text || text_depth) && (n == "x" || n == "y" || n == "dx" || n == "dy" || n == "rotate" || !n.compare(0, 4, "font") || !n.compare(0, 4, "text")))
                continue;
            if (n == "href" || n == "xlink:href") {
                // Nothing outside the file is opened.
                if (p.second.empty() || (p.second[0] != '#' && p.second.compare(0, 5, "data:"))) {
                    hints.lost = true;
                    continue;
                }
                if (n == "xlink:href" && plain_href)
                    continue;
                if (tag == "use" && p.second[0] == '#') {
                    target = p.second.substr(1);
                } else if (p.second[0] == '#') {
                    links++; // a color that takes its parts from another one
                } else if (image) {
                    const double pixels = image(embedded(p.second));
                    cost.pixels += pixels;
                    hints.unsure = hints.unsure || pixels <= 0;
                }
                put(attributes, "xlink:href", p.second);
                continue;
            }
            if (n.find(':') == std::string::npos) {
                put(attributes, n, p.second);
                bytes += p.second.size();
            }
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
                    d = finite(strtod(p, &end), 0);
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
            // Any number that a drawing can really have, and can become pixels.
            result.width = w = std::max(1e-3, std::min(w, 1e8));
            result.height = h = std::max(1e-3, std::min(h, 1e8));
            if (!good)
                put(attributes, "viewBox", "0 0 " + pdf_number(w) + " " + pdf_number(h));
            view_w = good ? v[2] : w;
            view_h = good ? v[3] : h;
        }

        stack.push_back(now);
        copies.open(find(a, "id"));
        cost.path = (double)bytes * bytes;
        copies.add(cost);
        if (!target.empty())
            copies.use(target);
        for (const std::string& name : hints.clips)
            copies.use(name);
        if (is_text || text_depth) {
            Piece p = parents.empty() ? Piece() : parents.back();
            p.font = now.font;
            p.anchor = now.anchor;
            p.keep_spaces = now.keep_spaces;
            if (!is_text) {
                const auto g = std::make_shared<Group>();
                g->open = "<g" + attributes + ">";
                g->around = p.group;
                p.group = g;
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
    const Copies::Cost all = copies.all();
    if (all.elements - copies.written() > kMostCopies || too_long || out.size() > kMostText)
        return too_complex;
    if (all.pixels > kMostImages) {
        none.why = SvgPrepared::BigImages;
        return none;
    }
    result.elements = all.elements;
    result.path = hints.stroked ? all.path * 25 : all.path;
    result.image_pixels = all.pixels;
    result.unsure = hints.unsure || copies.unsure || links > 100;
    if (hints.lost)
        result.notes.push_back(L"Some advanced effects of the drawing were left out");
    if (curved)
        result.notes.push_back(L"Text that follows a curve was left out");
    return result;
}
