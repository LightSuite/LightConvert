#include <algorithm>
#include <cstdlib>
#include <cstring>

#include "docx.h"
#include "text.h"
#include "xml.h"
#include "zip.h"

// The elements that matter, in order.
#define DOCX_TAGS(T) \
    T(Fallback) T(abstractNum) T(abstractNumId) T(altChunk) T(b) T(basedOn) T(blip) T(bookmarkStart) T(bottom) T(br) T(chart) T(commentReference) T(cr) T(del) T(docPr) \
    T(drawing) T(dstrike) T(endnote) T(endnoteReference) T(extent) T(fldChar) T(fldSimple) T(footerReference) T(footnote) T(footnoteReference) T(gridBefore) T(gridSpan) \
    T(headerReference) T(hyperlink) T(i) T(ilvl) T(imagedata) T(ind) T(instrText) T(jc) T(left) T(lvl) T(lvlOverride) T(lvlText) T(moveFrom) T(name) \
    T(noBreakHyphen) T(num) T(numFmt) T(numId) T(numPr) T(numStyleLink) T(oMath) T(outlineLvl) T(p) T(pBdr) T(pPr) T(pPrChange) T(pStyle) T(pageBreakBefore) \
    T(r) T(rFonts) T(rPr) T(rPrChange) T(rStyle) T(rect) T(relIds) T(rt) T(sdtPr) T(sectPr) T(shape) T(start) T(startOverride) T(strike) T(style) T(sym) \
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

// Styles of the text: which ones say something, and what.
struct Format {
    uint8_t set = 0, on = 0;
    bool hidden = false;
    void put(uint8_t bit, bool value)
    {
        set |= bit;
        on = (uint8_t)(value ? on | bit : on & ~bit);
    }
    void over(const Format& f)
    {
        set |= f.set;
        on = (uint8_t)((on & ~f.set) | (f.on & f.set));
        hidden = hidden || f.hidden;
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

enum Numbers : uint8_t { Decimal, Bullet, NoNumber, Letters, Capitals, Roman, BigRoman };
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
        const auto i = index.emplace(id, (int)items.size());
        if (i.second)
            items.emplace_back();
        return items[(size_t)i.first->second];
    }
};

struct Relation {
    std::string target;
    bool external = false;
};

struct Cell {
    TableCell cell;
    size_t column;
    bool goes_on; // joined to the one above
};

class DocxReader {
public:
    DocxReader(DocInput& in) : in_(in), doc_(in.doc) {}
    bool run(const void* data, size_t size, std::wstring* error);

private:
    bool part(const std::string& name, std::string* out, uint64_t limit = 256u << 20);
    void relations(const std::string& part_name);
    void styles(const std::string& xml);
    void numbering(const std::string& xml);
    void content(const std::string& xml);
    void open(XmlReader& x, int tag);
    void close(int tag);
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
    std::string number_of(const std::string& num, int level, const Level** found, int* value);
    std::string address(const std::string& instruction) const;
    std::vector<Block>& target() { return boxes_.empty() ? doc_.blocks : later_; }

    DocInput& in_;
    Doc& doc_;
    ZipReader zip_;
    uint64_t budget_ = 768u << 20; // what the whole file can expand to
    std::string folder_ = "word/";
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
    };
    std::vector<Field> fields_;

    struct Box { // a text box is in the middle of a paragraph of the page
        std::vector<Span> spans;
        Para para;
        Format run, base;
        std::string link;
        std::vector<Field> fields;
        int inner = 0;
    };
    std::vector<Box> boxes_;
    std::vector<Block> later_; // text boxes go after their paragraph

    int tables_ = 0;
    std::vector<std::vector<Cell>> rows_;
    size_t column_ = 0;
    bool in_cell_ = false, header_row_ = false, header_look_ = false, drop_row_ = false;

    float width_ = 0, height_ = 0;
    std::string alt_;
    Names notes_; // "f2" or "e2" to its number
    int notes_kind_ = 0;
    size_t note_start_ = 0;
    Named<std::vector<Block>> note_text_;
    std::string note_id_;
};

bool DocxReader::part(const std::string& name, std::string* out, uint64_t limit)
{
    const ZipEntry* e = zip_.find(name);
    if (!e || zip_.extract(*e, out, std::min(limit, budget_)) != ZipStatus::Ok)
        return false;
    budget_ -= out->size();
    return true;
}

// Some files have wrong characters, and all the text of a Doc must be good.
void fix_text(std::string& s)
{
    const uint8_t* d = (const uint8_t*)s.data();
    const bool wide = s.size() > 1 && ((d[0] == 0xFF && d[1] == 0xFE) || (d[0] == 0xFE && d[1] == 0xFF));
    s = decode_text(d, s.size(), wide ? Encoding::Auto : Encoding::Utf8);
}

void DocxReader::relations(const std::string& part_name)
{
    relations_ = Named<Relation>();
    std::string xml;
    if (!part(folder_ + "_rels/" + part_name + ".rels", &xml, 64u << 20))
        return;
    fix_text(xml);
    XmlReader x(xml);
    for (XmlReader::Token t; (t = x.next()) != XmlReader::End;)
        if (t == XmlReader::Open && x.is("Relationship"))
            relations_.add(x.get("Id")) = {x.get("Target"), x.get("TargetMode") == "External"};
}

const Style& DocxReader::style(const std::string& id)
{
    static const Style none;
    const Style* s = styles_.find(id);
    if (!s)
        s = styles_.find(normal_);
    return s ? *s : none;
}

void DocxReader::read_format(XmlReader& x, Format& f, std::string* style_id)
{
    const int level = x.depth();
    for (XmlReader::Token t; (t = x.next()) != XmlReader::End;) {
        if (t == XmlReader::Close && x.depth() < level)
            return;
        if (t != XmlReader::Open)
            continue;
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
        case Tag_vanish: f.hidden = on(x); break;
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
        case Tag_rPrChange: x.skip(); break;
        }
    }
}

void DocxReader::read_section(XmlReader& x, Para& p)
{
    const int level = x.depth();
    p.section = true;
    for (XmlReader::Token t; (t = x.next()) != XmlReader::End;) {
        if (t == XmlReader::Close && x.depth() < level)
            return;
        if (t != XmlReader::Open)
            continue;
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
    for (XmlReader::Token t; (t = x.next()) != XmlReader::End;) {
        if (t == XmlReader::Close && x.depth() < level)
            return;
        if (t != XmlReader::Open)
            continue;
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
            while ((t = x.next()) != XmlReader::End && !(t == XmlReader::Close && x.depth() < inner)) {
                if (t != XmlReader::Open)
                    continue;
                const int tag = tag_of(x);
                p.joined = p.joined || tag == Tag_del || tag == Tag_moveFrom;
                if (tag == Tag_rPrChange)
                    x.skip();
            }
            break;
        }
        case Tag_sectPr: read_section(x, p); break;
        case Tag_tabs:
        case Tag_pPrChange: x.skip(); break;
        }
    }
}

void DocxReader::styles(const std::string& xml)
{
    XmlReader x(xml);
    Style* s = nullptr;
    for (XmlReader::Token t; (t = x.next()) != XmlReader::End;) {
        if (t != XmlReader::Open)
            continue;
        switch (tag_of(x)) {
        case Tag_style: {
            const std::string id = x.get("styleId");
            s = &styles_.add(id);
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
            if (!name.compare(0, 8, "heading ") && name.size() == 9)
                r.heading = name[8] - '0';
            if (name == "title")
                r.heading = 1;
            r.title = name == "title";
            if (name == "code" || has("code ") || has(" code") || has("source code") || has("sourcecode") || has("preformatted") || has("verbatim") || name == "macro text")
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
    for (XmlReader::Token t; (t = x.next()) != XmlReader::End;) {
        if (t != XmlReader::Open)
            continue;
        switch (tag_of(x)) {
        case Tag_abstractNum:
            a = &abstracts_.add(x.get("abstractNumId"));
            n = nullptr;
            l = nullptr;
            break;
        case Tag_num:
            n = &nums_.add(x.get("numId"));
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
        case Tag_lvl: l = a ? &a->levels[std::max(0, std::min(number(x, "ilvl"), 8))] : nullptr; break;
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
                l->format = f == "bullet" ? Bullet : f == "none" ? NoNumber : f == "lowerLetter" ? Letters : f == "upperLetter" ? Capitals : f == "lowerRoman" ? Roman : f == "upperRoman" ? BigRoman : Decimal;
            }
            break;
        case Tag_lvlText:
            if (l)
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
    const int first = own.start[level] >= 0 ? own.start[level] : list.levels[level].start;
    if ((own.start[level] >= 0 && !own.started[level]) || !list.used[level])
        list.count[level] = first;
    else if (list.count[level] < 1000000000)
        list.count[level]++;
    own.started[level] = list.used[level] = true;
    for (int i = level + 1; i < 9; i++)
        list.used[i] = false;
    *value = list.count[level];
    *found = &list.levels[level];
    std::string out;
    const std::string& t = list.levels[level].text;
    for (size_t i = 0; i < t.size(); i++)
        if (t[i] == '%' && i + 1 < t.size() && t[i + 1] >= '1' && t[i + 1] <= '9') {
            const int k = t[++i] - '1';
            out += in_format(list.used[k] ? list.count[k] : list.levels[k].start, list.levels[k].format);
        } else {
            out += t[i];
        }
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
    if (!in_para_ || s.empty() || run_.hidden)
        return;
    for (const Field& f : fields_)
        if (!f.result)
            return;
    uint8_t bits = run_.on;
    if (!link_.empty())
        bits &= (uint8_t)~kUnderline;
    add_text(spans_, s, (uint8_t)(bits | extra), link_);
}

void DocxReader::put(Block&& b)
{
    target().push_back(std::move(b));
}

void DocxReader::end_paragraph()
{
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

    if (in_cell_ && boxes_.empty()) {
        std::vector<Span>& to = rows_.back().back().cell.spans;
        if (blank && to.empty())
            return;
        if (!to.empty())
            add_text(to, "\n");
        else if (para_.align >= 0 || s.para.align >= 0)
            rows_.back().back().cell.align = (uint8_t)((para_.align >= 0 ? para_.align : s.para.align) % 3);
        if (item && !blank)
            add_text(to, look->format == Bullet ? "\u2022 " : label + " ");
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
                spans.insert(spans.begin(), Span{label + " ", 0, std::string(), -1});
            bool bold = true;
            for (const Span& sp : spans)
                bold = bold && (sp.style & kBold || sp.text.find_first_not_of(' ') == std::string::npos || (&sp == &spans[0] && look));
            for (Span& sp : spans)
                sp.style &= (uint8_t)(bold ? ~kBold : 0xFF);
            if (s.title && doc_.title.empty())
                doc_.title = plain_text(spans);
            items_ = 0;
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
    if (boxes_.empty() && !later_.empty()) {
        for (Block& l : later_)
            doc_.blocks.push_back(std::move(l));
        later_.clear();
    }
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
    if (in_cell_ && boxes_.empty()) {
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
    const uint8_t bits = run_.on & (uint8_t)~kUnderline;
    if (r->external) {
        add_image(in_, spans_, r->target, alt_, bits, link_);
        return;
    }
    std::string path = r->target;
    if (!path.empty() && path[0] == '/')
        path.erase(0, 1);
    else
        path = folder_ + path;
    for (size_t up; (up = path.find("/../")) != std::string::npos;) {
        const size_t from = up ? path.rfind('/', up - 1) : std::string::npos;
        path.erase(from == std::string::npos ? 0 : from + 1, up + 4 - (from == std::string::npos ? 0 : from + 1));
    }
    const std::string key = path + "\n" + std::to_string((int)width_) + "x" + std::to_string((int)height_);
    const auto known = in_.images.find(key);
    int index = -1;
    if (known != in_.images.end()) {
        index = known->second;
    } else {
        std::string data;
        if (part(path, &data, 128u << 20))
            index = add_image_data(doc_, std::vector<uint8_t>(data.begin(), data.end()), width_, height_);
        in_.images[key] = index;
    }
    if (index < 0) {
        in_.note(L"Some images are in a format of Windows drawings (EMF, WMF) or damaged, and were left out");
        text(alt_);
        return;
    }
    Span s;
    s.text = alt_;
    s.style = bits;
    s.link = link_;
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
    return out;
}

uint32_t symbol(const std::string& font, uint32_t c)
{
    static const struct { uint8_t from; uint16_t to; } wingdings[] = {{0x4A, 0x263A}, {0x4C, 0x2639}, {0x6C, 0x25CF}, {0x6E, 0x25A0}, {0x6F, 0x2610}, {0x71, 0x2610}, {0x76, 0x2756}, {0x9F, 0x2022}, {0xA7, 0x25AA}, {0xA8, 0x2610}, {0xAB, 0x2605}, {0xD8, 0x27A2},
                                                                      {0xDF, 0x2190}, {0xE0, 0x2192}, {0xE1, 0x2191}, {0xE2, 0x2193}, {0xE8, 0x2794}, {0xF0, 0x21E8}, {0xFB, 0x2717}, {0xFC, 0x2713}, {0xFD, 0x2612}, {0xFE, 0x2611}},
                                                      greek[] = {{0xA3, 0x2264}, {0xA5, 0x221E}, {0xAC, 0x2190}, {0xAE, 0x2192}, {0xB0, 0x00B0}, {0xB1, 0x00B1}, {0xB3, 0x2265}, {0xB4, 0x00D7}, {0xB7, 0x2022}, {0xB8, 0x00F7}, {0xB9, 0x2260}, {0xBB, 0x2248}, {0xD6, 0x221A}, {0xE5, 0x2211}, {0xF2, 0x222B}};
    static const uint16_t letters[] = {0x3B1, 0x3B2, 0x3C7, 0x3B4, 0x3B5, 0x3C6, 0x3B3, 0x3B7, 0x3B9, 0x3D5, 0x3BA, 0x3BB, 0x3BC, 0x3BD, 0x3BF, 0x3C0, 0x3B8, 0x3C1, 0x3C3, 0x3C4, 0x3C5, 0x3D6, 0x3C9, 0x3BE, 0x3C8, 0x3B6};
    if (c >= 0xF000 && c < 0xF100)
        c -= 0xF000;
    if (font == "symbol") {
        for (const auto& s : greek)
            if (s.from == c)
                return s.to;
        if (c >= 'a' && c <= 'z')
            return letters[c - 'a'];
        if (c >= 'A' && c <= 'Z')
            return letters[c - 'A'] - 32u;
        return c < 128 ? c : 0xFFFD;
    }
    if (font.compare(0, 9, "wingdings") == 0) {
        for (const auto& s : wingdings)
            if (s.from == c)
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
    b.header = rows_.size() > 1 && (header_row_ || header_look_);
    // A cell that goes on is part of the one above in the same column.
    std::vector<std::pair<size_t, size_t>> above;
    for (size_t r = 0; r < rows_.size(); r++) {
        b.rows.emplace_back();
        for (Cell& c : rows_[r]) {
            cells++;
            const size_t end = c.column + c.cell.colspan;
            if (end > 4096)
                break;
            if (above.size() < end)
                above.resize(end, {SIZE_MAX, 0});
            if (c.goes_on && above[c.column].first != SIZE_MAX) {
                b.rows[above[c.column].first][above[c.column].second].rowspan++;
                continue;
            }
            for (size_t k = c.column; k < end; k++)
                above[k] = {r, b.rows[r].size()};
            b.rows[r].push_back(std::move(c.cell));
        }
    }
    rows_.clear();
    in_cell_ = false; // a damaged table can end with a cell open
    if (cells < 2) {
        if (cells && !b.rows.empty() && !b.rows[0].empty() && !b.rows[0][0].spans.empty()) {
            Block p;
            p.spans = std::move(b.rows[0][0].spans);
            put(std::move(p));
        }
        return;
    }
    limit_spans(b);
    put(std::move(b));
}

void DocxReader::open(XmlReader& x, int tag)
{
    switch (tag) {
    case Tag_Fallback:
    case Tag_sdtPr:
    case Tag_rt: x.skip(); return;
    case Tag_del:
    case Tag_moveFrom:
        in_.note(L"Tracked changes were accepted");
        x.skip();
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
            x.skip();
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
            x.skip();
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
    case Tag_t: text(x.inner_text()); return;
    case Tag_oMath: in_.note(L"Equations became plain text"); return;
    case Tag_tab: text("\t"); return;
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
        append_utf8(s, symbol(lower(x.get("font")), (uint32_t)strtoul(x.get("char").c_str(), nullptr, 16)));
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
        if (boxes_.empty() && !in_cell_)
            in_.anchors.emplace(name, (int)doc_.blocks.size());
        return;
    }
    case Tag_fldSimple: link_ = address(x.get("instr")); return;
    case Tag_fldChar: {
        const std::string type = x.get("fldCharType");
        if (type == "begin") {
            if (fields_.size() < 64)
                fields_.push_back({"", link_});
        } else if (!fields_.empty() && type == "separate") {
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
            fields_.back().text += x.inner_text();
        return;
    case Tag_footnoteReference:
    case Tag_endnoteReference: {
        const std::string id = (tag == Tag_footnoteReference ? "f" : "e") + x.get("id");
        const int next = (int)notes_.size() + 1;
        text("[" + std::to_string(notes_.emplace(id, next).first->second) + "]", kSuper);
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
            x.skip();
            return;
        }
        Box b;
        b.spans.swap(spans_);
        b.para = para_;
        b.run = run_;
        b.base = base_;
        b.link.swap(link_);
        b.fields.swap(fields_);
        b.inner = inner_;
        inner_ = 0;
        in_para_ = join_ = false;
        boxes_.push_back(std::move(b));
        in_run_ = false;
        return;
    }

    case Tag_tbl:
        end_joined();
        if (!tables_++) {
            rows_.clear();
            header_row_ = header_look_ = in_cell_ = false;
        } else {
            in_.note(L"Tables inside of other tables became text");
        }
        return;
    case Tag_tblPr: {
        const int level = x.depth();
        bool plain = true;
        for (XmlReader::Token t; (t = x.next()) != XmlReader::End && !(t == XmlReader::Close && x.depth() < level);) {
            if (t != XmlReader::Open)
                continue;
            const int inner = tag_of(x);
            if (inner == Tag_tblStyle) {
                const std::string name = style(x.get("val")).name;
                plain = name == "table grid" || name == "normal table" || name == "table normal" || !styles_.find(x.get("val"));
            } else if (inner == Tag_tblLook && tables_ == 1) {
                const std::string first = x.get("firstRow");
                header_look_ = !plain && (first == "1" || first == "true" || (first.empty() && (strtoul(x.get("val").c_str(), nullptr, 16) & 0x20)));
            }
        }
        return;
    }
    case Tag_tr:
        if (tables_ == 1) {
            rows_.emplace_back();
            column_ = 0;
            in_cell_ = drop_row_ = false;
        }
        return;
    case Tag_trPr: {
        const int level = x.depth();
        for (XmlReader::Token t; (t = x.next()) != XmlReader::End && !(t == XmlReader::Close && x.depth() < level);) {
            if (t != XmlReader::Open || tables_ != 1 || rows_.empty())
                continue;
            const int inner = tag_of(x);
            if (inner == Tag_tblHeader && rows_.size() == 1)
                header_row_ = on(x);
            else if (inner == Tag_del)
                drop_row_ = true;
            else if (inner == Tag_gridBefore && number(x) > 0) {
                Cell c{TableCell(), 0, false};
                c.cell.colspan = (uint16_t)std::min(number(x), 63);
                column_ = c.cell.colspan;
                rows_.back().push_back(std::move(c));
            }
        }
        return;
    }
    case Tag_tc:
        if (tables_ == 1 && !rows_.empty()) {
            rows_.back().push_back({TableCell(), column_, false});
            in_cell_ = true;
        }
        return;
    case Tag_tcPr: {
        const int level = x.depth();
        for (XmlReader::Token t; (t = x.next()) != XmlReader::End && !(t == XmlReader::Close && x.depth() < level);) {
            if (t != XmlReader::Open || tables_ != 1 || !in_cell_)
                continue;
            const int inner = tag_of(x);
            Cell& c = rows_.back().back();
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
    case Tag_hyperlink:
    case Tag_fldSimple: link_.clear(); return;
    case Tag_txbxContent: {
        if (boxes_.empty())
            return;
        Box& b = boxes_.back();
        spans_.swap(b.spans);
        para_ = b.para;
        run_ = b.run;
        base_ = b.base;
        link_.swap(b.link);
        fields_.swap(b.fields);
        inner_ = b.inner;
        boxes_.pop_back();
        in_para_ = in_run_ = true;
        join_ = false;
        return;
    }
    case Tag_tc:
        end_joined();
        if (tables_ == 1 && in_cell_) {
            column_ += rows_.back().back().cell.colspan;
            in_cell_ = false;
        }
        return;
    case Tag_tr:
        if (tables_ == 1 && drop_row_ && !rows_.empty()) {
            rows_.pop_back();
            in_cell_ = drop_row_ = false;
        }
        return;
    case Tag_tbl:
        if (tables_ && !--tables_)
            end_table();
        return;
    case Tag_footnote:
    case Tag_endnote:
        if (note_start_ < doc_.blocks.size()) {
            if (!note_id_.empty()) {
                std::vector<Block>& to = note_text_.add(note_id_);
                std::move(doc_.blocks.begin() + (ptrdiff_t)note_start_, doc_.blocks.end(), std::back_inserter(to));
            }
            doc_.blocks.resize(note_start_);
        }
        return;
    }
}

void DocxReader::content(const std::string& xml)
{
    XmlReader x(xml);
    int steps = 0;
    for (XmlReader::Token t; (t = x.next()) != XmlReader::End;) {
        if (!(++steps & 4095) && in_.stopped())
            return;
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
    // The end of a damaged file.
    while (!boxes_.empty())
        close(Tag_txbxContent);
    if (in_para_)
        end_paragraph();
    in_para_ = join_ = in_run_ = false;
    inner_ = 0;
    in_cell_ = false;
    if (tables_) {
        tables_ = 0;
        end_table();
    }
    fields_.clear();
    link_.clear();
    std::move(later_.begin(), later_.end(), std::back_inserter(doc_.blocks));
    later_.clear();
}

bool DocxReader::run(const void* data, size_t size, std::wstring* error)
{
    const ZipStatus status = zip_.open(data, size);
    if (status != ZipStatus::Ok) {
        static const uint8_t old[4] = {0xD0, 0xCF, 0x11, 0xE0};
        *error = size > 4 && !memcmp(data, old, 4) ? L"The document has a password or is in the old .doc format. Save it from Word as .docx without a password" : zip_error(status);
        return false;
    }
    std::string xml, name = "word/document.xml";
    if (part("_rels/.rels", &xml, 1u << 20)) {
        XmlReader x(xml);
        for (XmlReader::Token t; (t = x.next()) != XmlReader::End;)
            if (t == XmlReader::Open && x.is("Relationship")) {
                const std::string type = x.get("Type"), target = x.get("Target");
                if (type.size() > 15 && !type.compare(type.size() - 15, 15, "/officeDocument") && !target.empty())
                    name = target.substr(target[0] == '/');
            }
    }
    const size_t slash = name.rfind('/');
    folder_ = slash == std::string::npos ? "" : name.substr(0, slash + 1);
    if (part("docProps/core.xml", &xml, 1u << 20)) {
        fix_text(xml);
        XmlReader x(xml);
        for (XmlReader::Token t; (t = x.next()) != XmlReader::End;)
            if (t == XmlReader::Open && x.is("title"))
                doc_.title = x.inner_text();
    }
    if (part(folder_ + "styles.xml", &xml, 64u << 20)) {
        fix_text(xml);
        styles(xml);
    }
    if (part(folder_ + "numbering.xml", &xml, 64u << 20)) {
        fix_text(xml);
        numbering(xml);
    }
    relations(name.substr(folder_.size()));
    const ZipEntry* e = zip_.find(name);
    const ZipStatus got = e ? zip_.extract(*e, &xml, budget_) : ZipStatus::Damaged;
    if (got != ZipStatus::Ok) {
        *error = zip_error(got);
        return false;
    }
    budget_ -= xml.size();
    fix_text(xml);
    content(xml);

    if (!notes_.empty() && !in_.stopped()) {
        // The notes can have other notes only in damaged files.
        const Names wanted = notes_;
        const size_t end = doc_.blocks.size();
        const Names anchors = in_.anchors;
        for (const char* kind : {"footnotes.xml", "endnotes.xml"})
            if (part(folder_ + kind, &xml, 64u << 20)) {
                fix_text(xml);
                relations(kind);
                content(xml);
            }
        in_.anchors = anchors;
        doc_.blocks.resize(end);
        std::vector<const std::string*> order(wanted.size());
        for (const auto& n : wanted)
            order[(size_t)n.second - 1] = &n.first;
        bool first = true;
        for (size_t i = 0; i < order.size(); i++) {
            std::vector<Block>* t = note_text_.find(*order[i]);
            if (!t || t->empty())
                continue;
            if (first) {
                doc_.blocks.emplace_back();
                doc_.blocks.back().kind = BlockKind::Rule;
                first = false;
            }
            std::vector<Span>& spans = (*t)[0].spans;
            if (!spans.empty())
                spans[0].text.erase(0, std::min(spans[0].text.find_first_not_of(' '), spans[0].text.size()));
            spans.insert(spans.begin(), Span{"[" + std::to_string(i + 1) + "] ", 0, std::string(), -1});
            std::move(t->begin(), t->end(), std::back_inserter(doc_.blocks));
        }
        in_.note(L"Footnotes are at the end of the document");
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
