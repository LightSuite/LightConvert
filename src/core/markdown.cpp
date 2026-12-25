#include "markdown.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

#include "html.h"
#include "text.h"

static bool space(char c) { return c == ' ' || c == '\t' || c == '\n'; }
static bool digit(char c) { return c >= '0' && c <= '9'; }
static bool alnum(char c) { return digit(c) || ((c | 32) >= 'a' && (c | 32) <= 'z'); }
static bool punctuation(char c) { return c > 32 && c < 127 && !alnum(c); }

namespace {

// ---- Text of one block ----

struct Links {
    Names names; // to the position in url
    std::vector<std::string> url;
    mutable std::vector<int> image; // of each url, when it was used for one
};

std::string link_label(const char* s, size_t n)
{
    std::string out;
    for (size_t i = 0; i < n; i++)
        if (!space(s[i]))
            out += s[i] >= 'A' && s[i] <= 'Z' ? (char)(s[i] | 32) : s[i];
        else if (!out.empty() && out.back() != ' ')
            out += ' ';
    while (!out.empty() && out.back() == ' ')
        out.pop_back();
    return out;
}

const char* skip_space(const char* p, const char* end)
{
    while (p < end && space(*p))
        p++;
    return p;
}

// Removes the backslashes and decodes the entities.
std::string unescape(const char* p, const char* end)
{
    std::string out;
    while (p < end) {
        if (*p == '\\' && p + 1 < end && punctuation(p[1])) {
            out += p[1];
            p += 2;
            continue;
        }
        const size_t n = *p == '&' ? html_entity(p, end, out, true) : 0;
        if (!n)
            out += *p;
        p += n ? n : 1;
    }
    return out;
}

// The address of a link. Returns what follows it, or nullptr.
const char* read_destination(const char* p, const char* end, std::string* url)
{
    const char* from = p;
    if (p < end && *p == '<') {
        for (p++; p < end && *p != '>'; p++) {
            if (*p == '\n' || *p == '<')
                return nullptr;
            p += *p == '\\' && p + 1 < end;
        }
        if (p >= end)
            return nullptr;
        *url = unescape(from + 1, p);
        return p + 1;
    }
    int depth = 0;
    for (; p < end && !space(*p); p++) {
        if (*p == '\\' && p + 1 < end && punctuation(p[1]))
            p++;
        else if (*p == '(' && ++depth > 32)
            return nullptr;
        else if (*p == ')' && --depth < 0)
            break;
    }
    *url = unescape(from, p);
    return p;
}

const char* read_title(const char* p, const char* end)
{
    const char close = *p == '(' ? ')' : *p;
    for (p++; p < end; p++) {
        if (*p == '\\' && p + 1 < end)
            p++;
        else if (*p == close)
            return p + 1;
        else if (*p == '(' && close == ')')
            return nullptr;
    }
    return nullptr;
}

class Inline {
public:
    Inline(DocInput& in, const Links& links) : in_(in), links_(links) {}
    void parse(const std::string& s, std::vector<Span>& out);

private:
    enum Kind : uint8_t { Text, Address, Run, Toggle, LinkOpen, LinkClose, Image, Nothing }; // Address: text with a link of its own
    struct Token {
        Kind kind;
        uint8_t style;  // Text: of the text. Toggle: the bit
        size_t from, to; // Text: in text_. Run: how many characters are left
        int link = 0;   // for url()
        int opens[3] = {}, closes[3] = {}; // Run: bold, italic, strikethrough
        char mark = 0;
    };
    struct Mark { // a run of * _ or ~
        size_t token;
        int count, all;
        bool opens, closes;
        int before, after;
    };
    struct Bracket {
        size_t token, mark;
        const char* text; // after it
        bool image, inner; // inner: there are more brackets inside
    };

    Token& token(Kind kind, uint8_t style, size_t from, size_t to, int link = 0);
    void literal(const char* p, size_t n, uint8_t style = 0);
    void literal(const char* s) { literal(s, strlen(s)); }
    void link_text(const std::string& shown, const std::string& url);
    const char* run(const char* p);
    const char* code(const char* p);
    const char* angle(const char* p);
    const char* bare_link(const char* p);
    const char* close_bracket(const char* p);
    void emphasis(size_t from);
    void image_text(size_t bracket);
    // A link defined in another place can be used many times, so it is not copied: ~n is n there.
    const std::string& url(int i) const { return i < 0 ? links_.url[(size_t)~i] : urls_[(size_t)i]; }

    DocInput& in_;
    const Links& links_;
    const char *begin_ = nullptr, *end_ = nullptr;
    std::string text_;
    std::vector<Token> tokens_;
    std::vector<Mark> marks_;
    std::vector<Bracket> brackets_;
    std::vector<std::string> urls_;
    std::vector<std::pair<int, uint8_t>> tags_; // open HTML tags, and the style that each one gave
    size_t dead_ = 0; // brackets before this one have a link inside, so they cannot be links
    size_t ticks_[32] = {}; // last run of backticks seen of each length
    bool all_ticks_ = false, no_comment_ = false;
    HtmlTag tag_;
};

Inline::Token& Inline::token(Kind kind, uint8_t style, size_t from, size_t to, int link)
{
    Token t;
    t.kind = kind;
    t.style = style;
    t.from = from;
    t.to = to;
    t.link = link;
    tokens_.push_back(t);
    return tokens_.back();
}

void Inline::literal(const char* p, size_t n, uint8_t style)
{
    if (tokens_.empty() || tokens_.back().kind != Text || tokens_.back().style != style)
        token(Text, style, text_.size(), text_.size());
    text_.append(p, n);
    tokens_.back().to = text_.size();
}

void Inline::link_text(const std::string& shown, const std::string& url)
{
    token(Address, 0, text_.size(), text_.size() + shown.size(), (int)urls_.size());
    text_ += shown;
    urls_.push_back(url);
}

// How a character counts next to * and _.
int side(uint32_t c)
{
    if (c <= 32 || c == 0xA0 || (c >= 0x2000 && c <= 0x200A) || c == 0x3000)
        return 0; // space
    if (c < 128 ? punctuation((char)c) : (c >= 0xA1 && c <= 0xBF && c != 0xAA && c != 0xB5 && c != 0xBA) || (c >= 0x2010 && c < 0x2BFF && !(c >= 0x2070 && c < 0x20A0)) || (c >= 0x3001 && c <= 0x3011) || (c >= 0xFF01 && c <= 0xFF0F))
        return 1;
    return 2;
}

const char* Inline::run(const char* p)
{
    const char* e = p;
    while (e < end_ && *e == *p)
        e++;
    const char* b = p;
    while (b > begin_ && ((uint8_t)*--b & 0xC0) == 0x80) {}
    const char* f = e;
    const int before = p > begin_ ? side(next_utf8(b, end_)) : 0, after = e < end_ ? side(next_utf8(f, end_)) : 0;
    const bool left = after && (after == 2 || before < 2), right = before && (before == 2 || after < 2);
    Mark m{tokens_.size(), (int)std::min<ptrdiff_t>(e - p, 1 << 28), 0, left, right, 0, 0};
    m.all = m.count;
    if (*p == '_') {
        m.opens = left && (!right || before == 1);
        m.closes = right && (!left || after == 1);
    }
    if (*p == '~' && m.count > 2)
        m.opens = m.closes = false;
    token(Run, 0, text_.size(), (size_t)(e - p)).mark = *p;
    if (m.opens || m.closes)
        marks_.push_back(m);
    return e;
}

const char* Inline::code(const char* p)
{
    const char* e = p;
    while (e < end_ && *e == '`')
        e++;
    const size_t n = (size_t)(e - p);
    // Remembers where the runs are, so many that never close are not searched again and again.
    if (n < 32 && !(all_ticks_ && ticks_[n] <= (size_t)(p - begin_))) {
        for (const char* q = e; q < end_;) {
            q = (const char*)memchr(q, '`', (size_t)(end_ - q));
            if (!q)
                break;
            const char* r = q;
            while (r < end_ && *r == '`')
                r++;
            if ((size_t)(r - q) == n) {
                std::string s(e, q);
                std::replace(s.begin(), s.end(), '\n', ' ');
                if (s.size() > 1 && s[0] == ' ' && s.back() == ' ' && s.find_first_not_of(' ') != std::string::npos)
                    s = s.substr(1, s.size() - 2);
                literal(s.data(), s.size(), kCode);
                return r;
            }
            if (r - q < 32)
                ticks_[r - q] = std::max(ticks_[r - q], (size_t)(q - begin_));
            q = r;
        }
        all_ticks_ = true;
    }
    literal(p, n);
    return e;
}

const char* Inline::angle(const char* p)
{
    if (end_ - p > 3 && !memcmp(p, "<!--", 4)) {
        for (const char* q = no_comment_ ? end_ : p + 4; q < end_; q++)
            if (*q == '>' && q[-1] == '-' && q[-2] == '-')
                return q + 1;
        no_comment_ = true;
    }
    // <http://...> or <a@b.com>
    const char* q = p + 1;
    size_t colon = 0, at = 0;
    while (q < end_ && !space(*q) && *q != '<' && *q != '>') {
        if (*q == ':' && !colon)
            colon = (size_t)(q - p);
        if (*q == '@' && !at)
            at = (size_t)(q - p);
        q++;
    }
    if (q < end_ && *q == '>' && p[1] != '/' && (colon > 2 || (at > 1 && !colon && q - p > (ptrdiff_t)at + 1)) && alnum(p[1])) {
        bool scheme = true;
        for (size_t i = 1; i < colon; i++)
            scheme = scheme && (alnum(p[i]) || p[i] == '+' || p[i] == '-' || p[i] == '.');
        if (scheme) {
            const std::string s(p + 1, q);
            link_text(s, colon ? s : "mailto:" + s);
            return q + 1;
        }
    }
    const char* e = read_tag(p, end_, &tag_);
    if (!e || tag_.id < 0) { // "vector<T>" is not HTML
        literal("<");
        return p + 1;
    }
    switch (tag_.id) {
    case Tag_br: literal("\n"); return e;
    case Tag_img:
        urls_.push_back(tag_.get("src"));
        token(Image, 0, text_.size(), 0, (int)urls_.size() - 1);
        text_ += tag_.get("alt");
        tokens_.back().to = text_.size();
        tokens_.back().opens[0] = (int)tag_.points("width");
        tokens_.back().opens[1] = (int)tag_.points("height");
        return e;
    case Tag_a:
        if (tag_.close || tag_.find("href")) {
            urls_.push_back(tag_.get("href"));
            token(tag_.close ? LinkClose : LinkOpen, 0, 0, 0, (int)urls_.size() - 1);
        }
        return e;
    }
    uint8_t style = tag_.style();
    // "List<Map>" is not HTML, but "H<SUB>2</SUB>O" is.
    if (!style && !tag_.close && tag_.attributes.empty() && p > begin_ && alnum(p[-1]) && p[1] < 'a' && p[2] >= 'a') {
        literal("<");
        return p + 1;
    }
    if (!tag_.close) {
        tags_.push_back({tag_.id, style});
    } else {
        // The end tag does not say the style, that can be in an attribute.
        for (size_t i = tags_.size(); i-- && tags_.size() - i < 64;)
            if (tags_[i].first == tag_.id) {
                style = tags_[i].second;
                tags_.erase(tags_.begin() + (ptrdiff_t)i);
                break;
            }
    }
    for (int bit = 1; bit < 128; bit <<= 1)
        if (style & bit)
            token(Toggle, (uint8_t)bit, tag_.close, 0);
    return e;
}

// http://..., www... and a@b.com without any mark. p is at the ":", the "w" or the "@".
const char* Inline::bare_link(const char* p)
{
    const bool text = !tokens_.empty() && tokens_.back().kind == Text && !tokens_.back().style;
    const size_t start = text ? tokens_.back().from : text_.size();
    size_t from = text_.size();
    const char* e = p;
    std::string prefix;
    if (*p == '@') {
        while (from > start && text_.size() - from < 64 && (alnum(text_[from - 1]) || strchr("._+-", text_[from - 1])))
            from--;
        size_t dot = 0;
        for (e++; e < end_ && (alnum(*e) || *e == '.' || *e == '-'); e++)
            dot = *e == '.' ? (size_t)(e - p) : dot;
        while (e > p && !alnum(e[-1]))
            e--;
        if (from == text_.size() || !dot || (size_t)(e - p) <= dot + 1)
            return nullptr;
        prefix = "mailto:";
    } else {
        if (*p == ':') {
            if (end_ - p < 4 || p[1] != '/' || p[2] != '/' || space(p[3]))
                return nullptr;
            while (from > start && text_.size() - from < 5 && alnum(text_[from - 1]))
                from--;
            const std::string scheme = text_.substr(from);
            if (scheme != "http" && scheme != "https" && scheme != "ftp")
                return nullptr;
            e = p + 3;
        } else {
            if (end_ - p < 5 || memcmp(p, "www.", 4) || !alnum(p[4]))
                return nullptr;
            prefix = "http://";
        }
        if (from > start && !space(text_[from - 1]) && !strchr("*_~(", text_[from - 1]))
            return nullptr;
        int round = 0;
        while (e < end_ && !space(*e) && *e != '<' && *e != '[' && *e != ']' && *e != '`' && (uint8_t)*e >= 32) {
            round += *e == '(' ? 1 : *e == ')' ? -1 : 0;
            e++;
        }
        while (e > p + 1 && (strchr("?!.,:;*_~'\"\\", e[-1]) || (e[-1] == ')' && round < 0))) {
            round += e[-1] == ')';
            e--;
        }
    }
    std::string shown = text_.substr(from) + unescape(p, e);
    text_.resize(from);
    if (text)
        tokens_.back().to = from;
    link_text(shown, prefix + shown);
    return e;
}

// Makes one token of all that is inside of an image, that can have others inside: its description.
// The text is already in one piece, so it stays where it is, and only marks that did nothing
// ("*") need a new one.
void Inline::image_text(size_t bracket)
{
    const size_t from = tokens_[bracket].from;
    std::string out;
    size_t at = from;
    bool marks = false;
    for (size_t i = bracket + 1; i < tokens_.size(); i++) {
        const Token& t = tokens_[i];
        if (t.kind != Run || !t.to || text_.size() - from > 65536)
            continue;
        out.append(text_, at, t.from - at);
        out.append(t.to, t.mark);
        at = t.from;
        marks = true;
    }
    if (marks) {
        out.append(text_, at, std::string::npos);
        text_.replace(from, std::string::npos, out);
    }
    tokens_.resize(bracket);
}

const char* Inline::close_bracket(const char* p)
{
    if (brackets_.empty()) {
        literal("]");
        return p + 1;
    }
    const Bracket b = brackets_.back();
    brackets_.pop_back();
    const bool dead = !b.image && brackets_.size() < dead_;
    dead_ = std::min(dead_, brackets_.size());
    std::string url;
    int index = (int)urls_.size();
    const char* e = nullptr;
    if (!dead) {
        if (p + 1 < end_ && p[1] == '(') {
            const char* q = read_destination(skip_space(p + 2, end_), end_, &url);
            if (q) {
                const char* t = skip_space(q, end_);
                if (t > q && t < end_ && (*t == '"' || *t == '\'' || *t == '('))
                    t = read_title(t, end_);
                if (t)
                    t = skip_space(t, end_);
                if (t && t < end_ && *t == ')')
                    e = t + 1;
            }
        }
        if (!e && !links_.names.empty()) {
            const char *from = b.text, *to = p, *after = p + 1;
            bool label = !b.inner;
            if (p + 1 < end_ && p[1] == '[') {
                const char* q = p + 2;
                while (q < end_ && *q != ']' && *q != '[' && q - p < 1000)
                    q += *q == '\\' ? 2 : 1;
                if (q < end_ && *q == ']') {
                    after = q + 1;
                    if (q > p + 2) {
                        from = p + 2;
                        to = q;
                        label = true;
                    }
                }
            }
            if (label && to - from < 1000) {
                const auto found = links_.names.find(link_label(from, (size_t)(to - from)));
                if (found != links_.names.end()) {
                    index = ~found->second;
                    e = after;
                }
            }
        }
    }
    if (!e) {
        literal("]");
        return p + 1;
    }
    emphasis(b.mark);
    urls_.push_back(url);
    if (b.image) {
        const size_t from = tokens_[b.token].from;
        image_text(b.token);
        token(Image, 0, from, text_.size(), index);
    } else {
        tokens_[b.token].kind = LinkOpen;
        tokens_[b.token].link = index;
        token(LinkClose, 0, 0, 0);
        dead_ = brackets_.size();
    }
    return e;
}

// The algorithm of CommonMark: each closing run looks back for what it closes, and never
// looks twice at a place where there was nothing.
void Inline::emphasis(size_t from)
{
    const int first = (int)from, count = (int)marks_.size();
    for (int i = first; i < count; i++) {
        marks_[(size_t)i].before = i - 1;
        marks_[(size_t)i].after = i + 1;
    }
    int bottom[3][2][3];
    for (auto& a : bottom)
        for (auto& b : a)
            for (int& c : b)
                c = first - 1;
    const auto remove = [&](int i) {
        const Mark& m = marks_[(size_t)i];
        if (m.before >= first)
            marks_[(size_t)m.before].after = m.after;
        if (m.after < count)
            marks_[(size_t)m.after].before = m.before;
    };
    for (int c = first; c < count;) {
        Mark& close = marks_[(size_t)c];
        if (!close.closes) {
            c = close.after;
            continue;
        }
        Token& end = tokens_[close.token];
        const int kind = end.mark == '*' ? 0 : end.mark == '_' ? 1 : 2;
        int& stop = bottom[kind][close.opens][kind == 2 ? close.count % 3 : close.all % 3];
        int o = close.before;
        while (o > stop) {
            const Mark& m = marks_[(size_t)o];
            if (m.opens && tokens_[m.token].mark == end.mark) {
                if (kind == 2 ? m.count == close.count : !((m.closes || close.opens) && (m.all + close.all) % 3 == 0 && (m.all % 3 || close.all % 3)))
                    break;
            }
            o = m.before;
        }
        if (o <= stop) {
            stop = close.before;
            const int next = close.after;
            if (!close.opens)
                remove(c);
            c = next;
            continue;
        }
        Mark& open = marks_[(size_t)o];
        const int used = kind == 2 ? open.count : open.count > 1 && close.count > 1 ? 2 : 1;
        const int style = kind == 2 ? 2 : used == 2 ? 0 : 1;
        tokens_[open.token].opens[style]++;
        end.closes[style]++;
        tokens_[open.token].to -= (size_t)used;
        end.to -= (size_t)used;
        open.count -= used;
        close.count -= used;
        open.after = c;
        close.before = o;
        if (!open.count)
            remove(o);
        if (!close.count) {
            const int next = close.after;
            remove(c);
            c = next;
        }
    }
    marks_.resize(from);
}

void Inline::parse(const std::string& s, std::vector<Span>& out)
{
    begin_ = s.data();
    end_ = begin_ + s.size();
    text_.clear();
    tokens_.clear();
    marks_.clear();
    brackets_.clear();
    urls_.clear();
    tags_.clear();
    dead_ = 0;
    all_ticks_ = no_comment_ = false;
    memset(ticks_, 0, sizeof ticks_);

    static bool special[256];
    static const bool ready = [] {
        for (const char* c = "\\`*_~[]!<&\n:w@"; *c; c++)
            special[(uint8_t)*c] = true;
        return true;
    }();
    (void)ready;
    size_t turns = 0;
    for (const char* p = begin_; p < end_;) {
        if (!(++turns & 1023) && in_.stopped((tokens_.size() + marks_.size() + urls_.size() + brackets_.size()) * 3 / 4))
            return;
        const char* q = p;
        while (q < end_ && !special[(uint8_t)*q])
            q++;
        if (q > p)
            literal(p, (size_t)(q - p));
        if ((p = q) >= end_)
            break;
        const char* e = nullptr;
        switch (*p) {
        case '\\':
            if (p + 1 < end_ && p[1] == '\n') {
                literal("\n");
                e = skip_space(p + 2, end_);
            } else if (p + 1 < end_ && punctuation(p[1])) {
                literal(p + 1, 1);
                e = p + 2;
            }
            break;
        case '\n': {
            size_t n = 0;
            while (!text_.empty() && text_.back() == ' ' && !tokens_.empty() && tokens_.back().kind == Text && !tokens_.back().style && tokens_.back().to > tokens_.back().from) {
                text_.pop_back();
                tokens_.back().to--;
                n++;
            }
            literal(n > 1 ? "\n" : " ");
            e = skip_space(p + 1, end_);
            break;
        }
        case '`': e = code(p); break;
        case '*':
        case '_':
        case '~': e = run(p); break;
        case '<': e = angle(p); break;
        case '!':
            if (p + 1 >= end_ || p[1] != '[')
                break;
            // fall through
        case '[': {
            const bool image = *p == '!';
            // A footnote, that no other format has.
            if (!image && end_ - p > 3 && p[1] == '^') {
                const char* f = p + 2;
                while (f < end_ && f - p < 40 && (alnum(*f) || *f == '-' || *f == '_'))
                    f++;
                if (f < end_ && *f == ']' && f > p + 2) {
                    const std::string mark = "[" + std::string(p + 2, f) + "]";
                    const bool note = p == begin_ && f + 1 < end_ && f[1] == ':';
                    literal(mark.data(), mark.size(), note ? 0 : kSuper);
                    e = f + 1 + note;
                    break;
                }
            }
            if (!brackets_.empty())
                brackets_.back().inner = true;
            token(Nothing, image, text_.size(), 0);
            brackets_.push_back({tokens_.size() - 1, marks_.size(), p + 1 + image, image, false});
            e = p + 1 + image;
            break;
        }
        case ']': e = close_bracket(p); break;
        case '&': {
            std::string c;
            if (const size_t n = html_entity(p, end_, c, true)) {
                literal(c.data(), c.size());
                e = p + n;
            }
            break;
        }
        default: e = bare_link(p);
        }
        if (!e) {
            literal(p, 1);
            e = p + 1;
        }
        p = e;
    }
    emphasis(0);

    int depth[7] = {};
    static const int kStyleOf[3] = {0, 1, 3}; // bit number of bold, italic and strikethrough
    const std::string* link = &kNoLink;
    const auto style = [&] {
        uint8_t bits = 0;
        for (int i = 0; i < 7; i++)
            bits |= depth[i] > 0 ? (uint8_t)(1 << i) : 0;
        return bits;
    };
    size_t steps = 0;
    for (const Token& t : tokens_) {
        if (!(++steps & 255) && in_.stopped(tokens_.size() / 2 + out.size()))
            return;
        switch (t.kind) {
        case Text: add_text(out, Piece(text_.data() + t.from, t.to - t.from), style() | t.style, in_.link(*link)); break;
        case Address:
            in_.used += 32 + url(t.link).size();
            add_text(out, Piece(text_.data() + t.from, t.to - t.from), style(), link->empty() ? url(t.link) : in_.link(*link));
            break;
        case Run:
            for (int i = 0; i < 3; i++)
                depth[kStyleOf[i]] -= t.closes[i];
            add_text(out, std::string(t.to, t.mark), style(), t.to ? in_.link(*link) : kNoLink);
            for (int i = 0; i < 3; i++)
                depth[kStyleOf[i]] += t.opens[i];
            break;
        case Toggle:
            for (int i = 0; i < 7; i++)
                if (t.style == 1 << i)
                    depth[i] = std::max(0, depth[i] + (t.from ? -1 : 1));
            break;
        case LinkOpen: link = &url(t.link); break;
        case LinkClose: link = &kNoLink; break;
        case Image:
            while (links_.image.size() < links_.url.size())
                links_.image.push_back(kNotRead);
            add_image(in_, out, url(t.link), text_.substr(t.from, t.to - t.from), style(), *link, (float)t.opens[0], (float)t.opens[1], t.link < 0 ? &links_.image[(size_t)~t.link] : nullptr);
            break;
        case Nothing: add_text(out, t.style ? "![" : "[", style(), in_.link(*link)); break;
        }
    }
}

// ---- Blocks ----

class Reader {
public:
    Reader(const std::string& text, DocInput& in) : p_(text.data()), end_(p_ + text.size()), in_(in), doc_(in.doc) {}
    void run();

private:
    struct Container {
        bool quote;
        bool written = false; // its item is already in the document
        bool ordered = false;
        char marker = 0;
        int number = 0;
        int indent = 0; // columns that its content is moved
    };
    enum Leaf { None, Paragraph, Fence, Indented, Html, TableRows };

    void line();
    int indent();
    void skip_columns(int n);
    char peek() const { return pad_ ? ' ' : q_ < eol_ ? *q_ : '\n'; }
    bool blank() const { return skip_space(q_, eol_) == eol_; }
    bool new_block(size_t matched);
    bool list_item(size_t matched, int before);
    bool html_start();
    bool html_ends(const std::string& line) const;
    bool table_start();
    void cells(const char* p, const char* end, std::vector<std::string>& out) const;
    void close_leaf();
    void close_to(size_t count);
    void write_items(size_t count);
    void add(Block&& b, bool raw = true);
    void definitions();
    std::string rest() const { return std::string((size_t)pad_, ' ') + std::string(q_, eol_); }

    const char *p_, *end_;
    const char *q_ = nullptr, *eol_ = nullptr; // what is left of the line
    const char* after_empty_ = nullptr; // what follows the empty lines
    int col_ = 0, pad_ = 0; // pad_: columns of a tab that is partly used
    DocInput& in_;
    Doc& doc_;
    std::vector<Container> open_;
    Leaf leaf_ = None;
    std::string text_; // of the leaf
    Block table_;
    std::vector<uint8_t> aligns_;
    char fence_ = 0;
    int fence_size_ = 0, fence_indent_ = 0, html_kind_ = 0;
    std::string info_;
    uint8_t align_ = 0; // left by a <div align=center>
    Links links_;
    std::vector<size_t> raw_; // blocks whose text is still Markdown
};

int Reader::indent()
{
    int n = pad_, col = col_ + pad_;
    for (const char* s = q_; s < eol_ && (*s == ' ' || *s == '\t'); s++) {
        const int w = *s == '\t' ? 4 - col % 4 : 1;
        n += w;
        col += w;
    }
    return n;
}

void Reader::skip_columns(int n)
{
    while (n > 0) {
        if (pad_) {
            const int w = std::min(pad_, n);
            pad_ -= w;
            col_ += w;
            n -= w;
        } else if (q_ < eol_ && *q_ == '\t') {
            pad_ = 4 - col_ % 4;
            q_++;
        } else if (q_ < eol_ && *q_ == ' ') {
            q_++;
            col_++;
            n--;
        } else {
            return;
        }
    }
}

// Puts in the document the items that are open and still have nothing.
void Reader::write_items(size_t count)
{
    int level = 0, quote = 0;
    for (size_t i = 0; i < count; i++) {
        Container& c = open_[i];
        if (c.quote) {
            quote++;
            continue;
        }
        if (!c.written) {
            c.written = true;
            Block b;
            b.kind = BlockKind::ListItem;
            b.level = (uint8_t)std::min(level, kMaxListLevel);
            b.quote = (uint8_t)std::min(quote, kMaxQuote);
            b.ordered = c.ordered;
            b.number = c.number;
            doc_.blocks.push_back(std::move(b));
        }
        level++;
    }
}

void Reader::add(Block&& b, bool raw)
{
    int lists = 0, quote = 0;
    size_t last = open_.size();
    for (size_t i = 0; i < open_.size(); i++)
        if (open_[i].quote) {
            quote++;
        } else {
            lists++;
            last = i;
        }
    b.quote = (uint8_t)std::min(quote, kMaxQuote);
    b.align = align_;
    if (lists && b.kind == BlockKind::Heading) { // a heading cannot be inside of a list
        b.kind = BlockKind::Paragraph;
        b.spans[0].text = "<b>" + b.spans[0].text + "</b>";
    }
    if (lists && b.kind == BlockKind::Paragraph) {
        std::string& t = b.spans[0].text;
        if (!open_[last].written && last + 1 == open_.size()) {
            write_items(last);
            Container& c = open_[last];
            c.written = true;
            b.kind = BlockKind::ListItem;
            b.ordered = c.ordered;
            b.number = c.number;
            if (t.size() > 3 && t[0] == '[' && t[2] == ']' && space(t[3]) && (t[1] == ' ' || (t[1] | 32) == 'x')) {
                b.check = t[1] != ' ';
                t.erase(0, 4);
            }
            lists--;
        } else {
            write_items(open_.size());
            Block* prev = doc_.blocks.empty() ? nullptr : &doc_.blocks.back();
            if (prev && prev->kind == BlockKind::ListItem && prev->level == std::min(lists - 1, kMaxListLevel) && prev->quote == b.quote) {
                // Another paragraph of the same item.
                if (prev->spans.empty()) {
                    prev->spans.emplace_back();
                    raw_.push_back(doc_.blocks.size() - 1);
                } else {
                    prev->spans[0].text += "<br><br>";
                    in_.used += 8;
                }
                prev->spans[0].text += t;
                return;
            }
        }
    } else {
        write_items(open_.size());
    }
    if (b.kind != BlockKind::Heading)
        b.level = (uint8_t)std::min(lists, b.kind == BlockKind::ListItem ? kMaxListLevel : kMaxListLevel + 1);
    if (raw)
        raw_.push_back(doc_.blocks.size());
    in_.used += b.spans.size() * kSpanBytes;
    doc_.blocks.push_back(std::move(b));
}

// Takes the "[name]: address" lines from the start of a paragraph.
void Reader::definitions()
{
    const char *p = text_.data(), *end = p + text_.size();
    while (p < end && *p == '[' && !(p + 1 < end && p[1] == '^')) {
        const char* q = p + 1;
        while (q < end && *q != ']' && *q != '[' && q - p < 1000)
            q += *q == '\\' ? 2 : 1;
        if (q + 1 >= end || *q != ']' || q[1] != ':')
            break;
        const std::string name = link_label(p + 1, (size_t)(q - p) - 1);
        std::string url;
        const char* from = skip_space(q + 2, end);
        const char* e = from < end ? read_destination(from, end, &url) : nullptr;
        if (!e || e == from || name.empty())
            break;
        const char* done = nullptr; // the end of a line, after the address or after the title
        const char* s = e;
        while (s < end && *s == ' ')
            s++;
        if (s == end || *s == '\n')
            done = s;
        const char* t = skip_space(e, end);
        if (t > e && t < end && (*t == '"' || *t == '\'' || *t == '(') && (t = read_title(t, end))) {
            while (t < end && *t == ' ')
                t++;
            if (t == end || *t == '\n')
                done = t;
        }
        if (!done)
            break;
        if (remember(links_.names, name, (int)links_.url.size()) == (int)links_.url.size())
            links_.url.push_back(url);
        in_.used += 200;
        p = done < end ? done + 1 : end;
    }
    text_.erase(0, (size_t)(p - text_.data()));
}

void Reader::close_leaf()
{
    const Leaf leaf = leaf_;
    leaf_ = None;
    if (leaf == None)
        return;
    Block b;
    if (leaf == TableRows) {
        b = std::move(table_);
        table_ = Block();
        add(std::move(b));
        return;
    }
    if (leaf == Html) {
        if (text_.compare(0, 2, "</") == 0)
            align_ = 0;
        // A comment says nothing, not even that an item has started.
        size_t at = 0;
        while (!text_.compare(at, 4, "<!--")) {
            const size_t e = text_.find("-->", at + 4);
            at = std::min(e == std::string::npos ? e : text_.find_first_not_of(" \t\n", e + 3), text_.size());
        }
        text_.erase(0, at);
        if (!text_.empty()) {
            int lists = 0, quote = 0;
            for (const Container& c : open_)
                (c.quote ? quote : lists)++;
            write_items(open_.size());
            const size_t start = doc_.blocks.size();
            align_ = read_html_piece(text_, in_, align_);
            for (size_t i = start; i < doc_.blocks.size(); i++) {
                Block& h = doc_.blocks[i];
                h.quote = (uint8_t)std::min(h.quote + quote, kMaxQuote);
                if (h.kind != BlockKind::Heading)
                    h.level = (uint8_t)std::min(h.level + lists, kMaxListLevel);
            }
        }
        text_.clear();
        return;
    }
    if (leaf == Paragraph)
        definitions();
    while (!text_.empty() && (text_.back() == '\n' || (leaf == Paragraph && space(text_.back()))))
        text_.pop_back();
    if (text_.empty() && leaf != Fence)
        return;
    b.kind = leaf == Paragraph ? BlockKind::Paragraph : BlockKind::Code;
    b.spans.emplace_back();
    b.spans[0].text.swap(text_);
    text_.clear();
    if (leaf == Fence)
        b.info = info_;
    add(std::move(b), leaf == Paragraph);
}

void Reader::close_to(size_t count)
{
    if (open_.size() <= count)
        return;
    close_leaf();
    write_items(open_.size());
    open_.resize(count);
}

bool Reader::list_item(size_t matched, int before)
{
    const char* s = q_;
    Container c;
    c.quote = false;
    if (*s == '-' || *s == '+' || *s == '*') {
        c.marker = *s++;
    } else {
        while (s < eol_ && digit(*s) && s - q_ < 9)
            c.number = c.number * 10 + (*s++ - '0');
        if (s == q_ || s >= eol_ || (*s != '.' && *s != ')'))
            return false;
        c.ordered = true;
        c.marker = *s++;
    }
    const bool empty = skip_space(s, eol_) == eol_;
    if (!empty && !space(*s))
        return false;
    // Inside of a paragraph, "1986. A great year" is not a list.
    if (leaf_ == Paragraph && matched == open_.size() && (empty || (c.ordered && c.number != 1)))
        return false;
    const int size = (int)(s - q_);
    c.indent = before + size;
    const bool follows = matched < open_.size() && !open_[matched].quote && open_[matched].marker == c.marker && open_[matched].ordered == c.ordered;
    if (follows && c.ordered)
        c.number = open_[matched].number + 1;
    close_leaf();
    close_to(matched);
    q_ = s;
    col_ += size;
    if (empty) {
        c.indent++;
        q_ = eol_;
    } else {
        const int gap = indent();
        const int used = gap > 4 ? 1 : gap;
        skip_columns(used);
        c.indent += used;
    }
    open_.push_back(c);
    return true;
}

bool Reader::html_start()
{
    static const char* const starts[] = {"<!--", "<?", "<![CDATA["};
    HtmlTag t;
    html_kind_ = 0;
    for (int i = 0; i < 3; i++)
        if ((size_t)(eol_ - q_) >= strlen(starts[i]) && !memcmp(q_, starts[i], strlen(starts[i])))
            html_kind_ = 2 + i;
    if (!html_kind_ && eol_ - q_ > 2 && q_[1] == '!' && alnum(q_[2]))
        html_kind_ = 5;
    if (!html_kind_) {
        // The tag can end in another line.
        const char* e = read_tag(q_, (size_t)(end_ - q_) > 100000 ? q_ + 100000 : end_, &t);
        if (t.id < 0 || (!e && !t.name_size))
            return false;
        static const int16_t inline_ones[] = {Tag_a, Tag_abbr, Tag_b, Tag_bdi, Tag_bdo, Tag_big, Tag_br, Tag_button, Tag_cite, Tag_code, Tag_data, Tag_del, Tag_dfn, Tag_em, Tag_font, Tag_i, Tag_img, Tag_input, Tag_ins, Tag_kbd,
                                              Tag_label, Tag_map, Tag_mark, Tag_math, Tag_output, Tag_picture, Tag_q, Tag_rp, Tag_rt, Tag_ruby, Tag_s, Tag_samp, Tag_slot, Tag_small, Tag_span, Tag_strike, Tag_strong, Tag_sub, Tag_sup, Tag_time,
                                              Tag_tt, Tag_u, Tag_var, Tag_wbr, Tag_svg, Tag_canvas, Tag_object, Tag_audio, Tag_video, Tag_annotation, Tag_progress, Tag_select, Tag_noscript, Tag_template, Tag_embed};
        const bool in_text = std::find(std::begin(inline_ones), std::end(inline_ones), t.id) != std::end(inline_ones);
        if (!in_text)
            html_kind_ = !t.close && (t.id == Tag_script || t.id == Tag_pre || t.id == Tag_style || t.id == Tag_textarea) ? 1 : 6;
        else if (e && e <= eol_ && skip_space(e, eol_) == eol_ && leaf_ != Paragraph)
            html_kind_ = 7;
        else
            return false;
    }
    return true;
}

bool Reader::html_ends(const std::string& line) const
{
    switch (html_kind_) {
    case 1: {
        size_t at = 0;
        while ((at = line.find("</", at)) != std::string::npos) {
            HtmlTag t;
            read_tag(line.data() + at, line.data() + line.size(), &t);
            if (t.id == Tag_script || t.id == Tag_pre || t.id == Tag_style || t.id == Tag_textarea)
                return true;
            at += 2;
        }
        return false;
    }
    case 2: return line.find("-->") != std::string::npos;
    case 3: return line.find("?>") != std::string::npos;
    case 4: return line.find("]]>") != std::string::npos;
    case 5: return line.find('>') != std::string::npos;
    default: return false;
    }
}

// Splits "| a | b |". An escaped "|" is part of the text.
void Reader::cells(const char* p, const char* end, std::vector<std::string>& out) const
{
    p = skip_space(p, end);
    while (end > p && space(end[-1]))
        end--;
    if (p < end && *p == '|')
        p++;
    std::string cell;
    const auto finish = [&] {
        while (!cell.empty() && space(cell.back()))
            cell.pop_back();
        cell.erase(0, std::min(cell.find_first_not_of(" \t"), cell.size()));
        out.push_back(std::move(cell));
        cell.clear();
    };
    bool open = false;
    for (; p < end; p++) {
        open = true;
        if (*p == '\\' && p + 1 < end) {
            if (p[1] != '|')
                cell += '\\';
            cell += *++p;
        } else if (*p == '|') {
            finish();
            open = false;
        } else {
            cell += *p;
        }
    }
    if (open)
        finish();
}

bool Reader::table_start()
{
    // Only "-", ":" and "|": the row under the header.
    bool pipe = false, line = false;
    for (const char* s = q_; s < eol_; s++) {
        pipe = pipe || *s == '|' || *s == ':';
        line = line || *s == '-';
        if (!strchr("|:- \t", *s))
            return false;
    }
    if (!pipe || !line)
        return false;
    std::vector<std::string> marks, names;
    cells(q_, eol_, marks);
    const size_t nl = text_.size() > 1 ? text_.rfind('\n', text_.size() - 2) : std::string::npos; // each line ends in one
    const size_t from = nl == std::string::npos ? 0 : nl + 1;
    cells(text_.data() + from, text_.data() + text_.size(), names);
    if (marks.size() != names.size())
        return false;
    aligns_.clear();
    for (const std::string& m : marks) {
        const bool left = !m.empty() && m[0] == ':', right = m.size() > 1 && m.back() == ':';
        if (m.find_first_not_of('-', left) < m.size() - right || m.size() <= (size_t)left + right)
            return false;
        aligns_.push_back(right ? (left ? 1 : 2) : 0);
    }
    text_.resize(from);
    if (from) {
        close_leaf();
    } else {
        leaf_ = None;
    }
    leaf_ = TableRows;
    table_ = Block();
    table_.kind = BlockKind::Table;
    table_.header = false;
    std::vector<TableCell> row(names.size());
    for (size_t i = 0; i < names.size(); i++) {
        row[i].align = aligns_[i];
        if (!names[i].empty()) {
            table_.header = true;
            row[i].spans.emplace_back();
            row[i].spans[0].text.swap(names[i]);
        }
    }
    if (table_.header) // an empty header is how a table without one is written
        table_.rows.push_back(std::move(row));
    return true;
}

// Starts what this line starts. False when it is only text.
bool Reader::new_block(size_t matched)
{
    const int ind = indent();
    if (ind > 3) {
        if (leaf_ == Paragraph || blank())
            return false;
        close_leaf();
        close_to(matched);
        skip_columns(4);
        leaf_ = Indented;
        text_ = rest() + "\n";
        q_ = eol_;
        return true;
    }
    const bool in_paragraph = leaf_ == Paragraph && matched == open_.size();
    skip_columns(ind);
    const char c = peek();
    const auto only = [&](char mark, bool spaces) {
        int n = 0;
        const char* last = eol_;
        while (last > q_ && space(last[-1]))
            last--;
        for (const char* s = q_; s < last; s++)
            if (*s == mark)
                n++;
            else if (!spaces || !space(*s))
                return 0;
        return n;
    };
    switch (c) {
    case '\n': return false;
    case '#': {
        int n = 0;
        while (q_ + n < eol_ && q_[n] == '#')
            n++;
        if (n > 6 || (q_ + n < eol_ && !space(q_[n])))
            return false;
        close_leaf();
        close_to(matched);
        const char* s = skip_space(q_ + n, eol_);
        const char* e = eol_;
        while (e > s && space(e[-1]))
            e--;
        const char* h = e;
        while (h > s && h[-1] == '#')
            h--;
        if (h == s || space(h[-1]))
            e = h;
        while (e > s && space(e[-1]))
            e--;
        Block b;
        b.kind = BlockKind::Heading;
        b.level = (uint8_t)n;
        b.spans.emplace_back();
        b.spans[0].text.assign(s, e);
        add(std::move(b));
        q_ = eol_;
        return true;
    }
    case '`':
    case '~': {
        int n = 0;
        while (q_ + n < eol_ && q_[n] == c)
            n++;
        if (n < 3 || (c == '`' && memchr(q_ + n, '`', (size_t)(eol_ - q_ - n))))
            return false;
        close_leaf();
        close_to(matched);
        leaf_ = Fence;
        fence_ = c;
        fence_size_ = n;
        fence_indent_ = ind;
        const char* s = skip_space(q_ + n, eol_);
        const char* e = eol_;
        while (e > s && space(e[-1]))
            e--;
        info_ = code_language(unescape(s, e));
        text_.clear();
        q_ = eol_;
        return true;
    }
    case '<':
        if (!html_start())
            return false;
        close_leaf();
        close_to(matched);
        text_ = rest() + "\n";
        leaf_ = Html;
        if (html_ends(text_))
            close_leaf();
        q_ = eol_;
        return true;
    }
    if (in_paragraph && (c == '=' || c == '-') && only(c, false)) {
        definitions();
        while (!text_.empty() && space(text_.back()))
            text_.pop_back();
        if (!text_.empty()) {
            Block b;
            b.kind = BlockKind::Heading;
            b.level = c == '=' ? 1 : 2;
            b.spans.emplace_back();
            b.spans[0].text.swap(text_);
            leaf_ = None;
            text_.clear();
            add(std::move(b));
            q_ = eol_;
            return true;
        }
        leaf_ = None;
        if (c == '=')
            return false;
    }
    if (in_paragraph && (c == '-' || c == ':' || c == '|') && table_start()) {
        q_ = eol_;
        return true;
    }
    if ((c == '-' || c == '*' || c == '_') && only(c, true) >= 3) {
        close_leaf();
        close_to(matched);
        Block b;
        b.kind = BlockKind::Rule;
        add(std::move(b), false);
        q_ = eol_;
        return true;
    }
    return open_.size() < 64 && list_item(matched, ind);
}

void Reader::line()
{
    // What is already open and goes on in this line.
    size_t matched = 0;
    for (; matched < open_.size(); matched++) {
        const Container& c = open_[matched];
        const int ind = indent();
        if (c.quote) {
            if (ind > 3)
                break;
            const char* s = q_;
            while (s < eol_ && (*s == ' ' || *s == '\t'))
                s++;
            if (s >= eol_ || *s != '>')
                break;
            skip_columns(ind);
            q_++;
            col_++;
            if (indent())
                skip_columns(1);
        } else if (blank()) {
            // Only one empty line can be before the text of an item.
            if (!c.written && leaf_ == None && matched + 1 == open_.size())
                break;
            q_ = eol_;
        } else if (ind >= c.indent) {
            skip_columns(c.indent);
        } else {
            break;
        }
    }
    const bool all = matched == open_.size();
    if (all && leaf_ == Fence) {
        const int ind = indent();
        const char* s = skip_space(q_, eol_);
        int n = 0;
        while (s + n < eol_ && s[n] == fence_)
            n++;
        if (ind < 4 && n >= fence_size_ && skip_space(s + n, eol_) == eol_) {
            close_leaf();
        } else {
            skip_columns(std::min(ind, fence_indent_));
            text_ += rest();
            text_ += '\n';
        }
        return;
    }
    if (all && leaf_ == Html) {
        bool ends = html_kind_ >= 6 && blank();
        // The rows of a table can have empty lines between them.
        if (ends && text_.compare(0, 6, "<table") == 0) {
            if (after_empty_ < eol_)
                after_empty_ = skip_space(eol_, end_);
            const char* next = after_empty_;
            const bool close = end_ - next > 3 && next[1] == '/';
            ends = end_ - next < 4 || next[0] != '<' || next[1 + close] != 't' || (!close && next[2] == 'a');
        }
        if (ends) {
            close_leaf();
            return;
        }
        const std::string s = rest();
        text_ += s;
        text_ += '\n';
        if (html_ends(s))
            close_leaf();
        return;
    }
    if (all && leaf_ == Indented && (blank() || indent() > 3)) {
        skip_columns(4);
        text_ += rest();
        text_ += '\n';
        return;
    }
    if (leaf_ == Fence || leaf_ == Html || leaf_ == Indented)
        close_leaf();
    if (blank()) {
        close_leaf();
        // An empty line without ">" ends the quote.
        close_to(matched);
        return;
    }
    // The quotes and items that start here can have others inside.
    for (;;) {
        const int ind = indent();
        const char* s = q_;
        while (s < eol_ && (*s == ' ' || *s == '\t'))
            s++;
        if (ind < 4 && s < eol_ && *s == '>' && open_.size() < 64) {
            close_leaf();
            close_to(matched);
            skip_columns(ind);
            q_++;
            col_++;
            if (indent())
                skip_columns(1);
            Container c;
            c.quote = true;
            open_.push_back(c);
        } else {
            if (!new_block(matched))
                break;
            if (q_ >= eol_)
                return;
        }
        matched = open_.size();
        if (blank())
            return;
    }
    if (leaf_ == TableRows && matched == open_.size()) {
        std::vector<std::string> parts;
        cells(q_, eol_, parts);
        for (size_t i = aligns_.size(); i < parts.size(); i++)
            if (!parts[i].empty())
                in_.note(L"Cells of a table that are beyond its header were left out");
        std::vector<TableCell> row(std::min(parts.size(), aligns_.size()));
        for (size_t i = 0; i < row.size(); i++) {
            row[i].align = aligns_[i];
            if (!parts[i].empty()) {
                row[i].spans.emplace_back();
                row[i].spans[0].text.swap(parts[i]);
            }
        }
        in_.used += row.size() * (kCellBytes + kSpanBytes) + kCellBytes;
        table_.rows.push_back(std::move(row));
        return;
    }
    // Each footnote is a paragraph.
    if (leaf_ == Paragraph && eol_ - q_ > 3 && q_[0] == '[' && q_[1] == '^' && !text_.compare(0, 2, "[^") && std::string(q_, (size_t)std::min<ptrdiff_t>(eol_ - q_, 60)).find("]:") != std::string::npos)
        close_leaf();
    // Text. A paragraph can go on without the marks of its quotes and lists.
    if (leaf_ != Paragraph) {
        close_leaf();
        close_to(matched);
        text_.clear();
        leaf_ = Paragraph;
    }
    text_.append(skip_space(q_, eol_), eol_);
    text_ += '\n';
}

void Reader::run()
{
    // The front matter of blogs and notes.
    if (end_ - p_ > 4 && !memcmp(p_, "---\n", 4)) {
        const char *s = p_ + 4, *limit = (size_t)(end_ - p_) > 65536 ? p_ + 65536 : end_;
        std::string title;
        while (s < limit) {
            const char* e = (const char*)memchr(s, '\n', (size_t)(limit - s));
            if (!e)
                e = limit;
            const std::string l(s, e);
            s = e + 1;
            if (l == "---" || l == "...") {
                p_ = std::min(s, end_);
                doc_.title = title;
                break;
            }
            if (l.empty() && title.empty() && s == p_ + 5) // a rule and an empty line
                break;
            if (l.compare(0, 6, "title:") == 0) {
                title = l.substr(6);
                while (!title.empty() && strchr(" \"'", title[0]))
                    title.erase(0, 1);
                while (!title.empty() && strchr(" \"'", title.back()))
                    title.pop_back();
            }
        }
    }
    int lines = 0;
    while (p_ < end_) {
        if (!(++lines & 1023) && in_.stopped())
            return;
        q_ = p_;
        eol_ = (const char*)memchr(p_, '\n', (size_t)(end_ - p_));
        if (!eol_)
            eol_ = end_;
        p_ = eol_ + 1;
        col_ = pad_ = 0;
        line();
    }
    close_leaf();
    close_to(0);

    Inline text(in_, links_);
    size_t done = 0;
    for (const size_t i : raw_) {
        if (!(++done & 1023) && in_.stopped())
            return;
        Block& b = doc_.blocks[i];
        const auto parse = [&](std::vector<Span>& spans) {
            if (spans.empty())
                return;
            const std::string s = std::move(spans[0].text);
            spans.clear();
            text.parse(s, spans);
            in_.used += spans.empty() ? 0 : (spans.size() - 1) * kSpanBytes; // the first one was there
        };
        parse(b.spans);
        for (auto& row : b.rows) {
            if (!(++done & 1023) && in_.stopped())
                return;
            for (TableCell& c : row)
                parse(c.spans);
        }
    }
}

} // namespace

void read_markdown(const std::string& text, DocInput& in)
{
    in.room += text.size();
    in.used += 2 * text.size(); // the file, and its text in the document
    if (text.find('\r') == std::string::npos) {
        Reader(text, in).run();
    } else {
        std::string s;
        s.reserve(text.size());
        for (size_t i = 0; i < text.size(); i++)
            if (text[i] != '\r')
                s += text[i];
            else if (i + 1 >= text.size() || text[i + 1] != '\n')
                s += '\n';
        Reader(s, in).run();
    }
    finish_doc(in.doc);
}

// ---- Writer ----

namespace {

struct MarkdownInline final : InlineSink {
    std::string out;
    const std::vector<Span>& spans;
    bool one_line; // in headings and tables
    bool tags;     // emphasis as HTML, for the places where * does not work
    int depth = 0;
    size_t line = 0;
    bool automatic = false;
    const std::vector<uint8_t>& images; // the ones that go in the file
    MarkdownInline(const std::vector<Span>& s, bool one, bool t, const Stop& stop_, const std::vector<uint8_t>& i) : spans(s), one_line(one), tags(t), images(i) { stop = &stop_; }

    static const char* mark(uint8_t style) { return style == kBold ? "**" : style == kItalic ? "*" : "~~"; }
    static bool marked(uint8_t style) { return style & (kBold | kItalic | kStrike); }

    void open(uint8_t style, const Span& s) override
    {
        if (style == kCode)
            return;
        depth++;
        if (style == kLinkBit) {
            const Span* next = &s + 1;
            const bool alone = !s.style && s.image < 0 && (next == spans.data() + spans.size() || next->link != s.link);
            automatic = alone && (s.link == s.text || s.link == "mailto:" + s.text) && s.link.find(':') != std::string::npos && s.text.find_first_of(" <>\n\\") == std::string::npos;
            // "!" and a link would be an image.
            if (!automatic && !out.empty() && out.back() == '!')
                out.insert(out.size() - 1, "\\");
            out += automatic ? '<' : '[';
        } else if (marked(style) && !tags) {
            out += mark(style);
        } else {
            cat(out, {"<", style_tag(style), ">"});
        }
    }
    void close(uint8_t style) override
    {
        if (style == kCode)
            return;
        depth--;
        if (style == kLinkBit)
            cat(out, {automatic ? ">" : "](", automatic ? std::string() : target, automatic ? "" : ")"});
        else if (marked(style) && !tags)
            out += mark(style);
        else
            cat(out, {"</", style_tag(style), ">"});
        automatic = automatic && style != kLinkBit;
    }
    void text(const Span& s) override
    {
        target.clear();
        const bool plain = s.link.find_first_of(" ()<>\\\n") == std::string::npos;
        for (size_t i = 0; i < s.link.size(); i++) {
            const char c = s.link[i];
            std::string ignored;
            if (c == '<' || c == '>' || c == '\\' || (c == '&' && html_entity(&s.link[i], s.link.data() + s.link.size(), ignored, true)))
                target += '\\';
            target += c;
        }
        if (!plain)
            target = "<" + target + ">";
        if (automatic) {
            out += s.text;
        } else if (s.image >= 0 && ((size_t)s.image >= images.size() || !images[(size_t)s.image])) {
            escape("[" + s.text + "]", true);
        } else if (s.image >= 0) {
            out += "![";
            escape(s.text, true);
            cat(out, {"][image", s.image + 1, "]"});
        } else if ((s.style & kCode) && one_line && s.text.find("\\|") != std::string::npos) {
            out += "<code>"; // "\|" is always a "|" in a table
            escape(s.text, true);
            out += "</code>";
        } else if (s.style & kCode) {
            size_t most = 0, now = 0;
            for (const char c : s.text)
                most = std::max(most, now = c == '`' ? now + 1 : 0);
            const std::string fence(most + 1, '`');
            const bool pad = s.text[0] == '`' || s.text.back() == '`' || (s.text[0] == ' ' && s.text.back() == ' ' && s.text.find_first_not_of(' ') != std::string::npos);
            cat(out, {fence, (pad ? " " : ""), s.text, (pad ? " " : ""), fence});
        } else {
            escape(s.text, one_line);
        }
    }

    void escape(const std::string& t, bool one)
    {
        const size_t n = t.size();
        for (size_t i = 0; i < n; i++) {
            const char c = t[i], next = i + 1 < n ? t[i + 1] : '\n';
            const bool start = out.size() == line;
            bool escaped = false;
            switch (c) {
            case '\\':
            case '`':
            case '[':
            case ']':
            case '~': escaped = true; break;
            case '<': escaped = alnum(next) || strchr("/!?", next); break;
            case '*': escaped = start || !space(next) || !space(out.back()); break;
            case '_': escaped = start || !((space(next) && space(out.back())) || (alnum(next) && alnum(out.back()))); break;
            case '&': {
                std::string ignored;
                escaped = html_entity(t.data() + i, t.data() + n, ignored, true) != 0;
                break;
            }
            case '>':
            case '=': escaped = start; break;
            case '#': escaped = (start && (next == '#' || space(next))) || (one && i + 1 == n); break;
            case '-':
            case '+':
            case ':': escaped = start && !alnum(next); break;
            case '|': escaped = start && !one && !alnum(next); break; // the writer of tables does it for all
            case '^': escaped = !out.empty() && out.back() == '['; break;
            case ' ':
            case '\t':
                if (start) // it could be code
                    continue;
                break;
            case '.':
            case ')':
                // "1986." at the start of a line is an item of a list.
                escaped = space(next) && out.size() > line && out.size() - line < 10;
                for (size_t k = line; k < out.size() && escaped; k++)
                    escaped = digit(out[k]);
                break;
            case '\n':
                while (!out.empty() && out.back() == ' ')
                    out.pop_back();
                if (one) {
                    out += "<br>";
                } else {
                    // An empty line is another paragraph, but only outside of any style.
                    const bool two = i + 1 < n && next == '\n' && !depth;
                    out += two ? "\n\n" : "\\\n";
                    i += two;
                }
                while (i + 1 < n && t[i + 1] == ' ')
                    i++;
                line = one ? line : out.size();
                continue;
            }
            if (escaped)
                out += '\\';
            out += c;
        }
    }

    std::string target;
};

// Emphasis cannot start or end with a space: those go out of it.
std::vector<Span> tidy(const std::vector<Span>& spans)
{
    std::vector<Span> parts;
    std::vector<uint8_t> edge;
    for (const Span& s : spans) {
        size_t a = 0, b = s.text.size();
        if (s.image < 0 && MarkdownInline::marked(s.style) && !(s.style & kCode)) {
            while (a < b && space(s.text[a]))
                a++;
            while (b > a && space(s.text[b - 1]))
                b--;
        }
        const size_t cut[4] = {0, a, b, s.text.size()};
        for (int i = 0; i < 3; i++)
            if (cut[i] < cut[i + 1] || (i == 1 && s.image >= 0)) {
                parts.push_back(s);
                parts.back().text = s.text.substr(cut[i], cut[i + 1] - cut[i]);
                if (s.style & kCode)
                    std::replace(parts.back().text.begin(), parts.back().text.end(), '\n', ' ');
                edge.push_back(i != 1);
            }
    }
    const uint8_t marks = kBold | kItalic | kStrike;
    uint8_t before = 0;
    for (size_t i = 0; i < parts.size(); i++) {
        if (!edge[i]) {
            before = parts[i].style;
            continue;
        }
        uint8_t after = 0;
        for (size_t k = i + 1; k < parts.size() && k < i + 8; k++)
            if (!edge[k]) {
                after = parts[k].style;
                break;
            }
        parts[i].style &= (uint8_t)((before & after) | ~marks);
    }
    std::vector<Span> out;
    append_spans(out, std::move(parts));
    return out;
}

std::string inline_markdown(const std::vector<Span>& from, bool one_line, const Stop& stop, const std::vector<uint8_t>& images)
{
    uint8_t used = 0;
    bool image = false;
    for (const Span& s : from) {
        used |= s.style;
        image = image || s.image >= 0;
    }
    // Reading the result of a paragraph like this would need too much memory.
    size_t bytes = 0;
    for (const Span& s : from)
        bytes += s.text.size();
    const bool huge = from.size() > 100000 || bytes > 8u << 20;
    const std::vector<Span> spans = huge ? std::vector<Span>() : tidy(from);
    MarkdownInline text(huge ? from : spans, one_line, huge, stop, images);
    if (huge)
        text.out.reserve(bytes + bytes / 8);
    walk_spans(huge ? from : spans, text);
    if (huge || !MarkdownInline::marked(used) || image)
        return text.out;
    // The rules of emphasis are hard to guess, so this reads the result to be sure.
    Doc ignored;
    DocInput in(ignored);
    in.stop = stop;
    std::string check;
    for (size_t at = 0, e = 0; e != std::string::npos; at = e + 2) {
        e = text.out.find("\n\n", at);
        cat(check, {text.out.substr(at, e - at), e == std::string::npos ? "" : "<br><br>"});
    }
    std::vector<Span> back;
    Inline(in, Links()).parse(check, back);
    bool same = back.size() == spans.size();
    for (size_t i = 0; same && i < back.size(); i++)
        same = back[i].text == spans[i].text && back[i].style == spans[i].style && back[i].link == spans[i].link;
    if (same)
        return text.out;
    MarkdownInline tags(spans, one_line, true, stop, images);
    walk_spans(spans, tags);
    return tags.out;
}

} // namespace

std::string write_markdown(const Doc& doc, const Stop& stop, std::vector<std::wstring>* notes, const TextSink& sink)
{
    std::string out;
    size_t steps = 0;
    bool ended = false;
    const auto over = [&] { return ended = ended || ((!(++steps & 255) || out.size() > kMuchText) && halt(stop, out, sink)); };
    Nesting nest;
    std::vector<uint8_t> used(doc.images.size()), fits;
    size_t bytes = 0;
    for (const DocImage& i : doc.images)
        fits.push_back((bytes += i.data.size()) <= kMostImageText);
    if (bytes > kMostImageText)
        add_note(notes, L"There are too many images for one text file. The description of the last ones is in their place");
    int opened = 0;
    char closed_marker = 0;
    int closed_level = -1;
    const auto on_open = [&](const Nesting::Level&) { opened++; };
    const auto on_close = [&](const Nesting::Level& l) {
        if (!l.quote) {
            closed_marker = l.marker;
            closed_level = l.level;
        }
    };
    const auto end_line = [&] {
        while (!out.empty() && out.back() == ' ')
            out.pop_back();
        out += '\n';
    };
    // Text with several lines, each one with the marks of its quotes and lists.
    const auto put = [&](const std::string& s, const std::string& before) {
        size_t at = 0;
        for (;;) {
            const size_t nl = s.find('\n', at);
            out.append(s, at, nl == std::string::npos ? nl : nl - at);
            if (nl == std::string::npos)
                break;
            end_line();
            if (over())
                return;
            out += before;
            at = nl + 1;
        }
        end_line();
    };
    BlockKind last = BlockKind::Rule;
    for (const Block& b : doc.blocks) {
        if (over())
            return "";
        for (const Span& s : b.spans)
            if (s.image >= 0 && (size_t)s.image < used.size())
                used[(size_t)s.image] = true;
        opened = 0;
        closed_level = -1;
        const bool same = nest.move_to(b, on_open, on_close);
        const bool item = b.kind == BlockKind::ListItem;
        const std::string outside = nest.prefix(nest.levels.size() - (size_t)opened - same);
        const bool other = item && !same && (closed_level == b.level || (b.ordered && b.number != 1) || b.spans.empty());
        if (!out.empty() && !(item && last == BlockKind::ListItem && !opened && !other)) {
            out += outside;
            end_line();
        }
        last = b.kind;
        if (item) {
            char marker = b.ordered ? '.' : '-';
            if (same)
                marker = nest.levels.back().marker;
            else if (closed_level == b.level && closed_marker == marker)
                marker = b.ordered ? ')' : '*';
            const std::string start = b.ordered ? std::to_string(b.number) + marker + " " : std::string(1, marker) + " ";
            cat(out, {nest.prefix(nest.levels.size() - same), start});
            if (same)
                nest.levels.pop_back();
            nest.levels.push_back({false, b.ordered, b.level, b.number, (int)start.size(), marker});
            if (b.check >= 0)
                out += b.check ? "[x] " : "[ ] ";
            put(inline_markdown(b.spans, false, stop, fits), nest.prefix(nest.levels.size()));
            continue;
        }
        const std::string before = nest.prefix(nest.levels.size());
        switch (b.kind) {
        case BlockKind::Heading:
            cat(out, {before, std::string((size_t)std::max(1, std::min<int>(b.level, 6)), '#'), " "});
            put(inline_markdown(b.spans, true, stop, fits), before);
            break;
        case BlockKind::Rule: out += before + "---\n"; break;
        case BlockKind::PageBreak: out += before + "<div style=\"break-after: page\"></div>\n"; break;
        case BlockKind::Code: {
            const std::string code = plain_text(b.spans);
            const char c = '`';
            size_t most = 2, now = 0;
            for (const char x : code)
                most = std::max(most, now = x == c ? now + 1 : 0);
            const std::string fence(most + 1, c);
            out += before;
            put(fence + code_language(b.info) + "\n" + code + "\n" + fence, before);
            break;
        }
        case BlockKind::Table: {
            const Grid g = make_grid(b);
            for (size_t r = b.header ? 0 : (size_t)-1; r + 1 <= g.rows.size() && g.columns; r++) {
                if (over())
                    return "";
                cat(out, {before, "|"});
                for (size_t c = 0; c < g.columns; c++) {
                    const GridCell cell = r == (size_t)-1 ? GridCell() : g.at(r, c);
                    std::string s;
                    if (cell.first) {
                        s = inline_markdown(cell.cell->spans, true, stop, fits);
                        for (const Span& i : cell.cell->spans)
                            if (i.image >= 0 && (size_t)i.image < used.size())
                                used[(size_t)i.image] = true;
                    }
                    out += ' ';
                    for (const char x : s) {
                        if (x == '|')
                            out += '\\';
                        out += x;
                    }
                    out += " |";
                }
                out += '\n';
                if (r + 1 == (size_t)b.header) {
                    cat(out, {before, "|"});
                    for (const uint8_t a : g.align)
                        out += a == 1 ? " :---: |" : a == 2 ? " ---: |" : " --- |";
                    out += '\n';
                }
            }
            break;
        }
        default: out += before; put(inline_markdown(b.spans, false, stop, fits), before);
        }
    }
    for (size_t i = 0; i < used.size(); i++)
        if (used[i] && fits[i]) {
            cat(out, {"\n[image", i + 1, "]: <data:", doc.images[i].mime, ";base64,"});
            append_base64(out, doc.images[i].data.data(), doc.images[i].data.size());
            out += ">\n";
            if (over())
                return "";
        }
    return ended ? "" : out;
}
