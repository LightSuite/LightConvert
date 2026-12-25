#include <algorithm>
#include <cstdlib>
#include <cstring>

#include "docx.h"
#include "text.h"
#include "xml.h"
#include "zip.h"

// The elements that matter, in order.
#define DOCX_TAGS(T) \
    T(Fallback) T(abstractNum) T(abstractNumId) T(altChunk) T(b) T(basedOn) T(bidi) T(blip) T(bookmarkStart) T(bottom) T(br) T(chart) T(commentReference) T(cr) T(del) T(docPr) \
    T(drawing) T(dstrike) T(endnote) T(endnoteReference) T(extent) T(fldChar) T(fldSimple) T(footerReference) T(footnote) T(footnoteReference) T(gridBefore) T(gridSpan) \
    T(headerReference) T(hyperlink) T(i) T(ilvl) T(imagedata) T(ind) T(instrText) T(jc) T(left) T(lvl) T(lvlOverride) T(lvlText) T(moveFrom) T(name) \
    T(noBreakHyphen) T(num) T(numFmt) T(numId) T(numPr) T(numStyleLink) T(oMath) T(outlineLvl) T(p) T(pBdr) T(pPr) T(pPrChange) T(pStyle) T(pageBreakBefore) T(ptab) \
    T(r) T(rFonts) T(rPr) T(rPrChange) T(rStyle) T(rect) T(relIds) T(rt) T(rubyBase) T(sdtPr) T(sectPr) T(shape) T(start) T(startOverride) T(strike) T(style) T(sym) \
    T(t) T(tab) T(tabs) T(tbl) T(tblHeader) T(tblLook) T(tblPr) T(tblStyle) T(tc) T(tcPr) T(top) T(tr) T(trPr) T(txbxContent) T(type) T(u) T(vMerge) T(vanish) T(vertAlign)

namespace {

enum Tag {
#define T(name) Tag_##name,
    DOCX_TAGS(T)
#undef T
    kTags
};
const char* const kTagNames[] = {
#define T(name) #name,
    DOCX_TAGS(T)
#undef T
};

int tag_of(const XmlReader& x)
{
    const char* s = x.local();
    return find_name(kTagNames, kTags, s, strlen(s));
}

// "<w:b/>" is on; "<w:b w:val="0"/>" is off.
bool on(const XmlReader& x)
{
    const std::string* v = x.attribute("val");
    return !v || !(*v == "0" || *v == "false" || *v == "off" || *v == "none" || *v == "nil");
}

int number(const XmlReader& x, const char* name = "val")
{
    const std::string* v = x.attribute(name);
    return v ? atoi(v->c_str()) : 0;
}

std::string lower(std::string s)
{
    for (char& c : s)
        c = c >= 'A' && c <= 'Z' ? (char)(c | 32) : c;
    return s;
}

static const uint8_t kHidden = 128; // as one more SpanStyle
static const size_t kMostTarget = 8193; // one more than finish_doc accepts
static const uint64_t kMostPart = 16u << 20; // styles, lists and relations
static const wchar_t kHiddenNote[] = L"Hidden text was left out";

// Styles of the text: which ones say something, and what.
struct Format {
    uint8_t set = 0, on = 0;
    void put(uint8_t bit, bool value)
    {
        set |= bit;
        on = (uint8_t)(value ? on | bit : on & ~bit);
    }
    void over(const Format& f)
    {
        set |= f.set;
        on = (uint8_t)((on & ~f.set) | (f.on & f.set));
    }
};

struct Para {
    std::string style;
    int num = -1, level = -1, align = -1, left = -1, outline = -1;
    int border = -1, line = -1;
    bool page_before = false, section = false, joined = false;
};

struct Style {
    std::string name, based;
    bool paragraph = false;
    Para para;
    Format format;
    int heading = 0, quote = 0, list = 0; // list: the level that its name says
    bool code = false, contents = false, title = false;
};

enum Numbers : uint8_t { Decimal, Bullet, NoNumber, Letters, Capitals, Roman, BigRoman, Others };
struct Level {
    int start = 1, left = 0;
    Numbers format = Decimal;
    std::string text, style;
};
struct Abstract {
    Level levels[9];
    int count[9] = {};
    bool used[9] = {};
    std::string style_link;
};
struct Num {
    std::string abstract;
    int start[9];
    bool started[9] = {};
    std::vector<std::pair<int, Level>> levels; // the ones that are not as in the abstract
};

// Things with a name, each kind in its own vector: one map for all of them is much less code.
template <class T> struct Named {
    Names index;
    std::vector<T> items;
    T* find(const std::string& id)
    {
        const auto i = index.find(id);
        return i == index.end() ? nullptr : &items[(size_t)i->second];
    }
    T& add(const std::string& id)
    {
        const size_t i = (size_t)remember(index, id, (int)items.size());
        if (i == items.size())
            items.emplace_back();
        return items[i];
    }
};

void put_label(std::vector<Span>& spans, const std::string& label) { spans.insert(spans.begin(), Span{label + " ", 0, std::string(), -1}); }

struct Relation {
    std::string target, type;
    bool external = false;
};

struct Cell {
    TableCell cell;
    size_t column;
    bool goes_on; // joined to the one above
};

struct TableState {
    int depth = 0; // tables inside of others
    std::vector<std::vector<Cell>> rows;
    size_t column = 0;
    bool in_cell = false, header_row = false, header_look = false, drop_row = false;
};

class DocxReader {
public:
    DocxReader(DocInput& in) : in_(in), doc_(in.doc) {}
    bool run(const void* data, size_t size, std::wstring* error);

private:
    bool part(const std::string& name, std::string* out, uint64_t limit = 256u << 20);
    void relations(const std::string& part_name);
    std::string place(const std::string& target) const;
    std::string related(const char* type, const char* otherwise) const;
    void styles(const std::string& xml);
    void numbering(const std::string& xml);
    void content(const std::string& xml);
    void open(XmlReader& x, int tag);
    void close(int tag);
    XmlReader::Token next(XmlReader& x)
    {
        ended_ = ended_ || (!(++steps_ & 1023) && full());
        return ended_ ? XmlReader::End : x.next();
    }
    // The text boxes and the paragraphs around them are not in the document yet.
    bool full() { return in_.stopped(spans_.size() + outside_ + 2 * later_.size()); }
    bool inside(XmlReader& x, int level);
    void skip(XmlReader& x) { for (const int level = x.depth(); inside(x, level);) {} }
    void read_para(XmlReader& x, Para& p);
    void read_format(XmlReader& x, Format& f, std::string* style);
    void read_section(XmlReader& x, Para& p);
    const Style& style(const std::string& id);
    void text(const std::string& s, uint8_t extra = 0);
    void start_run();
    void end_paragraph();
    void end_joined(); // nothing is left to join to the last paragraph
    void put(Block&& b);
    void page_break();
    void image(const std::string& id);
    void end_table();
    void cut_blocks(size_t n) { doc_.blocks.erase(doc_.blocks.begin() + (ptrdiff_t)n, doc_.blocks.end()); }
    void put_boxes(); // after what they are in
    std::string number_of(const std::string& num, int level, const Level** found, int* value);
    std::string address(const std::string& instruction) const;
    std::vector<Block>& target() { return boxes_.empty() ? doc_.blocks : later_; }

    DocInput& in_;
    Doc& doc_;
    ZipReader zip_;
    uint64_t budget_ = 256u << 20; // what the XML of the file can expand to
    size_t steps_ = 0;
    size_t outside_ = 0; // pieces of text of boxes_
    bool ended_ = false; // cancelled, or too big
    uint64_t image_budget_ = in_.image_room; // the same for the images
    std::string folder_;
    Named<Relation> relations_;
    Named<Style> styles_;
    std::string normal_;
    Named<Abstract> abstracts_;
    Named<Num> nums_;

    std::vector<Span> spans_;
    Para para_;
    Format run_, base_;
    std::string run_style_, link_;
    int inner_ = 0; // paragraphs of a drawing, inside of the one of the page
    bool in_para_ = false, in_run_ = false, join_ = false;
    bool last_code_ = false; // the previous paragraph was code
    int item_left_[9] = {};
    int items_ = 0; // levels of the list that is open

    struct Field {
        std::string text, link;
        bool result = false;
        std::string lost; // text before the result
    };
    std::vector<Field> fields_;

    struct Box { // a text box is in the middle of a paragraph of the page
        std::vector<Span> spans;
        Para para;
        Format run, base;
        std::string link;
        std::vector<Field> fields;
        TableState table;
        int inner = 0;
    };
    std::vector<Box> boxes_;
    std::vector<Block> later_; // text boxes go after their paragraph

    TableState table_;

    float width_ = 0, height_ = 0;
    std::string alt_, ruby_;
    Names notes_; // "f2" or "e2" to its number
    int notes_kind_ = 0;
    size_t note_start_ = SIZE_MAX; // of the open note
    Named<std::vector<Block>> note_text_;
    std::string note_id_;
};

bool DocxReader::part(const std::string& name, std::string* out, uint64_t limit)
{
    const ZipEntry* e = zip_.find(name);
    if (!e)
        return false;
    out->clear();
    if (zip_.extract(*e, out, std::min(limit, budget_)) != ZipStatus::Ok) {
        budget_ -= std::min(budget_, std::min<uint64_t>(limit, std::max<uint64_t>(e->size, 1u << 20))); // the work was done
        in_.note(L"Some parts of the document are damaged or too big, and were left out");
        return false;
    }
    budget_ -= out->size();
    return true;
}

// Some files have wrong characters, and all the text of a Doc must be good.
void fix_text(std::string& s)
{
    const uint8_t* d = (const uint8_t*)s.data();
    if (!s.empty() && d[0] < 0x80 && detect_encoding(d, s.size()) == Encoding::Utf8)
        return; // almost always, and without a copy
    const bool wide = s.size() > 1 && ((d[0] == 0xFF && d[1] == 0xFE) || (d[0] == 0xFE && d[1] == 0xFF));
    s = decode_text(d, s.size(), wide ? Encoding::Auto : Encoding::Utf8);
}

// Reads where the ids of a part lead, and goes to its folder.
void DocxReader::relations(const std::string& name)
{
    relations_ = Named<Relation>();
    folder_ = name.substr(0, name.rfind('/') + 1);
    std::string xml;
    if (!part(folder_ + "_rels/" + name.substr(folder_.size()) + ".rels", &xml, kMostPart))
        return;
    fix_text(xml);
    XmlReader x(xml);
    while (inside(x, 0))
        if (x.is("Relationship")) {
            in_.used += 200;
            const std::string type = x.get("Type");
            relations_.add(x.get("Id")) = {x.get("Target").substr(0, kMostTarget), type.substr(type.rfind('/') + 1), x.get("TargetMode") == "External"};
        }
}

// The name of a part, from what a relation says.
std::string DocxReader::place(const std::string& target) const
{
    const bool root = target[0] == '/';
    std::string path = root ? "" : folder_;
    for (size_t at = root, e; at < target.size(); at = e + 1) {
        e = std::min(target.find('/', at), target.size());
        if (target.compare(at, e - at, "..") == 0)
            path.erase(path.size() < 2 ? 0 : path.rfind('/', path.size() - 2) + 1);
        else if (target.compare(at, e - at, "."))
            path.append(target, at, e - at + 1);
    }
    return path;
}

std::string DocxReader::related(const char* type, const char* otherwise) const
{
    for (const Relation& r : relations_.items)
        if (r.type == type && !r.external)
            return place(r.target);
    return folder_ + otherwise;
}

const Style& DocxReader::style(const std::string& id)
{
    static const Style none;
    const Style* s = styles_.find(id);
    if (!s)
        s = styles_.find(normal_);
    return s ? *s : none;
}

// The next element that is inside of the one at this level, at any depth. False at its end.
bool DocxReader::inside(XmlReader& x, int level)
{
    for (XmlReader::Token t; (t = next(x)) != XmlReader::End && !(t == XmlReader::Close && x.depth() < level);)
        if (t == XmlReader::Open)
            return true;
    return false;
}

void DocxReader::read_format(XmlReader& x, Format& f, std::string* style_id)
{
    const int level = x.depth();
    while (inside(x, level)) {
        switch (tag_of(x)) {
        case Tag_rStyle:
            if (style_id)
                *style_id = x.get("val");
            break;
        case Tag_b: f.put(kBold, on(x)); break;
        case Tag_i: f.put(kItalic, on(x)); break;
        case Tag_strike:
        case Tag_dstrike: f.put(kStrike, on(x)); break;
        case Tag_u: f.put(kUnderline, on(x)); break;
        case Tag_vanish: f.put(kHidden, on(x)); break;
        case Tag_vertAlign: {
            const std::string v = x.get("val");
            f.put(kSuper, v == "superscript");
            f.put(kSub, v == "subscript");
            break;
        }
        case Tag_rFonts: {
            const std::string font = lower(x.get("ascii"));
            if (font.empty())
                break;
            bool mono = false;
            for (const char* name : {"consolas", "courier", "lucida console", "menlo", "monaco", "cascadia", "source code", "dejavu sans mono", "liberation mono"})
                mono = mono || !font.compare(0, strlen(name), name);
            f.put(kCode, mono);
            break;
        }
        case Tag_rPrChange: skip(x); break;
        }
    }
}

void DocxReader::read_section(XmlReader& x, Para& p)
{
    const int level = x.depth();
    p.section = true;
    while (inside(x, level)) {
        const int tag = tag_of(x);
        if (tag == Tag_type && x.get("val") == "continuous")
            p.section = false;
        if (tag == Tag_headerReference || tag == Tag_footerReference)
            in_.note(L"Headers and footers were left out");
    }
}

void DocxReader::read_para(XmlReader& x, Para& p)
{
    const int level = x.depth();
    bool borders = false;
    while (inside(x, level)) {
        switch (tag_of(x)) {
        case Tag_pStyle: p.style = x.get("val"); break;
        case Tag_ilvl: p.level = std::max(0, std::min(number(x), 8)); break;
        case Tag_numId: p.num = std::max(0, number(x)); break;
        case Tag_outlineLvl: p.outline = number(x); break;
        case Tag_pageBreakBefore: p.page_before = on(x); break;
        case Tag_ind: {
            const std::string* v = x.attribute("left");
            v = v ? v : x.attribute("start");
            if (v)
                p.left = atoi(v->c_str());
            break;
        }
        case Tag_jc: {
            const std::string v = x.get("val");
            p.align = v == "center" ? 1 : v == "right" || v == "end" ? 2 : v == "both" || v == "distribute" ? 3 : 0;
            break;
        }
        case Tag_pBdr: borders = true; p.border = p.line = 0; break;
        case Tag_left: p.border = borders ? on(x) : p.border; break;
        case Tag_top:
        case Tag_bottom: p.line = borders ? p.line | on(x) : p.line; break;
        case Tag_rPr: { // of the mark that ends the paragraph
            const int inner = x.depth();
            while (inside(x, inner)) {
                const int tag = tag_of(x);
                p.joined = p.joined || tag == Tag_del || tag == Tag_moveFrom;
                if (tag == Tag_rPrChange)
                    skip(x);
            }
            break;
        }
        case Tag_sectPr: read_section(x, p); break;
        case Tag_bidi:
            if (on(x) && &p == &para_)
                in_.note(L"The direction of the text from right to left was not kept");
            break;
        case Tag_tabs:
        case Tag_pPrChange: skip(x); break;
        }
    }
}

void DocxReader::styles(const std::string& xml)
{
    XmlReader x(xml);
    Style* s = nullptr;
    while (inside(x, 0)) {
        switch (tag_of(x)) {
        case Tag_style: {
            const std::string id = x.get("styleId");
            s = &styles_.add(id);
            in_.used += 4 * sizeof(Style);
            *s = Style();
            s->paragraph = x.get("type") == "paragraph";
            const std::string d = x.get("default");
            if (s->paragraph && (d == "1" || d == "true"))
                normal_ = id;
            break;
        }
        case Tag_name:
            if (s)
                s->name = lower(x.get("val"));
            break;
        case Tag_basedOn:
            if (s)
                s->based = x.get("val");
            break;
        case Tag_pPr:
            if (s)
                read_para(x, s->para);
            break;
        case Tag_rPr:
            if (s)
                read_format(x, s->format, nullptr);
            break;
        }
    }
    // Each style takes from the one it is based on what it does not say.
    std::vector<Style> done;
    for (const Style& e : styles_.items) {
        if (!(done.size() & 255) && in_.stopped())
            return;
        const Style* chain[32];
        int n = 0;
        for (const Style* at = &e; at && n < 32;) {
            chain[n++] = at;
            at = at->based.empty() ? nullptr : styles_.find(at->based);
        }
        Style r;
        while (n--) {
            const Style& c = *chain[n];
            r.name = c.name;
            r.paragraph = c.paragraph;
            r.format.over(c.format);
            const auto take = [](int& to, int from) { to = from >= 0 ? from : to; };
            take(r.para.num, c.para.num);
            take(r.para.level, c.para.level);
            take(r.para.align, c.para.align);
            take(r.para.left, c.para.left);
            take(r.para.border, c.para.border);
            take(r.para.line, c.para.line);
            take(r.para.outline, c.para.outline);
            r.para.page_before = r.para.page_before || c.para.page_before;
            const std::string& name = c.name;
            const auto has = [&](const char* what) { return name.find(what) != std::string::npos; };
            if (!name.compare(0, 8, "heading ") && name.size() == 9 && name[8] >= '1' && name[8] <= '9')
                r.heading = std::min(name[8] - '0', 6);
            if (name == "title")
                r.heading = 1;
            r.title = name == "title";
            // "Zip Code" is not code, but anything with that name and one of its fonts is.
            if (name == "code" || (has("code") && (r.format.on & kCode)) || has("source code") || has("sourcecode") || has("preformatted") || has("verbatim") || name == "macro text")
                r.code = true;
            if (!name.compare(0, 5, "quote") || name == "intense quote" || name == "block text" || name == "block quote")
                r.quote = std::max(1, std::min(name[0] == 'q' && name.size() > 6 ? atoi(name.c_str() + 6) : 1, kMaxQuote));
            if (name.size() == 13 && (!name.compare(0, 12, "list bullet ") || !name.compare(0, 12, "list number ")) && name[12] >= '2' && name[12] <= '5')
                r.list = name[12] - '1';
            r.contents = r.contents || (!name.compare(0, 4, "toc ") && name.size() == 5);
        }
        if (r.code && !r.paragraph)
            r.format.put(kCode, true);
        done.push_back(std::move(r));
    }
    styles_.items.swap(done);
}

void DocxReader::numbering(const std::string& xml)
{
    XmlReader x(xml);
    Abstract* a = nullptr;
    Num* n = nullptr;
    Level* l = nullptr;
    int override_level = 0;
    while (inside(x, 0)) {
        switch (tag_of(x)) {
        case Tag_abstractNum:
            a = &abstracts_.add(x.get("abstractNumId"));
            in_.used += 3 * sizeof(Abstract); // while the vector grows
            n = nullptr;
            l = nullptr;
            break;
        case Tag_num:
            n = &nums_.add(x.get("numId"));
            in_.used += 3 * sizeof(Num);
            for (int& s : n->start)
                s = -1;
            a = nullptr;
            l = nullptr;
            break;
        case Tag_abstractNumId:
            if (n)
                n->abstract = x.get("val");
            break;
        case Tag_numStyleLink:
            if (a)
                a->style_link = x.get("val");
            break;
        case Tag_lvl: {
            const int i = std::max(0, std::min(number(x, "ilvl"), 8));
            l = a ? &a->levels[i] : nullptr;
            // The first one of each level is the good one, so there are nine at most.
            if (n && std::none_of(n->levels.begin(), n->levels.end(), [i](const std::pair<int, Level>& o) { return o.first == i; })) {
                n->levels.push_back({i, Level()});
                in_.used += 3 * sizeof(Level);
                l = &n->levels.back().second;
            }
            break;
        }
        case Tag_lvlOverride: override_level = std::max(0, std::min(number(x, "ilvl"), 8)); break;
        case Tag_startOverride:
            if (n)
                n->start[override_level] = std::max(0, number(x));
            break;
        case Tag_start:
            if (l)
                l->start = std::max(0, number(x));
            break;
        case Tag_numFmt:
            if (l) {
                const std::string f = x.get("val");
                l->format = f == "bullet" ? Bullet : f == "none" ? NoNumber : f == "lowerLetter" ? Letters : f == "upperLetter" ? Capitals : f == "lowerRoman" ? Roman : f == "upperRoman" ? BigRoman : f == "decimal" ? Decimal : Others;
            }
            break;
        case Tag_lvlText:
            if (l && x.get("val").size() < 256) // as in Word
                l->text = x.get("val");
            break;
        case Tag_pStyle:
            if (l)
                l->style = x.get("val");
            break;
        case Tag_ind:
            if (l)
                l->left = x.attribute("left") ? number(x, "left") : number(x, "start");
            break;
        }
    }
}

std::string in_format(int n, Numbers format)
{
    std::string out;
    if (format == Letters || format == Capitals) {
        if (n > 0)
            out.assign((size_t)std::min((n - 1) / 26 + 1, 40), (char)((format == Letters ? 'a' : 'A') + (n - 1) % 26));
        return out;
    }
    if ((format == Roman || format == BigRoman) && n > 0 && n < 4000) {
        static const struct { int value; const char* text; } parts[] = {{1000, "m"}, {900, "cm"}, {500, "d"}, {400, "cd"}, {100, "c"}, {90, "xc"}, {50, "l"}, {40, "xl"}, {10, "x"}, {9, "ix"}, {5, "v"}, {4, "iv"}, {1, "i"}};
        for (const auto& p : parts)
            for (; n >= p.value; n -= p.value)
                out += p.text;
        if (format == BigRoman)
            for (char& c : out)
                c = (char)(c - 32);
        return out;
    }
    return std::to_string(n);
}

// Counts one more in a list. Returns its label ("2.1"), and the level that says how it looks.
std::string DocxReader::number_of(const std::string& num, int level, const Level** found, int* value)
{
    *found = nullptr;
    Num* n = nums_.find(num);
    Abstract* a = n ? abstracts_.find(n->abstract) : nullptr;
    if (a && !a->style_link.empty()) { // the levels are in a style
        const Num* link = nums_.find(std::to_string(style(a->style_link).para.num));
        a = link ? abstracts_.find(link->abstract) : a;
    }
    if (!a)
        return "";
    Abstract& list = *a;
    Num& own = *n;
    const auto look = [&](int i) -> const Level& {
        for (const auto& l : own.levels)
            if (l.first == i)
                return l.second;
        return list.levels[i];
    };
    const int first = own.start[level] >= 0 ? own.start[level] : look(level).start;
    if ((own.start[level] >= 0 && !own.started[level]) || !list.used[level])
        list.count[level] = first;
    else if (list.count[level] < 1000000000)
        list.count[level]++;
    own.started[level] = list.used[level] = true;
    for (int i = level + 1; i < 9; i++)
        list.used[i] = false;
    *value = list.count[level];
    *found = &look(level);
    if ((*found)->format == Others)
        in_.note(L"Some lists have numbers in a format of another language. They are 1, 2, 3 now");
    std::string out;
    const std::string& t = (*found)->text;
    for (size_t i = 0; i < t.size(); i++)
        if (t[i] == '%' && i + 1 < t.size() && t[i + 1] >= '1' && t[i + 1] <= '9') {
            const int k = t[++i] - '1';
            if (out.size() < 100) // a text can repeat a number, and each paragraph has a copy
                out += in_format(list.used[k] ? list.count[k] : look(k).start, look(k).format);
        } else {
            out += t[i];
        }
    in_.used += out.size();
    return out;
}

// ---- Content ----

void DocxReader::start_run()
{
    run_ = base_;
    run_style_.clear();
}

void DocxReader::text(const std::string& s, uint8_t extra)
{
    if (!in_para_ || s.empty())
        return;
    if (run_.on & kHidden) {
        in_.note(kHiddenNote);
        return;
    }
    in_.used += s.size();
    if (s.size() > 4095 && full()) { // the rest is seen every 1024 steps
        ended_ = true;
        return;
    }
    for (Field& f : fields_)
        if (!f.result) {
            f.lost += s;
            return;
        }
    uint8_t bits = run_.on;
    if (!link_.empty())
        bits &= (uint8_t)~kUnderline;
    add_text(spans_, s, (uint8_t)(bits | extra), in_.link(link_));
}

void DocxReader::put(Block&& b)
{
    target().push_back(std::move(b));
}

void DocxReader::end_paragraph()
{
    // A field without a result here is damaged, and must not take the rest of the document.
    for (Field& f : fields_) {
        f.result = true;
        add_text(spans_, f.lost);
        f.lost.clear();
    }
    in_.used += spans_.size() * kSpanBytes;
    std::vector<Span> spans;
    spans.swap(spans_);
    const Style& s = style(para_.style);
    const int num = para_.num >= 0 ? para_.num : s.para.num;
    int level = para_.level >= 0 ? para_.level : s.para.level;
    const int outline = para_.outline >= 0 ? para_.outline : s.para.outline;
    int heading = std::min(s.heading, 6);
    if (outline >= 0 && outline < 9 && !s.title)
        heading = std::min(outline + 1, 6);
    const bool code = s.code && num <= 0 && !heading;
    bool blank = true;
    for (const Span& sp : spans)
        blank = blank && sp.image < 0 && sp.text.find_first_not_of(" \n\t") == std::string::npos;

    const Level* look = nullptr;
    std::string label;
    int value = 0;
    if (num > 0) {
        if (level < 0) {
            level = 0;
            // The level can be the one that says it is for this style.
            const Num* n = nums_.find(std::to_string(num));
            const Abstract* a = n ? abstracts_.find(n->abstract) : nullptr;
            if (a)
                for (int i = 0; i < 9; i++)
                    if (!a->levels[i].style.empty() && a->levels[i].style == para_.style)
                        level = i;
        }
        label = number_of(std::to_string(num), level, &look, &value);
    }
    const bool item = look && look->format != NoNumber && !heading;
    // A Doc only has "1." and bullets. Any other label, as "(a)" or "1.1", is text.
    const std::string& shape = look ? look->text : label;
    const bool labeled = item && look->format != Bullet && !label.empty() &&
                         ((look->format != Decimal && look->format != Others) || shape[0] != '%' || shape[1] != '1' + level || shape.size() > 3 || (shape.size() == 3 && shape[2] != '.' && shape[2] != ')'));

    if (table_.in_cell) {
        std::vector<Span>& to = table_.rows.back().back().cell.spans;
        if (blank && to.empty())
            return;
        if (!to.empty())
            add_text(to, "\n");
        else if (para_.align >= 0 || s.para.align >= 0)
            table_.rows.back().back().cell.align = (uint8_t)((para_.align >= 0 ? para_.align : s.para.align) % 3);
        if (item && !blank)
            add_text(to, look->format == Bullet ? "\u2022 " : (label + " ").c_str());
        append_spans(to, std::move(spans));
        return;
    }
    if (para_.page_before && !target().empty()) {
        Block page;
        page.kind = BlockKind::PageBreak;
        put(std::move(page));
    }
    Block b;
    b.align = (uint8_t)std::max(0, para_.align >= 0 ? para_.align : s.para.align);
    b.quote = (uint8_t)s.quote;
    const int border = para_.border >= 0 ? para_.border : s.para.border, line = para_.line >= 0 ? para_.line : s.para.line;
    if (!b.quote && border > 0 && line <= 0)
        b.quote = 1;
    const int left = para_.left >= 0 ? para_.left : s.para.left;
    if (!item && !heading && (para_.left >= 0 || !s.quote)) // the space of a style of quotes is not for a list
        for (int i = items_; i-- && !b.level;)
            if (left > 0 && left >= item_left_[i])
                b.level = (uint8_t)(i + 1);

    if (s.contents) {
        in_.note(L"The table of contents was left out");
    } else if (code) {
        const std::string t = plain_text(spans);
        if (last_code_ && !target().empty() && target().back().kind == BlockKind::Code) {
            add_text(target().back().spans, "\n" + t);
        } else if (!blank) {
            b.kind = BlockKind::Code;
            b.align = 0;
            add_text(b.spans, t);
            put(std::move(b));
        } else {
            last_code_ = false;
            return;
        }
        last_code_ = true;
        return;
    } else if (blank && !item) {
        if (line > 0) {
            b.kind = BlockKind::Rule;
            b.level = 0;
            put(std::move(b));
        }
    } else {
        if (heading) {
            b.kind = BlockKind::Heading;
            b.level = (uint8_t)heading;
            if (look && look->format != Bullet && look->format != NoNumber && !label.empty())
                put_label(spans, label);
            bool bold = true;
            for (const Span& sp : spans)
                bold = bold && (sp.style & kBold || sp.text.find_first_not_of(' ') == std::string::npos || (&sp == &spans[0] && look));
            for (Span& sp : spans)
                sp.style &= (uint8_t)(bold ? ~kBold : 0xFF);
            if (s.title && doc_.title.empty())
                doc_.title = plain_text(spans);
            items_ = 0;
        } else if (labeled) {
            put_label(spans, label);
            items_ = std::min(items_, level);
            b.level = (uint8_t)items_;
        } else if (item) {
            b.kind = BlockKind::ListItem;
            // The lists of Word that go by style ("List Bullet 2") are all of level 0.
            if (!level)
                level = std::min(s.list, items_);
            b.level = (uint8_t)level;
            b.ordered = look->format != Bullet;
            b.number = b.ordered ? value : 0;
            item_left_[level] = left > 0 ? left : look->left;
            items_ = level + 1;
            for (int i = 0; i < level; i++)
                item_left_[i] = std::min(item_left_[i], item_left_[level]);
            // The boxes of a task list are characters.
            if (!spans.empty() && spans[0].text.size() > 3 && !spans[0].text.compare(0, 2, "\xE2\x98") && spans[0].text[3] == ' ') {
                const char c = spans[0].text[2];
                if (c == '\x90' || c == '\x91' || c == '\x92') {
                    b.check = c != '\x90';
                    spans[0].text.erase(0, 4);
                }
            }
        } else if (!b.level) {
            items_ = 0;
        }
        append_spans(b.spans, std::move(spans));
        put(std::move(b));
    }
    last_code_ = false;
    if (para_.section) {
        Block page;
        page.kind = BlockKind::PageBreak;
        put(std::move(page));
    }
    put_boxes();
}

void DocxReader::put_boxes()
{
    if (!boxes_.empty())
        return;
    std::move(later_.begin(), later_.end(), std::back_inserter(doc_.blocks));
    later_.clear();
}

void DocxReader::end_joined()
{
    if (join_ && in_para_)
        end_paragraph();
    in_para_ = in_para_ && !join_;
    join_ = false;
}

void DocxReader::page_break()
{
    if (table_.in_cell) {
        text("\n");
        return;
    }
    if (!spans_.empty()) {
        const Para before = para_;
        para_.section = false;
        end_paragraph();
        para_ = before;
        para_.num = 0; // what follows is still the same item
        para_.page_before = false;
    }
    Block b;
    b.kind = BlockKind::PageBreak;
    put(std::move(b));
}

void DocxReader::image(const std::string& id)
{
    const Relation* r = relations_.find(id);
    if (!in_para_ || !r)
        return;
    const uint8_t bits = run_.on & (uint8_t)~(kUnderline | kHidden);
    if (r->external) {
        add_image(in_, spans_, r->target, alt_, bits, link_);
        return;
    }
    const std::string path = place(r->target);
    const std::string key = path + "\n" + std::to_string((int)width_) + "x" + std::to_string((int)height_);
    const auto known = in_.images.find(key);
    int index = -1;
    if (known != in_.images.end()) {
        index = known->second;
    } else {
        std::string data;
        std::swap(budget_, image_budget_);
        if (part(path, &data, 128u << 20))
            index = add_image_data(in_, std::vector<uint8_t>(data.begin(), data.end()), width_, height_);
        std::swap(budget_, image_budget_);
        remember(in_.images, key, index);
        in_.used += 100 + key.size();
    }
    if (index < 0) {
        in_.note(L"Some images are in a format of Windows drawings (EMF, WMF) or damaged, and were left out");
        text(in_.link(alt_));
        return;
    }
    Span s;
    s.text = in_.link(alt_);
    s.style = bits;
    s.link = in_.link(link_);
    s.image = index;
    spans_.push_back(std::move(s));
}

// The address of a field: HYPERLINK "http://..." or HYPERLINK \l "place".
std::string DocxReader::address(const std::string& instruction) const
{
    const size_t at = instruction.find("HYPERLINK");
    if (at == std::string::npos)
        return "";
    std::string out;
    size_t p = at + 9;
    bool place = false;
    while (p < instruction.size()) {
        if (instruction[p] == '\\' && p + 1 < instruction.size()) {
            place = instruction[p + 1] == 'l';
            if (!place && instruction[p + 1] != 'l' && !out.empty())
                break;
            p += 2;
        } else if (instruction[p] == '"') {
            const size_t e = std::min(instruction.find('"', p + 1), instruction.size());
            out += (place ? "#" : "") + instruction.substr(p + 1, e - p - 1);
            p = e + 1;
        } else {
            p++;
        }
    }
    return out.substr(0, kMostTarget);
}

uint32_t symbol(const std::string& font, uint32_t c)
{
    static const struct { uint8_t from; uint16_t to; } wingdings[] = {{0x4A, 0x263A}, {0x4C, 0x2639}, {0x6C, 0x25CF}, {0x6E, 0x25A0}, {0x6F, 0x2610}, {0x71, 0x2610}, {0x76, 0x2756}, {0x9F, 0x2022}, {0xA7, 0x25AA}, {0xA8, 0x2610}, {0xAB, 0x2605}, {0xD8, 0x27A2},
                                                                      {0xDF, 0x2190}, {0xE0, 0x2192}, {0xE1, 0x2191}, {0xE2, 0x2193}, {0xE8, 0x2794}, {0xF0, 0x21E8}, {0xFB, 0x2717}, {0xFC, 0x2713}, {0xFD, 0x2612}, {0xFE, 0x2611}};
    // The font of old equations.
    static const char16_t low[] = u"\u2245ΑΒΧΔΕΦΓΗΙ\u03D1ΚΛΜΝΟΠΘΡΣΤΥ\u03C2ΩΞΨΖ[\u2234]\u22A5_\u203Eαβχδεφγηι\u03D5κλμνοπθρστυ\u03D6ωξψζ{|}\u223C", // from 0x40
                          high[] = u"€\u03D2′≤\u2044∞ƒ♣♦♥♠↔←↑→↓°±″≥×∝∂•÷≠≡≈…\u23D0\u23AF↵\u2135\u2111\u211C\u2118⊗⊕∅∩∪⊃⊇⊄⊂⊆∈∉∠∇®©™∏√⋅¬∧∨⇔⇐⇑⇒⇓◊\u2329®©™∑\u239B\u239C\u239D\u23A1\u23A2\u23A3\u23A7\u23A8\u23A9\u23AA\uFFFD\u232A∫\u2320\u23AE\u2321\u239E\u239F\u23A0\u23A4\u23A5\u23A6\u23AB\u23AC\u23AD"; // from 0xA0
    if (c >= 0xF000 && c < 0xF100)
        c -= 0xF000;
    if (font == "symbol") {
        switch (c) {
        case 0x22: return 0x2200;
        case 0x24: return 0x2203;
        case 0x27: return 0x220B;
        case 0x2A: return 0x2217;
        case 0x2D: return 0x2212;
        }
        return c < 0x40 ? c : c < 0x7F ? low[c - 0x40] : c >= 0xA0 && c < 0xFF ? high[c - 0xA0] : 0xFFFD;
    }
    if (font.find("dings") != std::string::npos) {
        for (const auto& s : wingdings)
            if (s.from == c && font == "wingdings")
                return s.to;
        return 0xFFFD;
    }
    return c;
}

void DocxReader::end_table()
{
    size_t cells = 0;
    Block b;
    b.kind = BlockKind::Table;
    b.header = table_.rows.size() > 1 && (table_.header_row || table_.header_look);
    std::vector<std::vector<Cell>> rows;
    rows.swap(table_.rows);
    table_ = TableState(); // a damaged table can end with a cell open
    // A cell that goes on is part of the one above in the same column.
    std::vector<std::pair<size_t, size_t>> above;
    for (size_t r = 0; r < rows.size() && !(!(r & 1023) && in_.stopped()); r++) {
        b.rows.emplace_back();
        for (Cell& c : rows[r]) {
            cells++;
            const size_t end = c.column + c.cell.colspan;
            if (end > 4096) {
                c.cell.colspan = 1;
                b.rows[r].push_back(std::move(c.cell));
                continue;
            }
            while (above.size() < end)
                above.push_back({SIZE_MAX, 0});
            if (c.goes_on && above[c.column].first != SIZE_MAX) {
                uint16_t& tall = b.rows[above[c.column].first][above[c.column].second].rowspan;
                tall = (uint16_t)std::min(tall + 1, 65535);
                if (!c.cell.spans.empty())
                    in_.note(kHiddenNote);
                continue;
            }
            for (size_t k = c.column; k < end; k++)
                above[k] = {r, b.rows[r].size()};
            b.rows[r].push_back(std::move(c.cell));
        }
    }
    if (cells < 2) {
        if (cells && !b.rows.empty() && !b.rows[0].empty() && !b.rows[0][0].spans.empty()) {
            Block p;
            p.spans = std::move(b.rows[0][0].spans);
            put(std::move(p));
        }
    } else {
        put(std::move(b));
    }
    put_boxes();
}

void DocxReader::open(XmlReader& x, int tag)
{
    switch (tag) {
    case Tag_Fallback:
    case Tag_sdtPr: skip(x); return;
    case Tag_rt: ruby_ = "(" + x.inner_text() + ")"; return;
    case Tag_del:
    case Tag_moveFrom:
        in_.note(L"Tracked changes were accepted");
        skip(x);
        return;
    case Tag_p:
        if (in_para_ && !join_) {
            inner_++;
            text("\n");
            return;
        }
        if (!join_) {
            spans_.clear();
            para_ = Para();
            base_ = Format();
        }
        in_para_ = true;
        if (!join_ && !normal_.empty())
            base_ = style("").format;
        start_run();
        return;
    case Tag_pPr: {
        if (!in_para_ || in_run_ || inner_) {
            skip(x);
            return;
        }
        const Para first = para_;
        read_para(x, para_);
        if (join_) { // the text goes on in the paragraph that lost its end
            const bool again = para_.joined;
            para_ = first;
            para_.joined = again;
        }
        const Style& s = style(para_.style);
        base_ = s.heading || s.quote || s.code || para_.outline >= 0 ? Format() : s.format;
        start_run();
        return;
    }
    case Tag_r:
        in_run_ = true;
        start_run();
        return;
    case Tag_rPr: {
        if (!in_run_) {
            skip(x);
            return;
        }
        Format own;
        read_format(x, own, &run_style_);
        run_ = base_;
        if (const Style* named = run_style_.empty() ? nullptr : styles_.find(run_style_))
            run_.over(named->format);
        run_.over(own);
        return;
    }
    case Tag_t: {
        std::string s = x.inner_text();
        std::replace(s.begin(), s.end(), '\n', ' ');
        text(s);
        return;
    }
    case Tag_oMath: in_.note(L"Equations became plain text"); return;
    case Tag_tab:
    case Tag_ptab: text("\t"); return;
    case Tag_cr: text("\n"); return;
    case Tag_noBreakHyphen: text("\u2011"); return;
    case Tag_br:
        if (x.get("type") == "page")
            page_break();
        else
            text("\n");
        return;
    case Tag_sym: {
        std::string s;
        const uint32_t c = symbol(lower(x.get("font")), (uint32_t)strtoul(x.get("char").c_str(), nullptr, 16));
        if (c == 0xFFFD)
            in_.note(L"Some symbols of the Wingdings fonts exist in no other. They are \uFFFD now");
        append_utf8(s, c);
        text(s);
        return;
    }
    case Tag_hyperlink: {
        const Relation* r = relations_.find(x.get("id"));
        const std::string place = x.get("anchor");
        link_ = !r ? "" : r->target;
        if (!place.empty() && link_.find('#') == std::string::npos)
            link_ += "#" + place;
        return;
    }
    case Tag_bookmarkStart: {
        const std::string name = x.get("name");
        if (boxes_.empty() && !table_.in_cell && note_id_.empty())
            in_.anchor(name);
        return;
    }
    case Tag_fldSimple: link_ = address(x.get("instr")); return;
    case Tag_fldChar: {
        const std::string type = x.get("fldCharType");
        if (type == "begin") {
            if (fields_.size() < 64)
                fields_.push_back({"", link_, false, ""});
        } else if (!fields_.empty() && type == "separate" && !fields_.back().result) {
            fields_.back().result = true;
            const std::string to = address(fields_.back().text);
            if (!to.empty())
                link_ = to;
        } else if (!fields_.empty() && type == "end") {
            link_ = fields_.back().link;
            fields_.pop_back();
        }
        return;
    }
    case Tag_instrText:
        if (!fields_.empty() && !fields_.back().result && fields_.back().text.size() < 65536)
            fields_.back().text += x.inner_text().substr(0, 65536);
        return;
    case Tag_footnoteReference:
    case Tag_endnoteReference: {
        const std::string id = (tag == Tag_footnoteReference ? "f" : "e") + x.get("id");
        const int next = (int)notes_.size() + 1;
        in_.used += 100;
        text("[" + std::to_string(remember(notes_, id, next)) + "]", kSuper);
        return;
    }
    case Tag_footnote:
    case Tag_endnote: {
        const std::string type = x.get("type");
        note_id_ = type.empty() || type == "normal" ? (tag == Tag_footnote ? "f" : "e") + x.get("id") : "";
        note_start_ = doc_.blocks.size();
        return;
    }
    case Tag_commentReference: in_.note(L"Comments were left out"); return;
    case Tag_altChunk: in_.note(L"Another document that is inside of this one was left out"); return;
    case Tag_chart:
    case Tag_relIds: in_.note(L"Charts and diagrams were left out"); return;

    case Tag_drawing:
        width_ = height_ = 0;
        alt_.clear();
        return;
    case Tag_extent:
        width_ = (float)(number(x, "cx") / 12700.0);
        height_ = (float)(number(x, "cy") / 12700.0);
        return;
    case Tag_docPr: alt_ = x.get("descr"); return;
    case Tag_blip:
        if (x.attribute("embed"))
            image(x.get("embed"));
        else if (x.attribute("link"))
            image(x.get("link"));
        return;
    case Tag_shape: {
        const std::string css = x.get("style");
        const auto points = [&](const char* name) {
            const size_t at = css.find(name);
            const float v = at == std::string::npos ? 0 : (float)atof(css.c_str() + at + strlen(name));
            const size_t unit = at == std::string::npos ? 0 : css.find_first_not_of("0123456789.", at + strlen(name));
            return css.compare(std::min(unit, css.size()), 2, "in") ? v : v * 72;
        };
        width_ = points("width:");
        height_ = points("height:");
        alt_ = x.get("alt");
        return;
    }
    case Tag_imagedata: image(x.get("id")); return;
    case Tag_rect:
        if (x.attribute("hr"))
            para_.line = 1;
        return;

    case Tag_txbxContent: {
        if (boxes_.size() >= 8) {
            skip(x);
            return;
        }
        Box b;
        outside_ += spans_.size();
        b.spans.swap(spans_);
        b.para = para_;
        b.run = run_;
        b.base = base_;
        b.link.swap(link_);
        b.fields.swap(fields_);
        std::swap(b.table, table_);
        b.inner = inner_;
        inner_ = 0;
        in_para_ = join_ = false;
        boxes_.push_back(std::move(b));
        in_run_ = false;
        return;
    }

    case Tag_tbl:
        end_joined();
        if (table_.depth++) {
            in_.note(L"Tables inside of other tables became text");
        }
        return;
    case Tag_tblPr: {
        const int level = x.depth();
        bool plain = true;
        while (inside(x, level)) {
            const int inner = tag_of(x);
            if (inner == Tag_tblStyle) {
                const std::string name = style(x.get("val")).name;
                plain = name == "table grid" || name == "normal table" || name == "table normal" || !styles_.find(x.get("val"));
            } else if (inner == Tag_tblLook && table_.depth == 1) {
                const std::string first = x.get("firstRow");
                table_.header_look = !plain && (first == "1" || first == "true" || (first.empty() && (strtoul(x.get("val").c_str(), nullptr, 16) & 0x20)));
            }
        }
        return;
    }
    case Tag_tr:
        if (table_.depth == 1) {
            table_.rows.emplace_back();
            in_.used += kCellBytes;
            table_.column = 0;
            table_.in_cell = table_.drop_row = false;
        }
        return;
    case Tag_trPr: {
        const int level = x.depth();
        while (inside(x, level)) {
            if (table_.depth != 1 || table_.rows.empty())
                continue;
            const int inner = tag_of(x);
            if (inner == Tag_tblHeader && table_.rows.size() == 1)
                table_.header_row = on(x);
            else if (inner == Tag_del)
                table_.drop_row = true;
            else if (inner == Tag_gridBefore && number(x) > 0) {
                Cell c{TableCell(), 0, false};
                c.cell.colspan = (uint16_t)std::min(number(x), 63);
                table_.column = c.cell.colspan;
                table_.rows.back().push_back(std::move(c));
            }
        }
        return;
    }
    case Tag_tc:
        if (table_.depth == 1 && !table_.rows.empty()) {
            table_.rows.back().push_back({TableCell(), table_.column, false});
            in_.used += 3 * kCellBytes;
            table_.in_cell = true;
        }
        return;
    case Tag_tcPr: {
        const int level = x.depth();
        while (inside(x, level)) {
            if (table_.depth != 1 || !table_.in_cell)
                continue;
            const int inner = tag_of(x);
            Cell& c = table_.rows.back().back();
            if (inner == Tag_gridSpan)
                c.cell.colspan = (uint16_t)std::max(1, std::min(number(x), 1000));
            else if (inner == Tag_vMerge)
                c.goes_on = x.get("val") != "restart";
        }
        return;
    }
    case Tag_sectPr: {
        Para ignored;
        read_section(x, ignored);
        return;
    }
    }
}

void DocxReader::close(int tag)
{
    switch (tag) {
    case Tag_p:
        if (!in_para_ || inner_) {
            inner_ -= inner_ > 0;
            return;
        }
        join_ = para_.joined;
        para_.joined = false;
        if (join_)
            return;
        end_paragraph();
        in_para_ = false;
        return;
    case Tag_r: in_run_ = false; return;
    case Tag_rubyBase: // how it is read
        text(ruby_);
        ruby_.clear();
        return;
    case Tag_hyperlink:
    case Tag_fldSimple: link_.clear(); return;
    case Tag_txbxContent: {
        if (boxes_.empty())
            return;
        if (table_.depth)
            end_table();
        Box& b = boxes_.back();
        spans_.swap(b.spans);
        outside_ -= spans_.size();
        para_ = b.para;
        run_ = b.run;
        base_ = b.base;
        link_.swap(b.link);
        fields_.swap(b.fields);
        std::swap(b.table, table_);
        inner_ = b.inner;
        boxes_.pop_back();
        in_para_ = in_run_ = true;
        join_ = false;
        return;
    }
    case Tag_tc:
        end_joined();
        if (table_.depth == 1 && table_.in_cell) {
            table_.column += table_.rows.back().back().cell.colspan;
            table_.in_cell = false;
        }
        return;
    case Tag_tr:
        if (table_.depth == 1 && table_.drop_row && !table_.rows.empty()) {
            table_.rows.pop_back();
            table_.in_cell = table_.drop_row = false;
        }
        return;
    case Tag_tbl:
        if (table_.depth && !--table_.depth)
            end_table();
        return;
    case Tag_footnote:
    case Tag_endnote:
        if (note_start_ < doc_.blocks.size()) {
            if (!note_id_.empty()) {
                std::vector<Block>& to = note_text_.add(note_id_);
                in_.used += (doc_.blocks.size() - note_start_) * 200;
                std::move(doc_.blocks.begin() + (ptrdiff_t)note_start_, doc_.blocks.end(), std::back_inserter(to));
            }
            cut_blocks(note_start_);
        }
        note_start_ = SIZE_MAX; // a damaged file can close another one
        return;
    }
}

void DocxReader::content(const std::string& xml)
{
    XmlReader x(xml);
    for (XmlReader::Token t; (t = next(x)) != XmlReader::End;) {
        if (t == XmlReader::Text)
            continue;
        const int tag = tag_of(x);
        if (tag < 0)
            continue;
        if (t == XmlReader::Open)
            open(x, tag);
        else
            close(tag);
    }
    if (!ended_ && x.depth() > 0)
        in_.note(L"The document is incomplete: its file ends in the middle, so the last part is missing");
    // The end of a damaged file.
    while (!boxes_.empty())
        close(Tag_txbxContent);
    if (in_para_)
        end_paragraph();
    in_para_ = join_ = in_run_ = false;
    inner_ = 0;
    if (table_.depth)
        end_table();
    fields_.clear();
    link_.clear();
    put_boxes();
}

bool DocxReader::run(const void* data, size_t size, std::wstring* error)
{
    const ZipStatus status = zip_.open(data, size);
    if (status != ZipStatus::Ok) {
        static const uint8_t old[4] = {0xD0, 0xCF, 0x11, 0xE0};
        *error = size > 4 && !memcmp(data, old, 4) ? L"The document has a password or is in the old .doc format. Save it from Word as .docx without a password" : zip_error(status);
        return false;
    }
    std::string xml;
    relations("");
    const std::string name = related("officeDocument", "word/document.xml");
    if (part(related("core-properties", "docProps/core.xml"), &xml, 1u << 20)) {
        fix_text(xml);
        XmlReader x(xml);
        while (inside(x, 0))
            if (x.is("title"))
                doc_.title = x.inner_text();
    }
    relations(name);
    const std::string notes[2] = {related("footnotes", "footnotes.xml"), related("endnotes", "endnotes.xml")};
    if (part(related("styles", "styles.xml"), &xml, kMostPart)) {
        fix_text(xml);
        styles(xml);
    }
    if (part(related("numbering", "numbering.xml"), &xml, kMostPart)) {
        fix_text(xml);
        numbering(xml);
    }
    // Two parts with the name, or two names for the part: another program would read another text.
    bool again = false;
    const ZipEntry* e = zip_.find(name, &again);
    const ZipStatus got = e && !again && zip_.agrees(*e) ? zip_.extract(*e, &xml, budget_) : ZipStatus::Damaged;
    if (got != ZipStatus::Ok) {
        *error = zip_error(got);
        return false;
    }
    budget_ -= xml.size();
    in_.used += xml.size();
    fix_text(xml);
    content(xml);
    std::string().swap(xml);

    if (!notes_.empty() && !in_.stopped()) {
        // The notes can have other notes only in damaged files.
        std::vector<const std::string*> order(notes_.size());
        for (const auto& n : notes_)
            order[(size_t)n.second - 1] = &n.first;
        const size_t end = doc_.blocks.size();
        for (const std::string& n : notes)
            if (part(n, &xml)) {
                fix_text(xml);
                relations(n);
                content(xml);
            }
        if (end < doc_.blocks.size())
            cut_blocks(end);
        bool first = true;
        for (size_t i = 0; i < order.size(); i++) {
            std::vector<Block>* t = note_text_.find(*order[i]);
            if (!t || t->empty())
                continue;
            if (first) {
                doc_.blocks.emplace_back();
                doc_.blocks.back().kind = BlockKind::Rule;
                in_.note(L"Footnotes are at the end of the document");
                first = false;
            }
            std::vector<Span>& spans = (*t)[0].spans;
            if (!spans.empty())
                spans[0].text.erase(0, std::min(spans[0].text.find_first_not_of(' '), spans[0].text.size()));
            put_label(spans, "[" + std::to_string(i + 1) + "]");
            std::move(t->begin(), t->end(), std::back_inserter(doc_.blocks));
        }
    }
    resolve_anchors(in_);
    finish_doc(doc_);
    return true;
}

} // namespace

bool read_docx(const void* data, size_t size, DocInput& in, std::wstring* error)
{
    return DocxReader(in).run(data, size, error);
}
