#include "html.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

#include "text.h"

enum : uint8_t {
    V = 1, // has no content
    B = 2, // starts a new line
    S = 4, // left out with its content
    R = 12 // the same, and its content is not HTML
};
static const char* const kNames[] = {
#define T(name, kind, style) #name,
    HTML_TAGS(T)
#undef T
};
static const uint8_t kKinds[] = {
#define T(name, kind, style) kind,
    HTML_TAGS(T)
#undef T
};
static const uint8_t kStyles[] = {
#define T(name, kind, style) style,
    HTML_TAGS(T)
#undef T
};

static bool space(char c) { return c == ' ' || c == '\n' || c == '\t' || c == '\r' || c == '\f'; }
static bool letter(char c) { return (c | 32) >= 'a' && (c | 32) <= 'z'; }

static std::string lower(std::string s)
{
    for (char& c : s)
        c = c >= 'A' && c <= 'Z' ? (char)(c | 32) : c;
    return s;
}

static bool same_name(const char* a, const char* b, size_t n) // b in lower case
{
    for (size_t i = 0; i < n; i++)
        if ((a[i] >= 'A' && a[i] <= 'Z' ? a[i] | 32 : a[i]) != b[i])
            return false;
    return true;
}

const char* read_tag(const char* p, const char* end, HtmlTag* tag)
{
    p++;
    tag->close = p < end && *p == '/';
    p += tag->close;
    if (p >= end || !letter(*p))
        return nullptr;
    tag->name = p;
    while (p < end && !space(*p) && *p != '>' && *p != '/' && *p != '<')
        p++;
    tag->name_size = (size_t)(p - tag->name);
    char name[12];
    tag->id = -1;
    if (tag->name_size < sizeof name) {
        for (size_t i = 0; i < tag->name_size; i++)
            name[i] = tag->name[i] >= 'A' && tag->name[i] <= 'Z' ? (char)(tag->name[i] | 32) : tag->name[i];
        tag->id = find_name(kNames, kHtmlTags, name, tag->name_size);
    }
    tag->attributes.clear();
    while (p < end) {
        if (space(*p) || *p == '/') {
            p++;
            continue;
        }
        if (*p == '>')
            return p + 1;
        if (*p == '<') // the end is missing, and going on would read the same again and again
            return nullptr;
        HtmlTag::Attribute a{p, 0, p, 0};
        while (p < end && !space(*p) && *p != '=' && *p != '>' && *p != '/' && *p != '<')
            p++;
        a.name_size = (size_t)(p - a.name);
        const char* q = p;
        while (q < end && space(*q))
            q++;
        if (q < end && *q == '=') {
            p = q + 1;
            while (p < end && space(*p))
                p++;
            if (p < end && (*p == '"' || *p == '\'')) {
                const char* e = (const char*)memchr(p + 1, *p, (size_t)(end - p - 1));
                if (!e)
                    return nullptr;
                a.value = p + 1;
                p = e;
                a.value_size = (size_t)(p++ - a.value);
            } else {
                a.value = p;
                while (p < end && !space(*p) && *p != '>')
                    p++;
                a.value_size = (size_t)(p - a.value);
            }
        }
        if (a.name_size && tag->attributes.size() < 64)
            tag->attributes.push_back(a);
    }
    return nullptr;
}

const HtmlTag::Attribute* HtmlTag::find(const char* attribute) const
{
    const size_t n = strlen(attribute);
    for (const Attribute& a : attributes)
        if (a.name_size == n && same_name(a.name, attribute, n))
            return &a;
    return nullptr;
}

static void append_decoded(std::string& out, const char* p, size_t n)
{
    const char* end = p + n;
    while (p < end) {
        const char* amp = (const char*)memchr(p, '&', (size_t)(end - p));
        out.append(p, amp ? amp : end);
        if (!amp)
            break;
        const size_t used = html_entity(amp, end, out);
        if (!used)
            out += '&';
        p = amp + (used ? used : 1);
    }
}

std::string HtmlTag::get(const char* attribute) const
{
    std::string out;
    if (const Attribute* a = find(attribute)) {
        const char *p = a->value, *end = p + a->value_size;
        while (p < end && space(*p))
            p++;
        while (p < end && space(end[-1]))
            end--;
        append_decoded(out, p, (size_t)(end - p));
    }
    return out;
}

float HtmlTag::points(const char* attribute) const
{
    const Attribute* a = find(attribute);
    if (!a || !a->value_size || a->value[a->value_size - 1] == '%')
        return 0;
    const double n = strtod(std::string(a->value, std::min<size_t>(a->value_size, 20)).c_str(), nullptr);
    return n > 0 && n < 20000 ? (float)(n * 0.75) : 0;
}

// The value of a property in a style attribute, in lower case.
static std::string css(const std::string& style, const char* property)
{
    const size_t n = strlen(property);
    for (size_t at = 0; (at = style.find(property, at)) != std::string::npos; at += n) {
        size_t v = at + n;
        if (at && style[at - 1] != ';' && !space(style[at - 1]))
            continue;
        while (v < style.size() && space(style[v]))
            v++;
        if (v >= style.size() || style[v] != ':')
            continue;
        v = style.find_first_not_of(" \t\r\n", v + 1);
        return v == std::string::npos ? "" : style.substr(v, style.find(';', v) - v);
    }
    return "";
}

uint8_t HtmlTag::style() const
{
    uint8_t out = id < 0 ? 0 : kStyles[id];
    if (!find("style"))
        return out;
    const std::string s = lower(get("style"));
    const std::string weight = css(s, "font-weight"), line = css(s, "text-decoration") + css(s, "text-decoration-line"), up = css(s, "vertical-align");
    if (!weight.empty())
        out = (uint8_t)((out & ~kBold) | (weight.compare(0, 4, "bold") == 0 || (weight[0] >= '6' && weight[0] <= '9' && weight.size() > 2) ? kBold : 0));
    if (css(s, "font-style").compare(0, 6, "italic") == 0)
        out |= kItalic;
    if (line.find("underline") != std::string::npos && id != Tag_a)
        out |= kUnderline;
    if (line.find("line-through") != std::string::npos)
        out |= kStrike;
    if (up.compare(0, 5, "super") == 0)
        out |= kSuper;
    if (up == "sub")
        out |= kSub;
    return out;
}

namespace {

const char* find_text(const char* p, const char* end, const char* what)
{
    const size_t n = strlen(what);
    while ((size_t)(end - p) >= n) {
        p = (const char*)memchr(p, what[0], (size_t)(end - p) - n + 1);
        if (!p)
            return nullptr;
        if (!memcmp(p, what, n))
            return p;
        p++;
    }
    return nullptr;
}

class HtmlReader {
public:
    HtmlReader(const std::string& html, DocInput& in, uint8_t align) : p_(html.data()), end_(p_ + html.size()), in_(in), doc_(in.doc) { now_.align = align; }
    uint8_t run();

private:
    // What a tag changes for its content.
    struct State {
        uint8_t style = 0, align = 0, quote = 0, heading = 0;
        uint8_t depth = 0; // open lists
        uint8_t base = 0;  // of them, the ones that are outside of the table cell
        bool pre = false;
        int link = -1;
    };
    struct Open {
        int16_t tag;
        bool page_break;
        State before;
    };
    struct List {
        bool ordered = false, fresh = false; // fresh: its item has nothing written yet
        int next = 1, number = 0;
        int8_t check = -1;
    };

    void open_tag();
    void close_tag();
    void skip_content(int id);
    void text(const char* p, const char* end);
    void add(const std::string& s);
    void add_space();
    void new_line();
    void boundary(); // a block starts or ends here
    void flush();
    bool push(int tag);
    void pop_to(size_t index);
    int find_open(int tag) const;
    bool list_start(Block& b);
    void emit(BlockKind kind);
    void page_break() { boundary(); if (!in_cell_ && !doc_.blocks.empty()) emit(BlockKind::PageBreak); }

    void start_table();
    void start_row(bool forced);
    void start_cell();
    void end_cell();
    void end_table();
    void unwrap_table();
    std::vector<Span>& target() { return in_cell_ ? cell_.spans : spans_; }

    const char *p_, *end_;
    DocInput& in_;
    Doc& doc_;
    HtmlTag tag_;
    State now_;
    std::vector<Open> open_;
    int count_[kHtmlTags] = {};
    int over_ = 0; // tags beyond the most that can be open
    std::vector<std::string> links_;
    List lists_[32];
    std::vector<Span> spans_;
    bool space_ = false;
    std::string run_, language_;

    Block table_;
    TableCell cell_;
    std::vector<uint8_t> first_th_;
    bool in_table_ = false, in_cell_ = false, cell_break_ = false, th_ = false, head_ = false, head_rows_ = false;
};

int HtmlReader::find_open(int tag) const
{
    if (!count_[tag])
        return -1;
    const bool of_table = tag == Tag_table || tag == Tag_tr || tag == Tag_td || tag == Tag_th || tag == Tag_thead || tag == Tag_tbody || tag == Tag_tfoot || tag == Tag_caption;
    for (int i = (int)open_.size() - 1; i >= 0; i--) {
        const int t = open_[(size_t)i].tag;
        if (t == tag)
            return i;
        // What is inside of a cell cannot close what is outside of it.
        if (t == Tag_table || (!of_table && (t == Tag_td || t == Tag_th)))
            return -1;
    }
    return -1;
}

bool HtmlReader::push(int tag)
{
    if (open_.size() >= 256) {
        over_++;
        return false;
    }
    open_.push_back({(int16_t)tag, false, now_});
    count_[tag]++;
    return true;
}

void HtmlReader::pop_to(size_t index)
{
    while (open_.size() > index) {
        const Open o = open_.back();
        if (o.page_break)
            page_break();
        open_.pop_back();
        count_[o.tag]--;
        now_ = o.before;
    }
}

void HtmlReader::add(const std::string& s)
{
    std::vector<Span>& to = target();
    if (cell_break_ && in_cell_ && !to.empty())
        add_text(to, "\n");
    cell_break_ = false;
    const List& l = lists_[now_.depth ? now_.depth - 1 : 0];
    if (in_cell_ && now_.depth > now_.base && l.fresh) {
        add_text(to, l.ordered ? std::to_string(l.number) + ". " : "\xE2\x80\xA2 ");
        lists_[now_.depth - 1].fresh = false;
    }
    static const std::string none;
    add_text(to, s, now_.style, now_.link < 0 ? none : links_[(size_t)now_.link]);
}

// The space between two texts. It has a style or a link only if both of them do, because "**a **b"
// is not bold in Markdown.
void HtmlReader::add_space()
{
    std::vector<Span>& to = target();
    static const std::string none;
    const std::string& link = now_.link < 0 ? none : links_[(size_t)now_.link];
    add_text(to, " ", to.back().style & now_.style, to.back().link == link ? link : none);
}

void HtmlReader::text(const char* p, const char* end)
{
    run_.clear();
    if (now_.pre) {
        append_decoded(run_, p, (size_t)(end - p));
        run_.erase(std::remove(run_.begin(), run_.end(), '\r'), run_.end());
        if (!run_.empty())
            add(run_);
        return;
    }
    const std::vector<Span>& to = target();
    bool start = to.empty() || cell_break_ || (to.back().image < 0 && !to.back().text.empty() && to.back().text.back() == '\n');
    while (p < end) {
        if (space(*p)) {
            space_ = true;
            p++;
            continue;
        }
        if (space_ && !start) {
            if (run_.empty())
                add_space();
            else
                run_ += ' ';
        }
        space_ = start = false;
        const char* word = p;
        while (p < end && !space(*p))
            p++;
        if (memchr(word, '&', (size_t)(p - word)))
            append_decoded(run_, word, (size_t)(p - word));
        else
            run_.append(word, p);
    }
    if (!run_.empty())
        add(run_);
}

void HtmlReader::new_line()
{
    space_ = false;
    add("\n");
}

void HtmlReader::boundary()
{
    if (now_.pre) {
        if (!target().empty() && !target().back().text.empty() && target().back().text.back() != '\n')
            add("\n");
        return;
    }
    flush();
}

// Puts the block in its list. False when it only adds to the item that is already there.
bool HtmlReader::list_start(Block& b)
{
    b.quote = now_.quote;
    const int depth = std::min(now_.depth - now_.base, kMaxListLevel + 1);
    if (depth <= 0)
        return true;
    List& l = lists_[now_.depth - 1];
    b.level = (uint8_t)depth;
    if (l.fresh) {
        l.fresh = false;
        Block item;
        item.kind = BlockKind::ListItem;
        item.quote = b.quote;
        item.level = (uint8_t)(depth - 1);
        item.ordered = l.ordered;
        item.number = l.ordered ? l.number : 0;
        item.check = l.check;
        if (b.kind == BlockKind::Paragraph) {
            item.spans.swap(b.spans);
            b = std::move(item);
        } else {
            doc_.blocks.push_back(std::move(item));
        }
        return true;
    }
    if (b.kind != BlockKind::Paragraph || doc_.blocks.empty())
        return true;
    Block& last = doc_.blocks.back();
    if (last.kind != BlockKind::ListItem || last.level != depth - 1)
        return true;
    add_text(last.spans, "\n\n");
    append_spans(last.spans, std::move(b.spans));
    return false;
}

void HtmlReader::flush()
{
    space_ = false;
    if (in_cell_) {
        cell_break_ = !cell_.spans.empty();
        return;
    }
    if (spans_.empty())
        return;
    Block b;
    b.spans.swap(spans_);
    b.align = now_.align;
    if (now_.pre) {
        b.kind = BlockKind::Code;
        std::string t = plain_text(b.spans);
        if (t[0] == '\n')
            t.erase(0, 1);
        while (!t.empty() && (t.back() == '\n' || t.back() == ' '))
            t.pop_back();
        if (t.empty())
            return;
        b.spans.clear();
        add_text(b.spans, t);
        b.info = language_;
        b.align = 0;
    } else if (now_.heading && now_.depth == now_.base) {
        b.kind = BlockKind::Heading;
        b.level = now_.heading;
        b.quote = now_.quote;
        doc_.blocks.push_back(std::move(b));
        return;
    }
    if (list_start(b))
        doc_.blocks.push_back(std::move(b));
}

void HtmlReader::emit(BlockKind kind)
{
    Block b;
    b.kind = kind;
    if (kind == BlockKind::PageBreak || list_start(b))
        doc_.blocks.push_back(std::move(b));
}

// ---- Tables ----

void HtmlReader::start_table()
{
    boundary();
    if (in_table_)
        unwrap_table();
    in_table_ = true;
    in_cell_ = head_ = head_rows_ = false;
    first_th_.clear();
    table_ = Block();
    table_.kind = BlockKind::Table;
}

// A table inside of another: the outer one is only there to place things on the page.
void HtmlReader::unwrap_table()
{
    end_cell();
    in_table_ = false;
    for (auto& row : table_.rows)
        for (TableCell& c : row)
            if (!c.spans.empty()) {
                Block b;
                b.spans = std::move(c.spans);
                b.quote = now_.quote;
                doc_.blocks.push_back(std::move(b));
            }
    table_.rows.clear();
    in_.note(L"Tables that contain other tables became normal text around the inner ones");
}

void HtmlReader::start_row(bool forced)
{
    end_cell();
    if (in_table_ && (!forced || table_.rows.empty())) {
        table_.rows.emplace_back();
        head_rows_ = head_rows_ || (head_ && table_.rows.size() == 1);
    }
}

void HtmlReader::start_cell()
{
    const auto number = [&](const char* name) {
        const int n = atoi(tag_.get(name).c_str());
        return (uint16_t)(n < 0 ? 1 : n == 0 ? (*name == 'r' && tag_.find(name) ? 65534 : 1) : std::min(n, *name == 'c' ? 1000 : 65534));
    };
    if (!in_table_) {
        flush();
        return;
    }
    start_row(true);
    cell_ = TableCell();
    cell_.colspan = number("colspan");
    cell_.rowspan = number("rowspan");
    cell_.align = now_.align > 2 ? 0 : now_.align;
    th_ = tag_.id == Tag_th;
    in_cell_ = true;
    cell_break_ = space_ = false;
    now_.pre = false;
    now_.heading = 0;
    now_.base = now_.depth;
}

void HtmlReader::end_cell()
{
    if (!in_cell_)
        return;
    in_cell_ = cell_break_ = space_ = false;
    if (table_.rows.size() == 1)
        first_th_.push_back(th_);
    else if (th_)
        for (Span& s : cell_.spans)
            s.style |= kBold;
    table_.rows.back().push_back(std::move(cell_));
}

void HtmlReader::end_table()
{
    end_cell();
    if (!in_table_)
        return;
    in_table_ = false;
    size_t cells = 0;
    bool tall = false;
    for (const auto& row : table_.rows)
        for (const TableCell& c : row) {
            cells++;
            tall = tall || c.rowspan > 1;
        }
    if (!cells)
        return;
    if (cells == 1) {
        for (auto& row : table_.rows)
            for (TableCell& c : row)
                spans_ = std::move(c.spans);
        flush();
        return;
    }
    table_.header = head_rows_;
    if (!head_rows_) {
        size_t th = 0, others = 0;
        for (size_t i = 0; i < first_th_.size(); i++)
            (first_th_[i] ? th : others) += first_th_[i] || !table_.rows[0][i].spans.empty();
        table_.header = th && !others && table_.rows.size() > 1;
        for (size_t i = 0; i < first_th_.size(); i++)
            if (first_th_[i] && !table_.header)
                for (Span& s : table_.rows[0][i].spans)
                    s.style |= kBold;
    }
    if (!tall)
        table_.rows.erase(std::remove_if(table_.rows.begin(), table_.rows.end(), [](const std::vector<TableCell>& r) { return r.empty(); }), table_.rows.end());
    limit_spans(table_);
    if (list_start(table_))
        doc_.blocks.push_back(std::move(table_));
    table_ = Block();
}

// ---- Tags ----

void HtmlReader::skip_content(int id)
{
    const char* from = p_;
    if (kKinds[id] == R) {
        const std::string name = kNames[id];
        while (p_ < end_ && (p_ = (const char*)memchr(p_, '<', (size_t)(end_ - p_)))) {
            if ((size_t)(end_ - p_) > name.size() + 2 && p_[1] == '/' && same_name(p_ + 2, name.data(), name.size()))
                break;
            p_++;
        }
        const char* stop = p_ ? p_ : end_;
        if (id == Tag_title && doc_.title.empty()) {
            std::string t;
            append_decoded(t, from, (size_t)(stop - from));
            for (const char c : t)
                if (!space(c))
                    doc_.title += c;
                else if (!doc_.title.empty() && doc_.title.back() != ' ')
                    doc_.title += ' ';
        }
        const char* gt = (const char*)memchr(stop, '>', (size_t)(end_ - stop));
        p_ = gt ? gt + 1 : end_;
    } else {
        int level = 1;
        HtmlTag t;
        while (p_ < end_ && level) {
            p_ = (const char*)memchr(p_, '<', (size_t)(end_ - p_));
            if (!p_) {
                p_ = end_;
                break;
            }
            const char* e = read_tag(p_, end_, &t);
            // A menu that is never closed must not take the page with it.
            if (e && id == Tag_nav && t.id == Tag_main)
                return;
            level += e && t.id == id ? (t.close ? -1 : 1) : 0;
            p_ = e ? e : p_ + 1;
        }
    }
    if (id == Tag_video || id == Tag_audio || id == Tag_iframe || id == Tag_object || id == Tag_canvas || (id == Tag_svg && p_ - from > 4000))
        in_.note(L"Videos, drawings and pages inside of the page were left out");
}

static uint8_t align_of(const std::string& s, uint8_t otherwise)
{
    const char c = s.empty() ? 0 : (char)(s[0] | 32);
    return c == 'l' || s == "start" ? 0 : c == 'c' ? 1 : c == 'r' || s == "end" ? 2 : c == 'j' ? 3 : otherwise;
}

void HtmlReader::open_tag()
{
    const int id = tag_.id;
    if (id < 0)
        return;
    const uint8_t kind = kKinds[id];
    std::string style;
    if (tag_.find("style"))
        style = lower(tag_.get("style"));
    if (kind & S) {
        skip_content(id);
        return;
    }
    if (!(kind & V) && (tag_.find("hidden") || css(style, "display").compare(0, 4, "none") == 0 || (tag_.find("role") && tag_.get("role") == "navigation"))) {
        skip_content(id);
        return;
    }
    if (const HtmlTag::Attribute* anchor = tag_.find("id")) {
        if (anchor->value_size && !in_cell_) {
            if (kind & B)
                boundary();
            in_.anchors.emplace(tag_.get("id"), (int)doc_.blocks.size());
        }
    }
    switch (id) {
    case Tag_br: new_line(); return;
    case Tag_hr:
        boundary();
        if (!in_cell_ && !now_.pre)
            emit(BlockKind::Rule);
        return;
    case Tag_img: {
        const float w = tag_.points("width"), h = tag_.points("height");
        if ((w > 0 && w <= 1.5f) || (h > 0 && h <= 1.5f)) // it only counts visits
            return;
        const std::string alt = tag_.get("alt");
        if (cell_break_ && !target().empty())
            add_text(target(), "\n");
        else if (space_ && !target().empty())
            add_space();
        space_ = cell_break_ = false;
        add_image(in_, target(), tag_.get("src"), alt, now_.style, now_.link < 0 ? "" : links_[(size_t)now_.link], w, h);
        return;
    }
    case Tag_input:
        if (now_.depth && lower(tag_.get("type")) == "checkbox")
            lists_[now_.depth - 1].check = tag_.find("checked") ? 1 : 0;
        return;
    }
    if (kind & V)
        return;

    if (kind & B) {
        boundary();
        // A paragraph cannot have other blocks inside.
        for (size_t i = open_.size(); i-- && count_[Tag_p];) {
            if (open_[i].tag == Tag_p)
                pop_to(i);
            else if (!(kKinds[open_[i].tag] & B))
                continue;
            break;
        }
    }
    int inside = -1; // closes what cannot have this inside
    switch (id) {
    case Tag_li:
        for (size_t i = open_.size(); i-- && count_[Tag_li];) {
            const int t = open_[i].tag;
            if (t == Tag_li)
                pop_to(i);
            else if (t != Tag_ul && t != Tag_ol && t != Tag_menu && t != Tag_dir && t != Tag_td && t != Tag_th)
                continue;
            break;
        }
        break;
    case Tag_dt:
    case Tag_dd:
        if ((inside = find_open(Tag_dt)) < 0)
            inside = find_open(Tag_dd);
        if (inside > find_open(Tag_dl))
            pop_to((size_t)inside);
        break;
    case Tag_tr:
    case Tag_thead:
    case Tag_tbody:
    case Tag_tfoot:
    case Tag_caption:
    case Tag_colgroup:
        end_cell();
        if (id == Tag_tr)
            for (const int part : {Tag_tbody, Tag_thead, Tag_tfoot})
                if ((inside = find_open(part)) >= 0)
                    break;
        if (inside < 0)
            inside = find_open(Tag_table);
        if (inside >= 0)
            pop_to((size_t)inside + 1);
        break;
    case Tag_td:
    case Tag_th:
        end_cell();
        if ((inside = find_open(Tag_tr)) < 0)
            inside = find_open(Tag_table);
        if (inside >= 0)
            pop_to((size_t)inside + 1);
        break;
    case Tag_h1:
        if (in_cell_)
            unwrap_table();
        break;
    }
    if (id == Tag_table)
        start_table();
    if (css(style, "break-before").compare(0, 4, "page") == 0 || css(style, "page-break-before") == "always")
        page_break();
    if (!push(id))
        return;
    if (css(style, "break-after").compare(0, 4, "page") == 0 || css(style, "page-break-after") == "always")
        open_.back().page_break = true;

    now_.style |= tag_.style();
    if (kind & B) {
        if (id != Tag_table)
            now_.align = align_of(lower(tag_.get("align")), now_.align);
        now_.align = align_of(css(style, "text-align"), now_.align);
    }
    switch (id) {
    case Tag_a:
        if (tag_.find("name") && !in_cell_)
            in_.anchors.emplace(tag_.get("name"), (int)doc_.blocks.size());
        if (tag_.find("href")) {
            links_.push_back(tag_.get("href"));
            now_.link = links_.back().empty() ? -1 : (int)links_.size() - 1;
        }
        break;
    case Tag_code:
        if (now_.pre) {
            const std::string c = tag_.get("class");
            const size_t at = c.find("language-");
            if (at != std::string::npos)
                language_ = c.substr(at + 9, c.find(' ', at) - at - 9);
        }
        break;
    case Tag_pre:
    case Tag_xmp: {
        const std::string c = tag_.get("class");
        const size_t at = c.find("language-");
        language_ = at == std::string::npos ? "" : c.substr(at + 9, c.find(' ', at) - at - 9);
        now_.pre = true;
        break;
    }
    case Tag_q: add("\xE2\x80\x9C"); break;
    case Tag_center: now_.align = 1; break;
    case Tag_blockquote:
        now_.quote = (uint8_t)std::min(now_.quote + 1, kMaxQuote);
        break;
    case Tag_h1:
    case Tag_h2:
    case Tag_h3:
    case Tag_h4:
    case Tag_h5:
    case Tag_h6:
        if (in_cell_ || now_.depth > now_.base)
            now_.style |= kBold;
        else
            now_.heading = (uint8_t)(id - Tag_h1 + 1);
        break;
    case Tag_ul:
    case Tag_ol:
    case Tag_menu:
    case Tag_dir:
        if (now_.depth < 32)
            now_.depth++;
        lists_[now_.depth - 1] = List();
        lists_[now_.depth - 1].ordered = id == Tag_ol;
        if (id == Tag_ol && tag_.find("start"))
            lists_[now_.depth - 1].next = std::max(0, std::min(atoi(tag_.get("start").c_str()), 999999999));
        break;
    case Tag_li: {
        if (now_.depth == now_.base && now_.depth < 32)
            lists_[now_.depth++] = List();
        List& l = lists_[now_.depth - 1];
        if (l.ordered && tag_.find("value"))
            l.next = std::max(0, std::min(atoi(tag_.get("value").c_str()), 999999999));
        l.number = l.next++;
        l.fresh = true;
        l.check = -1;
        break;
    }
    case Tag_thead:
    case Tag_tbody:
    case Tag_tfoot: head_ = id == Tag_thead; break;
    case Tag_tr: start_row(false); break;
    case Tag_td:
    case Tag_th: start_cell(); break;
    }
}

void HtmlReader::close_tag()
{
    int id = tag_.id;
    if (id == Tag_br)
        new_line();
    if (id < 0 || (kKinds[id] & V))
        return;
    int at = find_open(id);
    if (id >= Tag_h1 && id <= Tag_h6) // people close a heading with another number
        for (int h = Tag_h1; h <= Tag_h6 && at < 0; h++)
            at = find_open(h);
    if (at < 0) {
        over_ -= over_ > 0;
        return;
    }
    if (kKinds[id] & B)
        flush();
    if (id == Tag_q)
        add("\xE2\x80\x9D");
    if (id == Tag_td || id == Tag_th || id == Tag_tr)
        end_cell();
    // The list and the quote of a table are the ones around it.
    pop_to((size_t)at);
    if (id == Tag_table)
        end_table();
}

uint8_t HtmlReader::run()
{
    int steps = 0;
    while (p_ < end_) {
        if (!(++steps & 4095) && in_.stopped())
            return 0;
        const char* lt = (const char*)memchr(p_, '<', (size_t)(end_ - p_));
        if (lt != p_)
            text(p_, lt ? lt : end_);
        if (!lt)
            break;
        p_ = lt;
        const char next = p_ + 1 < end_ ? p_[1] : ' ';
        if (next == '!' || next == '?') {
            const bool comment = end_ - p_ > 3 && p_[2] == '-' && p_[3] == '-', data = end_ - p_ > 8 && !memcmp(p_, "<![CDATA[", 9);
            const char* e = find_text(p_ + (comment ? 4 : 2), end_, comment ? "-->" : data ? "]]>" : ">");
            p_ = e ? e + (comment || data ? 3 : 1) : end_;
            continue;
        }
        const char* e = read_tag(p_, end_, &tag_);
        if (!e) {
            text(p_, p_ + 1);
            p_++;
            continue;
        }
        p_ = e;
        if (tag_.close)
            close_tag();
        else
            open_tag();
    }
    flush();
    const uint8_t align = now_.align;
    if (in_table_) {
        flush();
        end_table();
    }
    pop_to(0);
    return align;
}

} // namespace

uint8_t read_html_piece(const std::string& html, DocInput& in, uint8_t align)
{
    return HtmlReader(html, in, align).run();
}

void read_html(const std::string& page, DocInput& in)
{
    HtmlReader(page, in, 0).run();
    resolve_anchors(in);
    finish_doc(in.doc);
}

std::string html_charset(const uint8_t* data, size_t size)
{
    const std::string head = lower(std::string((const char*)data, size < 4096 ? size : 4096));
    for (const char* key : {"charset", "encoding"}) {
        size_t at = 0;
        while ((at = head.find(key, at)) != std::string::npos) {
            at += strlen(key);
            size_t v = head.find_first_not_of(" \t\r\n", at);
            if (v == std::string::npos || head[v] != '=')
                continue;
            v = head.find_first_not_of(" \t\r\n\"'", v + 1);
            if (v == std::string::npos)
                break;
            return head.substr(v, head.find_first_of(" \t\r\n\"'/>;?", v) - v);
        }
    }
    return "";
}

// ---- Writer ----

static const char kPage[] =
    "<style>\n"
    ":root{color-scheme:light dark}\n"
    "body{max-width:46em;margin:2em auto;padding:0 1em;font:1em/1.6 system-ui,\"Segoe UI\",sans-serif;overflow-wrap:break-word}\n"
    "h1,h2,h3,h4,h5,h6{line-height:1.25;margin:1.6em 0 .6em}\n"
    "img{max-width:100%;height:auto}\n"
    "table{border-collapse:collapse;margin:1em 0;display:block;overflow-x:auto}\n"
    "td,th{border:1px solid #8886;padding:.3em .7em;vertical-align:top}\n"
    "th{background:#8882;text-align:left}\n"
    "code,pre{font-family:Consolas,monospace;font-size:.92em;background:#8882;border-radius:4px}\n"
    "code{padding:.1em .3em}\n"
    "pre{padding:.8em 1em;overflow-x:auto}\n"
    "pre code{padding:0;background:none}\n"
    "blockquote{margin:1em 0;padding-left:1em;border-left:4px solid #8886}\n"
    "hr{border:0;border-top:1px solid #8886}\n"
    "li.t{list-style:none;margin-left:-1.4em}\n"
    ".p{break-after:page}\n"
    "</style>\n";

namespace {

struct HtmlInline final : InlineSink {
    std::string& out;
    const Doc& doc;
    HtmlInline(std::string& o, const Doc& d) : out(o), doc(d) {}

    void open(uint8_t style, const Span& s) override
    {
        out += '<';
        out += style_tag(style);
        if (style == kLinkBit) {
            out += " href=\"";
            append_xml(out, s.link, true);
            out += '"';
        }
        out += '>';
    }
    void close(uint8_t style) override
    {
        out += "</";
        out += style_tag(style);
        out += '>';
    }
    void text(const Span& s) override
    {
        if (s.image >= 0 && (size_t)s.image < doc.images.size()) {
            const DocImage& i = doc.images[(size_t)s.image];
            out += "<img src=\"data:";
            append_xml(out, i.mime, true);
            out += ";base64,";
            append_base64(out, i.data.data(), i.data.size());
            out += "\" alt=\"";
            append_xml(out, s.text, true);
            out += '"';
            if (i.width > 0)
                cat(out, {" width=\"", (int)(i.width / 0.75f + 0.5f), "\""});
            if (i.height > 0 && i.width <= 0)
                cat(out, {" height=\"", (int)(i.height / 0.75f + 0.5f), "\""});
            out += '>';
            return;
        }
        size_t at = 0;
        while (at < s.text.size()) {
            const size_t nl = std::min(s.text.find('\n', at), s.text.size());
            append_xml(out, s.text.data() + at, nl - at);
            at = nl;
            if (at < s.text.size()) {
                out += "<br>\n";
                at++;
            }
        }
    }
};

} // namespace

static void align_attribute(std::string& out, uint8_t align)
{
    static const char* const names[] = {"", "center", "right", "justify"};
    if (align && align < 4)
        cat(out, {" style=\"text-align:", names[align], "\""});
}

std::string write_html(const Doc& doc)
{
    std::string out = "<!DOCTYPE html>\n<html>\n<head>\n<meta charset=\"utf-8\">\n<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">\n<title>";
    append_xml(out, doc.title);
    out += "</title>\n";
    out += kPage;
    out += "</head>\n<body>\n";
    HtmlInline sink(out, doc);
    const std::vector<std::string> names = heading_names(doc);
    Nesting nest;
    const auto opened = [&](const Nesting::Level& l) { out += l.quote ? "<blockquote>\n" : ""; };
    const auto closed = [&](const Nesting::Level& l) { out += l.quote ? "</blockquote>\n" : l.ordered ? "</li>\n</ol>\n" : "</li>\n</ul>\n"; };
    for (size_t n = 0; n < doc.blocks.size(); n++) {
        const Block& b = doc.blocks[n];
        const bool same = nest.move_to(b, opened, closed);
        switch (b.kind) {
        case BlockKind::ListItem:
            if (same) {
                out += "</li>\n";
                nest.levels.back().number = b.number;
            } else {
                if (b.ordered && b.number != 1)
                    cat(out, {"<ol start=\"", b.number, "\">\n"});
                else
                    out += b.ordered ? "<ol>\n" : "<ul>\n";
                nest.levels.push_back({false, b.ordered, b.level, b.number, 0, 0});
            }
            out += b.check < 0 ? "<li>" : b.check ? "<li class=\"t\"><input type=\"checkbox\" disabled checked> " : "<li class=\"t\"><input type=\"checkbox\" disabled> ";
            walk_spans(b.spans, sink);
            break;
        case BlockKind::Heading: {
            const std::string tag = "h" + std::to_string(std::max(1, std::min<int>(b.level, 6)));
            cat(out, {"<", tag});
            if (!names[n].empty()) {
                out += " id=\"";
                append_xml(out, names[n], true);
                out += '"';
            }
            align_attribute(out, b.align);
            out += '>';
            walk_spans(b.spans, sink);
            out += "</" + tag + ">\n";
            break;
        }
        case BlockKind::Code:
            out += "<pre><code";
            if (!b.info.empty()) {
                out += " class=\"language-";
                append_xml(out, b.info.substr(0, b.info.find(' ')), true);
                out += '"';
            }
            out += '>';
            append_xml(out, plain_text(b.spans));
            out += "\n</code></pre>\n";
            break;
        case BlockKind::Rule: out += "<hr>\n"; break;
        case BlockKind::PageBreak: out += "<div class=\"p\" style=\"break-after:page\"></div>\n"; break;
        case BlockKind::Table: {
            out += "<table>\n";
            size_t r = 0;
            for (const auto& row : b.rows) {
                const bool head = b.header && r == 0;
                out += head ? "<thead>\n<tr>" : r == (size_t)b.header ? "<tbody>\n<tr>" : "<tr>";
                for (const TableCell& c : row) {
                    out += head ? "<th" : "<td";
                    if (c.colspan > 1)
                        cat(out, {" colspan=\"", c.colspan, "\""});
                    if (c.rowspan > 1)
                        cat(out, {" rowspan=\"", c.rowspan, "\""});
                    align_attribute(out, c.align);
                    out += '>';
                    walk_spans(c.spans, sink);
                    out += head ? "</th>" : "</td>";
                }
                out += head ? "</tr>\n</thead>\n" : "</tr>\n";
                r++;
            }
            out += r > (size_t)b.header ? "</tbody>\n</table>\n" : "</table>\n";
            break;
        }
        default:
            out += "<p";
            align_attribute(out, b.align);
            out += '>';
            walk_spans(b.spans, sink);
            out += "</p>\n";
        }
    }
    while (!nest.levels.empty()) {
        closed(nest.levels.back());
        nest.levels.pop_back();
    }
    out += "</body>\n</html>\n";
    return out;
}
