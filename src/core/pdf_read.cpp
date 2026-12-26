#include "pdf_read.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>

#include "pdf_page.h"
#include "pdf_pages.h"
#include "pdf_picture.h"
#include "text.h"

static const float kEnd = 1e9f;

namespace {
// One order for all the sorts of a type: each different one adds more than 1 KB to the exe.
template <class T>
struct By {
    float T::*field;
    bool operator()(const T& a, const T& b) const { return a.*field < b.*field; }
};


// ---- What is on a page ----

// Words that follow each other. In the text of a page it is a line of only one column.
struct Line {
    float x0, x1, y, size;
    int first, last;      // its words, that say which one is next
    int cell;             // of a table with lines, or -1
    uint32_t words, chars;
    bool bold, mono;
    uint8_t mark;         // 1 it starts with a bullet, 2 with a number, 3 with "1.1", 4 with "(a)", that can also be in the middle of a text
    int number;
    float text;           // where the text starts, after the mark
    float dot;            // where the bullet is when it is a drawing, or -1
};

struct Item { // a line, a table or a picture
    float x0, x1, top, bottom;
    enum Kind : uint8_t { Text, Table, Picture } kind;
    int index;
};

struct Span1 { float from, to; };

// A table that has its lines drawn.
struct Lattice {
    std::vector<float> x, y;
    std::vector<int> owner; // of each place, the first one of its merged cell
    int base = 0;           // the number of its first cell
    bool drawn = false;     // it has a line, not only colors
    int columns() const { return (int)x.size() - 1; }
    int rows() const { return (int)y.size() - 1; }
};

// What was seen of each block, to decide at the end what it is.
struct About {
    float size = 0, x0 = 0, x1 = 0;
    uint32_t chars = 0, lines = 0;
    bool bold = false, mono = false;
    bool full = false; // the last line reaches the end, so the text can go on in the next page
    int page = 0;
    bool open_start = false, open_end = false; // a table without a line over its first row, or under the last one
};

struct Margin { // a line at the top or the bottom of the page, that can be in all the pages
    float y;
    uint64_t text;               // without its numbers
    std::vector<double> numbers;
    int pieces;                  // separate texts in it
    bool top, letters;
    int page;

    // True when it is the same in the two pages: the numbers do not change, or they are the ones
    // of the pages. The rows of a table can also have the same words, but not that.
    bool same(const Margin& o) const
    {
        if (top != o.top || text != o.text || std::abs(y - o.y) > 4 || numbers.size() != o.numbers.size())
            return false;
        for (size_t i = 0; i < numbers.size(); i++)
            if (numbers[i] != o.numbers[i] && numbers[i] - o.numbers[i] != page - o.page)
                return false;
        return true;
    }
};

struct Sheet1 { // a page that waits to know what is in the next ones
    int number = 0;
    PageView page;
    std::vector<int> next;
    std::vector<Line> lines, others; // others: turned text
    std::vector<Lattice> tables;
    std::vector<PdfRule> across; // horizontal lines that are not of a table
    std::vector<Margin> margins;
    bool ready = false;
};

static uint32_t count_chars(const char* s, size_t n)
{
    uint32_t c = 0;
    for (size_t i = 0; i < n; i++)
        c += ((uint8_t)s[i] & 0xC0) != 0x80;
    return c;
}

static bool is_bullet(const char* s, size_t n)
{
    const char* p = s;
    const uint32_t c = next_utf8(p, s + n);
    static const uint16_t kBullets[] = {0x2022, 0x25CF, 0x25CB, 0x25E6, 0x25AA, 0x25AB, 0x25A0, 0x25A1, 0x2023, 0x2043, 0x27A2, 0x2713, 0x2714, 0x25C6, 0x25B6, 0x25BA, 0x2756, 0x2219, 0x00B7, 0x2013, '-', '*'};
    return p == s + n && ((c >= 0xF000 && c <= 0xF0FF) || std::find(std::begin(kBullets), std::end(kBullets), c) != std::end(kBullets));
}

static int is_number_mark(const char* s, size_t n) // "12." or "3)"
{
    if (n < 2 || n > 4 || (s[n - 1] != '.' && s[n - 1] != ')'))
        return -1;
    int v = 0;
    for (size_t i = 0; i + 1 < n; i++) {
        if (s[i] < '0' || s[i] > '9')
            return -1;
        v = v * 10 + (s[i] - '0');
    }
    return v;
}

// "1.1", "2.3.1.", "(a)", "iv)": the name of a part of a contract. It stays as text.
static bool is_label(const char* s, size_t n)
{
    const bool closed = n > 1 && (s[n - 1] == ')' || s[n - 1] == '.');
    const size_t from = n > 2 && *s == '(', to = n - closed;
    if (n > 10 || to <= from)
        return false;
    size_t digits = 0, dots = 0, letters = 0, roman = 0;
    for (size_t i = from; i < to; i++) {
        digits += s[i] >= '0' && s[i] <= '9';
        dots += s[i] == '.' && i > from && s[i - 1] != '.';
        letters += (s[i] | 32) >= 'a' && (s[i] | 32) <= 'z';
        roman += strchr("ivxIVX", s[i]) != nullptr;
    }
    const size_t all = to - from;
    return (digits && dots && digits + dots == all) || (closed && ((letters == 1 && all == 1) || (roman == all && all < 6) || (from && digits == all)));
}

// More digits than letters: an amount, a date, a percentage.
static bool is_amount(const std::string& s)
{
    int digits = 0, letters = 0;
    for (const char c : s) {
        digits += c >= '0' && c <= '9';
        letters += (c | 32) >= 'a' && (c | 32) <= 'z';
    }
    return digits && letters <= 3 && digits >= letters;
}

static bool asian(uint32_t c) { return (c >= 0x2E80 && c < 0xA4D0) || (c >= 0xF900 && c < 0xFB00) || (c >= 0xFF00 && c < 0xFFE0) || (c >= 0x20000 && c < 0x32000); }

struct Reader {
    DocInput& in;
    const PdfRead& what;
    PdfFile file;
    PageFonts fonts;
    std::vector<About> about; // of each block
    std::vector<Span> last_words; // the text at the bottom of the first page, that goes at the end
    Names pictures; // the ones that were read
    size_t letters = 0, unknown = 0, drawn = 0, dropped = 0;
    std::vector<float> indents; // of the open lists
    float pitch = 1.2f;         // usual distance between lines, in sizes of letter
    int first_page = 0;
    bool cut = false;

    Reader(DocInput& i, const PdfRead& w) : in(i), what(w), fonts(file) {}

    // ---- Lines ----

    static const char* text(const Sheet1& s, int word) { return s.page.text.data() + s.page.words[(size_t)word].text; }

    static void append(Sheet1& s, Line& l, const Line& r)
    {
        s.next[(size_t)l.last] = r.first;
        l.last = r.last;
        l.x0 = std::min(l.x0, r.x0);
        l.x1 = std::max(l.x1, r.x1);
        if (r.size > l.size * 1.05f) {
            l.size = r.size;
            l.y = r.y;
        }
        l.words += r.words;
    }

    static bool is_mark(const Sheet1& s, const Line& l)
    {
        const PdfWord& w = s.page.words[(size_t)l.first];
        return l.words == 1 && (is_bullet(text(s, l.first), w.count) || is_number_mark(text(s, l.first), w.count) >= 0 || (w.count == 1 && *text(s, l.first) == 'o'));
    }

    static bool is_text_word(const Sheet1& s, int word)
    {
        const char c = *text(s, word);
        return !(c >= '0' && c <= '9') && !strchr("$+-.,(", c);
    }

    // True when b is the continuation of a, on its right.
    static bool follows(const Sheet1& s, const Line& a, const Line& b)
    {
        if (a.cell != b.cell)
            return false;
        const float big = std::max(a.size, b.size), small = std::min(a.size, b.size), gap = b.x0 - a.x1, dy = std::abs(a.y - b.y);
        const bool same = dy < 0.15f * big, raised = small < 0.85f * big && dy < 0.6f * big && gap < 0.3f * big;
        if ((!same && !raised) || gap < -0.4f * big)
            return false;
        const bool spaced = s.page.words[(size_t)b.first].space;
        const bool label = is_mark(s, a) || (a.words == 1 && is_label(text(s, a.first), s.page.words[(size_t)a.first].count) && is_text_word(s, b.first));
        return gap < (label ? 3.5f : spaced ? 1.4f : 1.0f) * big;
    }

    static void make_lines(Sheet1& s, const std::vector<int>& cells, int turn, std::vector<Line>& out)
    {
        std::vector<Line> parts;
        for (size_t i = 0; i < s.page.words.size(); i++) {
            const PdfWord& w = s.page.words[i];
            if ((w.turn == turn) != (&out == &s.lines))
                continue;
            const Line l = {w.x0, w.x1, w.y, w.size, (int)i, (int)i, &out == &s.lines ? cells[i] : -1 - w.turn, 1, 0, false, false, 0, 0, 0, -1};
            // Most programs write each line from one side to the other.
            if (!parts.empty() && follows(s, parts.back(), l))
                append(s, parts.back(), l);
            else
                parts.push_back(l);
        }
        // The others leave it in pieces.
        std::stable_sort(parts.begin(), parts.end(), By<Line>{&Line::y});
        for (size_t i = 0, n; i < parts.size(); i = n) {
            for (n = i + 1; n < parts.size() && parts[n].y - parts[i].y < 0.15f * parts[i].size; n++)
                ;
            std::stable_sort(parts.begin() + (ptrdiff_t)i, parts.begin() + (ptrdiff_t)n, By<Line>{&Line::x0});
            const size_t from = out.size();
            for (size_t k = i; k < n; k++) {
                Line* join = nullptr;
                for (size_t j = out.size(); j-- > from && out.size() - j < 4 && !join;)
                    if (follows(s, out[j], parts[k]))
                        join = &out[j];
                const PdfWord &a = s.page.words[(size_t)parts[k].first];
                if (join && parts[k].words == 1 && join->x1 >= parts[k].x1 - 0.1f * a.size) {
                    // Letters drawn twice to look bold.
                    const PdfWord& b = s.page.words[(size_t)join->last];
                    if (a.count == b.count && !memcmp(text(s, parts[k].first), text(s, join->last), a.count))
                        continue;
                }
                if (join)
                    append(s, *join, parts[k]);
                else
                    out.push_back(parts[k]);
            }
        }
        for (Line& l : out) {
            l.bold = l.mono = true;
            for (int i = l.first; i >= 0; i = s.next[(size_t)i]) {
                const PdfWord& w = s.page.words[(size_t)i];
                l.chars += count_chars(text(s, i), w.count);
                l.bold = l.bold && w.style & kBold;
                l.mono = l.mono && w.style & kCode;
            }
            l.text = l.x0;
            const int second = s.next[(size_t)l.first];
            if (second < 0)
                continue;
            const PdfWord &a = s.page.words[(size_t)l.first], &b = s.page.words[(size_t)second];
            const float gap = b.x0 - a.x1;
            l.number = is_number_mark(text(s, l.first), a.count);
            l.mark = is_bullet(text(s, l.first), a.count) || (a.count == 1 && *text(s, l.first) == 'o' && gap > 0.7f * a.size) ? 1 : l.number >= 0 ? 2 : is_label(text(s, l.first), a.count) && is_text_word(s, second) ? (*text(s, l.first) >= '0' && *text(s, l.first) <= '9' ? 3 : 4) : 0;
            if (gap < 0.12f * a.size)
                l.mark = 0;
            if (l.mark)
                l.text = b.x0;
        }
    }

    // ---- Tables with lines ----

    static void join_rules(std::vector<PdfRule>& r)
    {
        std::sort(r.begin(), r.end(), By<PdfRule>{&PdfRule::at});
        std::vector<PdfRule> out;
        for (size_t i = 0, n; i < r.size(); i = n) {
            for (n = i + 1; n < r.size() && r[n].at - r[i].at < 1.6f; n++)
                ;
            std::sort(r.begin() + (ptrdiff_t)i, r.begin() + (ptrdiff_t)n, By<PdfRule>{&PdfRule::from});
            const size_t from = out.size();
            for (size_t k = i; k < n; k++) {
                if (out.size() == from || r[k].from > out.back().to + 3) {
                    out.push_back(r[k]);
                    continue;
                }
                out.back().to = std::max(out.back().to, r[k].to);
                out.back().edge = out.back().edge && r[k].edge;
            }
        }
        out.erase(std::remove_if(out.begin(), out.end(), [](const PdfRule& a) { return a.to - a.from < 6; }), out.end());
        r.swap(out);
    }

    static void add_place(std::vector<float>& list, float at)
    {
        for (float& i : list)
            if (std::abs(i - at) < 3)
                return;
        list.push_back(at);
    }

    static void find_tables(Sheet1& s)
    {
        std::vector<PdfRule> across, down;
        for (const PdfRule& r : s.page.rules)
            (r.vertical ? down : across).push_back(r);
        join_rules(across);
        join_rules(down);
        s.across = across;
        if (across.empty() || down.empty() || across.size() * down.size() > 20000000)
            return;
        const size_t n = across.size();
        std::vector<int> group(n + down.size());
        for (size_t i = 0; i < group.size(); i++)
            group[i] = (int)i;
        const auto top = [&](size_t i) {
            while (group[i] != (int)i)
                i = (size_t)(group[i] = group[(size_t)group[i]]);
            return (int)i;
        };
        for (size_t i = 0; i < n; i++)
            for (size_t k = 0; k < down.size(); k++)
                if (down[k].at > across[i].from - 3 && down[k].at < across[i].to + 3 && across[i].at > down[k].from - 3 && across[i].at < down[k].to + 3)
                    group[(size_t)top(i)] = top(n + k);
        std::vector<std::pair<int, int>> sorted;
        for (size_t i = 0; i < group.size(); i++)
            sorted.push_back({top(i), (int)i});
        std::sort(sorted.begin(), sorted.end());
        int base = 0;
        for (size_t i = 0, e; i < sorted.size() && s.tables.size() < 200; i = e) {
            Lattice t;
            float x0 = kEnd, x1 = -kEnd, y0 = kEnd, y1 = -kEnd;
            for (e = i; e < sorted.size() && sorted[e].first == sorted[i].first; e++) {
                const size_t k = (size_t)sorted[e].second;
                t.drawn = t.drawn || !(k < n ? across[k] : down[k - n]).edge;
                if (k < n) {
                    add_place(t.y, across[k].at);
                    x0 = std::min(x0, across[k].from), x1 = std::max(x1, across[k].to);
                } else {
                    add_place(t.x, down[k - n].at);
                    y0 = std::min(y0, down[k - n].from), y1 = std::max(y1, down[k - n].to);
                }
                if (t.x.size() > 300 || t.y.size() > 3000) // a drawing
                    break;
            }
            for (; e < sorted.size() && sorted[e].first == sorted[i].first; e++)
                ;
            if (t.x.size() > 300 || t.y.size() > 3000 || x0 > x1) // one line between two columns says nothing of their rows
                continue;
            // Many tables have no lines at their sides.
            for (const float at : {x0, x1})
                if (std::none_of(t.x.begin(), t.x.end(), [&](float a) { return std::abs(a - at) < 10; }))
                    t.x.push_back(at);
            for (const float at : {y0, y1})
                if (std::none_of(t.y.begin(), t.y.end(), [&](float a) { return std::abs(a - at) < 6; }))
                    t.y.push_back(at);
            std::sort(t.x.begin(), t.x.end());
            std::sort(t.y.begin(), t.y.end());
            const int columns = t.columns(), rows = t.rows();
            if (columns < 2 || rows < 1 || (rows < 2 && !t.drawn)) // rows of two colors are a table without lines
                continue;
            // The sides that each place has.
            std::vector<uint8_t> side((size_t)(columns * rows));
            const auto place = [](const std::vector<float>& list, float at) { return (int)(std::lower_bound(list.begin(), list.end(), at) - list.begin()); };
            for (size_t j = i; j < e; j++) {
                const size_t k = (size_t)sorted[j].second;
                const PdfRule& r = k < n ? across[k] : down[k - n];
                const std::vector<float>&along = k < n ? t.x : t.y, &against = k < n ? t.y : t.x;
                const int at = place(against, r.at - 3), limit = (int)along.size() - 1;
                if (at < 1 || at >= (int)against.size() - 1)
                    continue;
                for (int c = std::max(0, place(along, r.from) - 1); c < limit && along[(size_t)c] < r.to; c++)
                    if ((along[(size_t)c] + along[(size_t)c + 1]) / 2 > r.from && (along[(size_t)c] + along[(size_t)c + 1]) / 2 < r.to)
                        side[(size_t)(k < n ? (at - 1) * columns + c : c * columns + at - 1)] |= k < n ? 2 : 1; // under it, on its right
            }
            t.owner.assign(side.size(), -1);
            for (int r = 0; r < rows; r++)
                for (int c = 0; c < columns; c++) {
                    const auto own = [&](int a, int b) -> int& { return t.owner[(size_t)(a * columns + b)]; };
                    const auto has = [&](int a, int b, int bit) { return side[(size_t)(a * columns + b)] & bit; };
                    if (own(r, c) >= 0)
                        continue;
                    int right = c, bottom = r;
                    while (right + 1 < columns && !has(r, right, 1) && own(r, right + 1) < 0)
                        right++;
                    for (bool open = true; open && bottom + 1 < rows;) {
                        for (int k = c; k <= right && open; k++)
                            open = !has(bottom, k, 2) && own(bottom + 1, k) < 0 && (k == right || !has(bottom + 1, k, 1));
                        bottom += open;
                    }
                    for (int a = r; a <= bottom; a++)
                        for (int b = c; b <= right; b++)
                            own(a, b) = r * columns + c;
                }
            t.base = base;
            base += columns * rows;
            s.tables.push_back(std::move(t));
        }
        // Small ones first: a table can be inside of the cell of another one.
        std::stable_sort(s.tables.begin(), s.tables.end(), [](const Lattice& a, const Lattice& b) { return (a.x.back() - a.x[0]) * (a.y.back() - a.y[0]) < (b.x.back() - b.x[0]) * (b.y.back() - b.y[0]); });
    }

    static void place_words(Sheet1& s, int turn, std::vector<int>& cells)
    {
        for (int round = 0; round < 2; round++) {
            for (size_t i = 0; i < cells.size(); i++) {
                const PdfWord& w = s.page.words[i];
                const float x = (w.x0 + w.x1) / 2, y = w.y - 0.3f * w.size;
                cells[i] = -1;
                for (const Lattice& t : s.tables)
                    if (w.turn == turn && x > t.x[0] && x < t.x.back() && y > t.y[0] && y < t.y.back()) {
                        const int c = (int)(std::upper_bound(t.x.begin(), t.x.end(), x) - t.x.begin()) - 1, r = (int)(std::upper_bound(t.y.begin(), t.y.end(), y) - t.y.begin()) - 1;
                        cells[i] = t.base + t.owner[(size_t)(r * t.columns() + c)];
                        break;
                    }
            }
            // The lines of a drawing hold no text, or only in one place.
            const size_t before = s.tables.size();
            s.tables.erase(std::remove_if(s.tables.begin(), s.tables.end(), [&](const Lattice& t) {
                int one = -1;
                for (const int c : cells)
                    if (c >= t.base && c < t.base + t.columns() * t.rows()) {
                        const int column = (c - t.base) % t.columns();
                        if (one >= 0 && column != one)
                            return false;
                        one = column;
                    }
                return true;
            }), s.tables.end());
            if (s.tables.size() == before)
                break;
        }
        s.across.erase(std::remove_if(s.across.begin(), s.across.end(), [&](const PdfRule& r) {
            return std::any_of(s.tables.begin(), s.tables.end(), [&](const Lattice& t) { return r.at > t.y[0] - 3 && r.at < t.y.back() + 3 && r.from < t.x.back() && r.to > t.x[0]; });
        }), s.across.end());
    }

    // ---- Text ----

    // Puts the words of a line after the ones that are there.
    void add_words(const Sheet1& s, const Line& l, std::vector<Span>& to, bool skip_mark, uint8_t without = 0)
    {
        std::string piece;
        bool first = true;
        for (int i = l.first; i >= 0; i = s.next[(size_t)i]) {
            if (skip_mark && i == l.first)
                continue;
            const PdfWord& w = s.page.words[(size_t)i];
            uint8_t style = w.style;
            if (w.size < 0.85f * l.size && std::abs(w.y - l.y) > 0.08f * l.size)
                style |= w.y < l.y ? kSuper : kSub;
            style &= (uint8_t)~without;
            static const std::string kNone;
            const std::string& link = w.link && w.link <= s.page.links.size() ? in.link(s.page.links[w.link - 1u]) : kNone;
            piece.assign(text(s, i), w.count);
            // The bullets of the Symbol and Wingdings fonts.
            for (size_t at = 0; (at = piece.find('\xEF', at)) != std::string::npos; at++)
                if (at + 2 < piece.size() && (uint8_t)piece[at + 1] >= 0x80 && (uint8_t)piece[at + 1] < 0x84)
                    piece.replace(at, 3, "\xE2\x80\xA2");
            if (!first && !to.empty()) {
                const PdfWord& b = s.page.words[(size_t)before_];
                if (w.space || w.x0 - b.x1 > 0.15f * std::min(w.size, b.size)) {
                    const bool same = to.back().link == link;
                    add_text(to, " ", same ? (uint8_t)(to.back().style & style & ~(kSuper | kSub)) : 0, same ? link : kNone);
                }
            }
            add_text(to, piece, style, link);
            in.used += piece.size() + (to.back().text.size() == piece.size() ? kSpanBytes : 0);
            before_ = i;
            first = false;
        }
    }
    int before_ = 0;

    // Before the next line: a space, or nothing when the word was cut.
    void join_line(const Sheet1& s, const Line& next, std::vector<Span>& to)
    {
        if (to.empty() || to.back().text.empty())
            return;
        std::string& t = to.back().text;
        size_t cut = t.size() - 1;
        while (cut && ((uint8_t)t[cut] & 0xC0) == 0x80)
            cut--;
        const char *p = t.data() + cut, *q = text(s, next.first);
        const uint32_t end = next_utf8(p, t.data() + t.size()), start = next_utf8(q, q + s.page.words[(size_t)next.first].count);
        const char before = cut ? t[cut - 1] : ' ';
        if ((end == '-' || end == 0x2010) && ((start >= 'a' && start <= 'z') || (start >= 0xDF && start < 0x250)) && ((before >= 'a' && before <= 'z') || (uint8_t)before >= 0x80))
            t.resize(cut);
        else if (!(asian(end) && asian(start)) && end != ' ')
            t += ' ';
    }

    float first_word(const Sheet1& s, const Line& l) const
    {
        const PdfWord& w = s.page.words[(size_t)l.first];
        return w.x1 - w.x0;
    }

    // The paragraphs of a column, or of a cell.
    void paragraphs(Sheet1& s, const std::vector<Item>& items, std::vector<Block>& out, std::vector<About>& seen, std::vector<Block>& tables, bool cell, float cell_x0 = 0, float cell_x1 = 0)
    {
        float left = kEnd, right = -kEnd;
        std::vector<std::pair<int, int>> steps; // distances between lines, in hundredths of the size
        std::vector<float> ends; // of all the lines: justified text has the same one many times
        const Line* a = nullptr;
        for (const Item& i : items) {
            if (i.kind != Item::Text) {
                a = nullptr;
                continue;
            }
            const Line& l = s.lines[(size_t)i.index];
            left = std::min(left, l.x0), right = std::max(right, l.x1);
            ends.push_back(l.x1);
            if (a && std::abs(a->size - l.size) < 0.05f * l.size && l.y - a->y > 0.8f * l.size && l.y - a->y < 2.6f * l.size) {
                const int step = (int)((l.y - a->y) / l.size * 50 + 0.5f) * 2;
                auto k = std::find_if(steps.begin(), steps.end(), [&](const std::pair<int, int>& p) { return p.first == step; });
                if (k == steps.end())
                    steps.push_back({step, 1});
                else
                    k->second++;
            }
            a = &l;
        }
        std::sort(ends.begin(), ends.end());
        if (cell)
            left = cell_x0, right = std::max(right, cell_x1 - (std::min(left, right) - cell_x0));
        std::pair<int, int> most = {0, 0};
        for (const auto& k : steps)
            if (k.second > most.second || (k.second == most.second && k.first < most.first))
                most = k;
        if (most.second >= 3 && !cell)
            pitch = (float)most.first / 100;
        const float usual = most.second >= 3 ? (float)most.first / 100 : pitch;

        a = nullptr;
        bool open = false, all_short = true, centered = false;
        float start = 0, rest = 0; // where its first line starts, and the others
        const auto close = [&] { open = false; };
        for (size_t n = 0; n < items.size(); n++) {
            const Item& i = items[n];
            if (i.kind != Item::Text) {
                close();
                a = nullptr;
                About info;
                info.x0 = i.x0, info.x1 = i.x1;
                if (i.kind == Item::Table) {
                    if ((size_t)i.index < open_.size())
                        info.open_start = open_[(size_t)i.index].first, info.open_end = open_[(size_t)i.index].second;
                    out.push_back(std::move(tables[(size_t)i.index]));
                } else {
                    const PdfPicture& p = s.page.pictures[(size_t)i.index];
                    const int image = read_picture(p);
                    if (image < 0)
                        continue;
                    Block b;
                    b.spans.emplace_back();
                    b.spans[0].image = image;
                    out.push_back(std::move(b));
                }
                seen.push_back(info);
                continue;
            }
            const Line& l = s.lines[(size_t)i.index];
            // The end of the lines of its group, that can be narrower than the column.
            float end = right;
            {
                float widest = l.x1;
                int count = 1;
                for (size_t k = n; k-- > 0 && count < 12 && items[k].kind == Item::Text; count++) {
                    const Line &u = s.lines[(size_t)items[k].index], &v = s.lines[(size_t)items[k + 1].index];
                    if (v.y - u.y > (usual * 1.2f + 0.05f) * v.size || std::abs(u.size - v.size) > 0.05f * v.size)
                        break;
                    widest = std::max(widest, u.x1);
                }
                for (size_t k = n + 1; k < items.size() && count < 24 && items[k].kind == Item::Text; k++, count++) {
                    const Line &u = s.lines[(size_t)items[k - 1].index], &v = s.lines[(size_t)items[k].index];
                    if (v.y - u.y > (usual * 1.2f + 0.05f) * v.size || std::abs(u.size - v.size) > 0.05f * v.size)
                        break;
                    widest = std::max(widest, v.x1);
                }
                if (count >= 4 && widest - left > 0.6f * (right - left))
                    end = widest;
            }
            const float middle = (left + right) / 2, wide = right - left;
            // Lines that start at the same place are not centered, wherever they end.
            const auto beside = [&](size_t k) {
                if (k >= items.size() || items[k].kind != Item::Text)
                    return false;
                const Line& o = s.lines[(size_t)items[k].index];
                return std::abs(o.x0 - l.x0) < 1 && std::abs(o.x1 - l.x1) > 2 && std::abs(o.y - l.y) < 3 * l.size;
            };
            const bool center = !cell && std::abs((l.x0 + l.x1) / 2 - middle) < 0.006f * wide + 1 && l.x0 - left > 0.04f * wide && !beside(n + 1) && !beside(n - 1);
            const bool to_right = !cell && !center && right - l.x1 < 0.01f * wide + 1 && l.x0 - left > 0.35f * wide;
            enum { New, Space, Break, Same } join = New;
            if (open && a) {
                About& info = seen.back();
                const float step = l.y - a->y, size = std::max(l.size, a->size);
                const bool margin = !cell && std::lower_bound(ends.begin(), ends.end(), a->x1 + 0.7f) - std::lower_bound(ends.begin(), ends.end(), a->x1 - 0.7f) > 2;
                const bool shorter = !margin && a->x1 + first_word(s, l) + 0.3f * l.size < end - 0.6f * l.size;
                const bool also = end - l.x1 > 0.22f * (end - left);
                if (std::abs(step) < 0.3f * size)
                    join = Same;
                else if (std::abs(l.size - a->size) > 0.08f * size && info.lines && !(l.size < a->size && l.words < 2))
                    join = New;
                else if (l.mono && a->mono)
                    join = step < 4 * size ? Break : New;
                else if (l.mono != a->mono || (l.bold != a->bold && (l.bold || info.bold)))
                    join = l.mono == a->mono && !shorter && (!info.bold || s.page.words[(size_t)l.first].style & kBold) && step < (usual * 1.2f + 0.05f) * size ? Space : New;
                else if (step > (usual * 1.2f + 0.05f) * size || step < 0 || (l.mark && l.mark < 4 && !cell))
                    join = New;
                else if (centered || center)
                    join = centered && center ? (shorter ? Break : Space) : New;
                else if (info.lines > 1 && std::abs(l.x0 - rest) > 0.8f * size)
                    join = New;
                else if (info.lines == 1 && l.x0 - std::max(start, out.back().kind == BlockKind::ListItem ? l.x0 : start) > 0.8f * size)
                    join = shorter ? New : Space;
                else if (!shorter)
                    join = Space;
                else
                    join = all_short && also ? Break : New;
                if (join == Space)
                    all_short = false;
                if (join == New && l.mark == 0 && out.back().kind == BlockKind::ListItem && info.lines == 1 && step < (usual * 1.2f + 0.05f) * size && l.x0 > a->x0 + 0.5f * size)
                    join = Break;
            }
            if (join == New) {
                Block b;
                About info;
                info.size = l.size;
                info.bold = info.mono = true;
                info.x0 = l.x0, info.x1 = l.x1;
                b.align = center ? 1 : to_right ? 2 : 0;
                if (l.mark && l.mark < 3 && !cell && !l.mono) {
                    b.kind = BlockKind::ListItem;
                    b.align = 0;
                    b.ordered = l.mark == 2;
                    b.number = l.number;
                    const float at = l.dot < 0 ? l.x0 : l.dot;
                    while (!indents.empty() && indents.back() > at + 4)
                        indents.pop_back();
                    if (indents.empty() || indents.back() < at - 4)
                        indents.push_back(at);
                    b.level = (uint8_t)std::min<size_t>(indents.size() - 1, kMaxListLevel);
                } else if (!cell && !indents.empty() && l.x0 < indents[0] + 4) {
                    indents.clear();
                }
                out.push_back(std::move(b));
                seen.push_back(info);
                open = all_short = true;
                centered = center;
                start = l.mark ? l.text : l.x0;
            } else if (seen.back().lines == 1 && join != Same) {
                rest = l.x0;
            }
            Block& b = out.back();
            About& info = seen.back();
            if (join == Break)
                add_text(b.spans, "\n", b.spans.empty() ? 0 : b.spans.back().style);
            else if (join != New)
                join_line(s, l, b.spans);
            if (l.mono && !cell && l.x0 > left + 1) { // the indentation of a program
                const PdfWord& w = s.page.words[(size_t)l.first];
                const float letter = (w.x1 - w.x0) / (float)std::max(1u, count_chars(text(s, l.first), w.count));
                if (letter > 0.5f && join != Same)
                    add_text(b.spans, std::string((size_t)std::min(100.0f, (l.x0 - left) / letter + 0.5f), ' '), kCode);
            }
            add_words(s, l, b.spans, b.kind == BlockKind::ListItem && join == New && l.dot < 0);
            info.lines += join != Same;
            info.chars += l.chars;
            info.bold = info.bold && l.bold;
            info.mono = info.mono && l.mono;
            info.x0 = std::min(info.x0, l.x0), info.x1 = std::max(info.x1, l.x1);
            info.full = end - l.x1 < 0.15f * (end - left);
            a = &l;
        }
    }

    // ---- Tables ----

    // Where the text of each cell is, to know what goes to the right.
    struct Side {
        size_t row, column, at; // at: its place in the row
        float x0, x1;
    };
    std::vector<Side> sides_;

    TableCell make_cell(Sheet1& s, std::vector<int>& lines, float x0, float x1, size_t row, size_t column, size_t at)
    {
        std::vector<Item> items;
        std::stable_sort(lines.begin(), lines.end(), [&](int a, int b) { return s.lines[(size_t)a].y < s.lines[(size_t)b].y; });
        for (size_t i = 0, n; i < lines.size(); i = n) { // the pieces of each line, from left to right
            for (n = i + 1; n < lines.size() && s.lines[(size_t)lines[n]].y - s.lines[(size_t)lines[i]].y < 0.3f * s.lines[(size_t)lines[i]].size; n++)
                ;
            std::sort(lines.begin() + (ptrdiff_t)i, lines.begin() + (ptrdiff_t)n, [&](int a, int b) { return s.lines[(size_t)a].x0 < s.lines[(size_t)b].x0; });
            for (size_t k = i; k < n; k++) {
                const Line& l = s.lines[(size_t)lines[k]];
                items.push_back({l.x0, l.x1, l.y - 0.8f * l.size, l.y + 0.2f * l.size, Item::Text, lines[k]});
            }
        }
        std::vector<Block> blocks, none;
        std::vector<About> seen;
        paragraphs(s, items, blocks, seen, none, true, x0, x1);
        TableCell c;
        if (!items.empty()) {
            Side side = {row, column, at, kEnd, -kEnd};
            for (const Item& i : items)
                side.x0 = std::min(side.x0, i.x0), side.x1 = std::max(side.x1, i.x1);
            sides_.push_back(side);
        }
        for (Block& b : blocks) {
            if (!c.spans.empty())
                add_text(c.spans, "\n", c.spans.back().style);
            for (Span& p : b.spans) {
                if (c.spans.empty())
                    c.spans.push_back(std::move(p));
                else if (p.image < 0)
                    add_text(c.spans, p.text, p.style, p.link);
            }
        }
        return c;
    }

    void finish_table(Block& b)
    {
        b.kind = BlockKind::Table;
        // Amounts go to the right, as they were.
        std::stable_sort(sides_.begin(), sides_.end(), [](const Side& a, const Side& o) { return a.column < o.column; });
        for (size_t i = 0, end; i < sides_.size(); i = end) {
            float l0 = kEnd, l1 = -kEnd, r0 = kEnd, r1 = -kEnd;
            size_t n = 0;
            for (end = i; end < sides_.size() && sides_[end].column == sides_[i].column; end++) {
                const Side& k = sides_[end];
                if (!k.row)
                    continue;
                l0 = std::min(l0, k.x0), l1 = std::max(l1, k.x0), r0 = std::min(r0, k.x1), r1 = std::max(r1, k.x1);
                n++;
            }
            for (size_t k = i; k < end && n > 1 && r1 - r0 < 2.5f && l1 - l0 > 4; k++)
                if (sides_[k].row < b.rows.size() && sides_[k].at < b.rows[sides_[k].row].size())
                    b.rows[sides_[k].row][sides_[k].at].align = 2;
        }
        sides_.clear();
        // The first row has the names when the others have amounts and it does not.
        if (b.rows.size() < 2)
            return;
        bool names = true, bold = true, amounts = false;
        for (const TableCell& c : b.rows[0]) {
            names = names && !is_amount(plain_text(c.spans));
            for (const Span& p : c.spans)
                bold = bold && (p.style & kBold || p.text.find_first_not_of(" \n") == std::string::npos);
        }
        for (size_t r = 1; r < b.rows.size() && !amounts; r++)
            for (const TableCell& c : b.rows[r])
                amounts = amounts || is_amount(plain_text(c.spans));
        b.header = names && (amounts || bold);
        if (b.header && bold)
            for (TableCell& c : b.rows[0])
                for (Span& p : c.spans)
                    p.style &= (uint8_t)~kBold;
    }

    Block lattice_table(Sheet1& s, const Lattice& t)
    {
        const int columns = t.columns(), rows = t.rows();
        std::vector<std::vector<int>> cells((size_t)(columns * rows));
        for (size_t i = 0; i < s.lines.size(); i++) {
            const int c = s.lines[i].cell - t.base;
            if (c >= 0 && c < columns * rows)
                cells[(size_t)c].push_back((int)i);
        }
        Block b;
        for (int r = 0; r < rows; r++) {
            const auto own = [&](int a, int c) { return t.owner[(size_t)(a * columns + c)]; };
            // Some tables only have lines between the columns: each line of text is then a row.
            std::vector<float> places;
            size_t shared = 0, all = 0, loose = 0;
            bool plain = true;
            for (int c = 0; c < columns; c++) {
                plain = plain && own(r, c) / columns == r && (r + 1 == rows || own(r + 1, c) != own(r, c));
                if (own(r, c) != r * columns + c)
                    continue;
                std::vector<int>& in_it = cells[(size_t)(r * columns + c)];
                for (size_t i = 0; i < in_it.size(); i++) {
                    const Line& l = s.lines[(size_t)in_it[i]];
                    bool known = false;
                    for (const float y : places)
                        known = known || std::abs(y - l.y) < 0.3f * l.size;
                    if (known)
                        shared++;
                    else if (places.size() < 400)
                        places.push_back(l.y);
                    all++;
                    if (i) {
                        const Line& k = s.lines[(size_t)in_it[i - 1]];
                        loose += t.x[(size_t)c + 1] - t.x[(size_t)c] - (k.x1 - k.x0) > first_word(s, l) + 1.5f * l.size;
                    }
                }
            }
            std::sort(places.begin(), places.end());
            const bool split = plain && places.size() >= 3 && places.size() < 400 && shared * 10 >= places.size() * 7 && loose * 10 >= (all - std::min(all, (size_t)columns)) * 8;
            for (size_t part = 0; part < (split ? places.size() : 1); part++) {
                b.rows.emplace_back();
                for (int c = 0; c < columns; c++) {
                    if (own(r, c) != r * columns + c)
                        continue;
                    int right = c, bottom = r;
                    while (right + 1 < columns && own(r, right + 1) == own(r, c))
                        right++;
                    while (bottom + 1 < rows && own(bottom + 1, c) == own(r, c))
                        bottom++;
                    std::vector<int> mine;
                    for (const int i : cells[(size_t)(r * columns + c)])
                        if (!split || std::abs(s.lines[(size_t)i].y - places[part]) < 0.3f * s.lines[(size_t)i].size)
                            mine.push_back(i);
                    b.rows.back().push_back(make_cell(s, mine, t.x[(size_t)c], t.x[(size_t)right + 1], b.rows.size() - 1, right > c ? (size_t)(columns + c) : (size_t)c, b.rows.back().size()));
                    b.rows.back().back().colspan = (uint16_t)(right - c + 1);
                    b.rows.back().back().rowspan = (uint16_t)(split ? 1 : bottom - r + 1);
                    in.used += kCellBytes;
                }
            }
        }
        // Rows and columns that hold nothing are the space between double lines.
        for (size_t r = b.rows.size(); r-- > 0;) {
            bool empty = true;
            for (const TableCell& c : b.rows[r])
                empty = empty && c.spans.empty() && c.rowspan == 1;
            if (empty && b.rows.size() > 1 && r < (size_t)rows && b.rows.size() == (size_t)rows && t.y[r + 1] - t.y[r] < 6) {
                bool inside = false; // of a merged cell that starts before
                for (int c = 0; c < columns; c++)
                    inside = inside || t.owner[r * (size_t)columns + (size_t)c] / columns != (int)r;
                if (!inside)
                    b.rows.erase(b.rows.begin() + (ptrdiff_t)r);
            }
        }
        finish_table(b);
        return b;
    }

    // ---- Columns ----

    struct Strip { // things that share some height
        std::vector<Item> items;
        std::vector<Span1> free; // where nothing is, from side to side
        float top, bottom, size;
        size_t groups;           // pieces with space between them
    };

    // The places with nothing in both.
    static std::vector<Span1> meet(const std::vector<Span1>& a, const std::vector<Span1>& b, float least)
    {
        std::vector<Span1> out;
        for (size_t i = 0, k = 0; i < a.size() && k < b.size();) {
            const Span1 s = {std::max(a[i].from, b[k].from), std::min(a[i].to, b[k].to)};
            if (s.to - s.from >= least)
                out.push_back(s);
            (a[i].to < b[k].to ? i : k)++;
        }
        return out;
    }

    static std::vector<Span1> gaps(std::vector<Span1>& used, float least)
    {
        std::vector<Span1> out;
        std::sort(used.begin(), used.end(), [](const Span1& a, const Span1& b) { return a.from < b.from; });
        float at = -kEnd;
        for (const Span1& u : used) {
            if (u.from - at >= least)
                out.push_back({at, u.from});
            at = std::max(at, u.to);
        }
        out.push_back({at, kEnd});
        return out;
    }

    std::vector<Strip> strips(const Sheet1& s, std::vector<Item>& items)
    {
        std::vector<Strip> out;
        std::stable_sort(items.begin(), items.end(), By<Item>{&Item::top});
        for (const Item& i : items) {
            if (out.empty() || i.top > out.back().bottom - 0.3f * std::min(i.bottom - i.top, out.back().bottom - out.back().top)) {
                out.emplace_back();
                out.back().top = i.top;
                out.back().bottom = i.bottom;
            }
            out.back().bottom = std::max(out.back().bottom, i.bottom);
            out.back().items.push_back(i);
        }
        for (Strip& t : out) {
            std::vector<Span1> used;
            t.size = 0;
            for (const Item& i : t.items) {
                used.push_back({i.x0, i.x1});
                if (i.kind == Item::Text)
                    t.size = std::max(t.size, s.lines[(size_t)i.index].size);
            }
            t.size = t.size ? t.size : 10;
            t.free = gaps(used, 0.8f * t.size);
            t.groups = t.free.size() - 1;
            if (t.groups < 2)
                continue;
            // Two cells can be almost together, so any space between words can be the one between columns.
            used.clear();
            for (const Item& i : t.items) {
                if (i.kind != Item::Text) {
                    used.push_back({i.x0, i.x1});
                    continue;
                }
                const Line& l = s.lines[(size_t)i.index];
                for (int w = l.first; w >= 0; w = s.next[(size_t)w])
                    used.push_back({s.page.words[(size_t)w].x0, s.page.words[(size_t)w].x1});
            }
            t.free = gaps(used, 0.4f * t.size);
        }
        return out;
    }

    static Span1 side(const Strip& t)
    {
        Span1 s = {kEnd, -kEnd};
        for (const Item& i : t.items)
            s.from = std::min(s.from, i.x0), s.to = std::max(s.to, i.x1);
        return s;
    }

    // Divides the lines that go over the space between two columns.
    void divide(Sheet1& s, Strip& t, const std::vector<Span1>& between)
    {
        for (size_t k = 0; k < t.items.size(); k++) {
            if (t.items[k].kind != Item::Text)
                continue;
            const Line whole = s.lines[(size_t)t.items[k].index];
            for (const Span1& g : between) {
                if (whole.x0 > g.from || whole.x1 < g.to)
                    continue;
                int before = -1;
                for (int w = whole.first; w >= 0; before = w, w = s.next[(size_t)w]) {
                    if (before < 0 || s.page.words[(size_t)w].x0 < g.to - 0.01f || s.page.words[(size_t)before].x1 > g.from + 0.01f)
                        continue;
                    Line a = whole, b = whole;
                    a.last = before;
                    b.first = w;
                    a.x1 = s.page.words[(size_t)before].x1;
                    b.x0 = b.text = s.page.words[(size_t)w].x0;
                    b.mark = 0;
                    a.words = b.words = a.chars = b.chars = 0;
                    s.next[(size_t)before] = -1;
                    for (Line* l : {&a, &b})
                        for (int i = l->first; i >= 0; i = s.next[(size_t)i]) {
                            l->words++;
                            l->chars += count_chars(text(s, i), s.page.words[(size_t)i].count);
                        }
                    s.lines[(size_t)t.items[k].index] = a;
                    Item right = t.items[k];
                    t.items[k].x1 = a.x1;
                    right.x0 = b.x0;
                    right.index = (int)s.lines.size();
                    s.lines.push_back(b);
                    t.items.push_back(right);
                    break;
                }
                if (s.lines[(size_t)t.items[k].index].x1 < whole.x1)
                    break; // the rest is in the new one, that comes later
            }
        }
    }

    static size_t column_of(const std::vector<Span1>& between, float x)
    {
        size_t c = 0;
        while (c < between.size() && x > (between[c].from + between[c].to) / 2)
            c++;
        return c;
    }

    // True when the line before had room for the first word of this one, so it is not the same paragraph.
    bool had_room(const Sheet1& s, const Line& a, const Line& b, const Span1& column) const
    {
        return is_amount(line_text(s, a)) || std::max(column.to - a.x1, a.x0 - column.from) > first_word(s, b) + 1.5f * b.size;
    }

    // Where the rows start when each one has paragraphs: the space between them is at the same height in all the columns, even
    // if they do not have the same number of lines. Empty when it is not so.
    std::vector<size_t> paragraph_rows(const Sheet1& s, const std::vector<Strip>& all, size_t from, size_t to, const std::vector<Span1>& between) const
    {
        const size_t columns = between.size() + 1;
        std::vector<float> spaces;
        std::vector<Span1> edges(columns, Span1{kEnd, -kEnd});
        for (size_t i = from; i < to; i++) {
            if (i > from)
                spaces.push_back(all[i].top - all[i - 1].bottom);
            for (const Item& t : all[i].items) {
                if (t.kind != Item::Text)
                    return {};
                Span1& e = edges[column_of(between, (t.x0 + t.x1) / 2)];
                e.from = std::min(e.from, t.x0), e.to = std::max(e.to, t.x1);
            }
        }
        if (spaces.size() < 5)
            return {};
        std::nth_element(spaces.begin(), spaces.begin() + (ptrdiff_t)(spaces.size() / 4), spaces.end());
        const float usual = spaces[spaces.size() / 4];
        std::vector<size_t> starts;
        size_t good = 0, uneven = 0, pairs = 0, room = 0, apart = 0;
        for (size_t i = from, end; i < to; i = end) {
            starts.push_back(i);
            std::vector<const Line*> last(columns);
            std::vector<size_t> lines(columns), at(columns);
            for (end = i; end < to && (end == i || all[end].top - all[end - 1].bottom < usual + 0.45f * all[end].size); end++)
                for (const Item& t : all[end].items) {
                    const size_t c = column_of(between, (t.x0 + t.x1) / 2);
                    const Line& l = s.lines[(size_t)t.index];
                    if (last[c] && std::abs(last[c]->y - l.y) < 0.3f * l.size)
                        continue;
                    apart += last[c] && at[c] + 1 < end && l.y - last[c]->y - l.size > usual + 0.45f * l.size; // a space that the other columns do not have
                    if (last[c] && last[c]->bold == l.bold) {
                        pairs++;
                        room += had_room(s, *last[c], l, edges[c]);
                    }
                    last[c] = &l;
                    at[c] = end;
                    lines[c]++;
                }
            size_t cells = 0, most = 0, least = (size_t)-1;
            for (const size_t n : lines)
                if (n)
                    cells++, most = std::max(most, n), least = std::min(least, n);
            good += cells > 1;
            uneven += cells > 1 && most > 1 && least < most;
        }
        if (starts.size() < 3 || good * 10 < starts.size() * 7 || uneven < 2 || uneven * 4 < starts.size() || room * 4 > pairs || apart * 3 > starts.size())
            return {};
        return starts;
    }

    // Rows that keep their columns, without lines.
    bool loose_table(Sheet1& s, std::vector<Strip>& all, size_t from, size_t to, const std::vector<Span1>& between, const std::vector<size_t>& starts, Block& b)
    {
        const size_t columns = between.size() + 1;
        size_t good = 0, filled = 0, amounts = 0;
        std::vector<std::vector<std::vector<int>>> rows;
        std::vector<float> ends;
        float usual = 0;
        std::vector<float> steps;
        for (size_t i = from + 1; i < to; i++)
            steps.push_back(all[i].bottom - all[i - 1].bottom);
        if (!steps.empty()) {
            std::nth_element(steps.begin(), steps.begin() + (ptrdiff_t)(steps.size() / 2), steps.end());
            usual = steps[steps.size() / 2];
        }
        std::vector<Span1> edges(columns, Span1{kEnd, -kEnd});
        for (size_t i = from; i < to; i++) {
            std::vector<std::vector<int>> row(columns);
            size_t cells = 0;
            bool text_only = true;
            for (const Item& t : all[i].items) {
                if (t.kind != Item::Text)
                    return false;
                const size_t c = column_of(between, (t.x0 + t.x1) / 2);
                cells += row[c].empty();
                row[c].push_back(t.index);
                edges[c].from = std::min(edges[c].from, t.x0);
                edges[c].to = std::max(edges[c].to, t.x1);
                const Line& l = s.lines[(size_t)t.index];
                const bool amount = is_amount(line_text(s, l));
                amounts += amount;
                text_only = text_only && !amount;
            }
            // Text that did not fit goes on in the next line.
            const bool more = !starts.empty() ? !std::binary_search(starts.begin(), starts.end(), i) : !rows.empty() && row[0].empty() && text_only && cells < columns && all[i].bottom - ends.back() < std::min(1.45f * all[i].size, usual * 1.1f + 1) &&
                              std::all_of(row.begin(), row.end(), [&](const std::vector<int>& c) { return c.empty() || !rows.back()[(size_t)(&c - &row[0])].empty(); });
            if (more) {
                for (size_t c = 0; c < columns; c++)
                    rows.back()[c].insert(rows.back()[c].end(), row[c].begin(), row[c].end());
                ends.back() = all[i].bottom;
                continue;
            }
            rows.push_back(std::move(row));
            ends.push_back(all[i].bottom);
        }
        for (const std::vector<std::vector<int>>& row : rows) {
            const size_t cells = columns - (size_t)std::count_if(row.begin(), row.end(), [](const std::vector<int>& c) { return c.empty(); });
            good += cells > 1;
            filled += cells;
        }
        if (good < 2 || good * 2 < rows.size() || filled * 5 < rows.size() * columns * 2 || (columns == 2 && rows.size() < 3 && !amounts) || (!amounts && rows.size() < 3))
            return false;
        for (auto& row : rows) {
            b.rows.emplace_back();
            for (size_t c = 0; c < columns; c++) {
                b.rows.back().push_back(make_cell(s, row[c], edges[c].from, edges[c].to, b.rows.size() - 1, c, c));
                in.used += kCellBytes;
            }
        }
        finish_table(b);
        return true;
    }

    // True for columns of text, that are read one after the other.
    bool is_text(const Sheet1& s, const std::vector<Strip>& all, size_t from, size_t to, const std::vector<Span1>& between) const
    {
        const size_t columns = between.size() + 1;
        struct Column { size_t lines = 0, chars = 0, wide = 0; float x0 = kEnd, x1 = -kEnd; };
        std::vector<Column> c(columns);
        size_t uneven = 0;
        for (size_t i = from; i < to; i++)
            for (const Item& t : all[i].items) {
                Column& k = c[column_of(between, (t.x0 + t.x1) / 2)];
                k.x0 = std::min(k.x0, t.x0), k.x1 = std::max(k.x1, t.x1);
            }
        for (size_t i = from; i < to; i++) {
            std::vector<float> places(columns, -kEnd);
            bool several = false, other = false;
            for (const Item& t : all[i].items) {
                const size_t at = column_of(between, (t.x0 + t.x1) / 2);
                other = other || t.kind != Item::Text;
                several = several || (places[at] > -kEnd && std::abs(places[at] - t.bottom) > 0.4f * all[i].size);
                places[at] = t.bottom;
                if (t.kind != Item::Text)
                    continue;
                c[at].lines++;
                c[at].chars += s.lines[(size_t)t.index].chars;
                c[at].wide += t.x1 - t.x0 > 0.6f * (c[at].x1 - c[at].x0);
            }
            uneven += several || other;
        }
        size_t prose = 0;
        for (const Column& k : c)
            prose += k.lines >= 3 && k.chars >= 22 * k.lines && k.wide * 10 >= k.lines * 6;
        return prose >= 2 || uneven * 3 > to - from;
    }

    void flow(Sheet1& s, std::vector<Item> items, std::vector<Block>& out, std::vector<About>& seen, std::vector<Block>& tables, int depth)
    {
        std::vector<Strip> all = strips(s, items);
        std::vector<Item>().swap(items);
        std::vector<Item> waiting; // of only one column
        const auto flush = [&] {
            paragraphs(s, waiting, out, seen, tables, false);
            waiting.clear();
        };
        for (size_t i = 0; i < all.size();) {
            size_t end = i + 1;
            std::vector<Span1> between;
            const float least = std::max(5.0f, 0.75f * all[i].size);
            // The lines of two columns of text can be at different heights.
            bool apart = false;
            std::vector<Span1> both;
            if (all[i].groups == 1 && end < all.size() && all[end].top - all[i].bottom < 0.05f * all[i].size && all[i].items[0].kind == Item::Text) {
                for (size_t k = i; k <= end; k++)
                    for (const Item& t : all[k].items)
                        both.push_back({t.x0, t.x1});
                apart = gaps(both, least).size() > 2;
            }
            if ((all[i].groups > 1 || apart) && depth < 8) {
                std::vector<Span1> used;
                for (size_t k = i; k < i + 1 + apart; k++)
                    for (const Item& t : all[k].items)
                        used.push_back({t.x0, t.x1});
                between = gaps(used, least);
                const auto inner = [](std::vector<Span1> g) {
                    g.erase(std::remove_if(g.begin(), g.end(), [](const Span1& x) { return x.from <= -kEnd || x.to >= kEnd; }), g.end());
                    return g;
                };
                between = inner(between);
                size_t chars = 0, cells = 0;
                for (; end < all.size(); end++) {
                    for (const Item& t : all[end - 1].items)
                        if (t.kind == Item::Text) {
                            chars += s.lines[(size_t)t.index].chars;
                            cells++;
                        }
                    std::vector<Span1> now = inner(meet(between, all[end].free, least));
                    if (now.size() < between.size() && end - i >= 3 && chars < 25 * cells && end + 1 < all.size()) {
                        // One wide row in the middle of a table.
                        if (all[end + 1].groups > 1 && inner(meet(between, all[end + 1].free, least)).size() == between.size() && all[end + 1].top - all[end].bottom < 1.5f * all[end].size)
                            now = between;
                    }
                    if (now.empty())
                        break;
                    // This one has columns that the ones above do not know.
                    std::vector<Span1> own;
                    for (const Item& t : all[end].items)
                        own.push_back({t.x0, t.x1});
                    if (end - i < 3 && inner(gaps(own, least)).size() > now.size())
                        break;
                    // Something else comes after a table: another one, a heading, or what is far from it.
                    const float far_ = all[end].top - all[end - 1].bottom;
                    if (chars < 25 * cells && !apart && (all[end].items[0].kind == Item::Table || far_ > 2.5f * all[end].size || (all[end].groups < 2 && (far_ > 0.9f * all[end].size || std::abs(all[end].size - all[end - 1].size) > 0.1f * all[end].size))))
                        break;
                    between.swap(now);
                }
                // The last rows with only one thing are what comes after a table.
                while (end > i + 1 && all[end - 1].groups < 2 && chars < 25 * cells)
                    end--;
                // The same for two columns of text: the last lines are of the first one, or come after both.
                size_t tail = end;
                while (tail > i + 1 && all[tail - 1].groups < 2 && side(all[tail - 1]).to < between[0].to)
                    tail--;
                for (size_t k = tail; k < end && !between.empty(); k++)
                    if (all[k].top - all[k - 1].bottom > 0.6f * all[k].size) {
                        bool wide = false;
                        for (size_t j = k; j < end; j++)
                            wide = wide || side(all[j]).to - side(all[i]).from > 0.85f * (between[0].from - side(all[i]).from);
                        if (end < all.size() || !wide)
                            end = k;
                    }
            }
            if (end - i < 2 || between.empty()) {
                waiting.insert(waiting.end(), all[i].items.begin(), all[i].items.end());
                i++;
                continue;
            }
            for (size_t k = i; k < end; k++)
                divide(s, all[k], between);
            const std::vector<size_t> starts = paragraph_rows(s, all, i, end, between);
            if (starts.empty() && is_text(s, all, i, end, between)) {
                flush();
                std::vector<std::vector<Item>> columns(between.size() + 1);
                for (size_t k = i; k < end; k++)
                    for (const Item& t : all[k].items)
                        columns[column_of(between, (t.x0 + t.x1) / 2)].push_back(t);
                for (std::vector<Item>& c : columns) {
                    const size_t from = out.size();
                    flow(s, std::move(c), out, seen, tables, depth + 1);
                    if (&c != &columns[0] && from && from < out.size() && continues(out[from - 1], seen[from - 1], out[from], seen[from])) {
                        out.erase(out.begin() + (ptrdiff_t)from);
                        seen.erase(seen.begin() + (ptrdiff_t)from);
                    }
                }
            } else {
                Block b;
                if (loose_table(s, all, i, end, between, starts, b)) {
                    flush();
                    About info;
                    info.x0 = kEnd, info.x1 = -kEnd;
                    for (size_t k = i; k < end; k++)
                        for (const Item& t : all[k].items)
                            info.x0 = std::min(info.x0, t.x0), info.x1 = std::max(info.x1, t.x1);
                    out.push_back(std::move(b));
                    seen.push_back(info);
                } else {
                    for (size_t k = i; k < end; k++) {
                        std::stable_sort(all[k].items.begin(), all[k].items.end(), By<Item>{&Item::x0});
                        waiting.insert(waiting.end(), all[k].items.begin(), all[k].items.end());
                    }
                }
            }
            i = end;
        }
        flush();
    }

    // ---- Tables with lines only between their rows ----

    // The last one, because the next page can have only one more row of it.
    struct Ruled {
        float x0 = 0, x1 = 0;
        std::string names; // its first row
        std::vector<Span1> between;
        std::vector<uint8_t> titled; // columns where the cells start with a title
    };
    Ruled ruled_;
    std::vector<std::pair<bool, bool>> open_; // the tables of the page without a line over their first row, or under the last one

    struct Band { // what is between two lines
        std::vector<Item> items, titles; // titles: bigger or bolder than the rest, so they can go over the next column
        float y0 = -kEnd, y1 = kEnd;     // the lines
        float cut = kEnd;                // where something that is not of the table starts
        bool good = true;
        bool empty() const { return items.empty() && titles.empty(); }
        std::vector<Item> all(float Item::*by) const
        {
            std::vector<Item> out = items;
            out.insert(out.end(), titles.begin(), titles.end());
            std::stable_sort(out.begin(), out.end(), By<Item>{by});
            return out;
        }
        // Leaves what is before a height, and returns what is after it.
        Band split(float at)
        {
            Band rest;
            for (std::vector<Item> Band::*list : {&Band::items, &Band::titles})
                for (size_t k = (this->*list).size(); k-- > 0;)
                    if (((this->*list)[k].top + (this->*list)[k].bottom) / 2 > at) {
                        (rest.*list).push_back((this->*list)[k]);
                        (this->*list).erase((this->*list).begin() + (ptrdiff_t)k);
                    }
            rest.y1 = y1;
            rest.good = good;
            return rest;
        }
        // The distance from its first line to its text, and the largest one inside of it.
        std::pair<float, float> room(float size) const
        {
            float first = 0.9f * size, inside = 0.6f * size, at = y0;
            for (const Item& i : all(&Item::top)) {
                float& most = at > y0 ? inside : first;
                most = std::max(most, std::min(i.top - at + 1, 2.5f * size));
                at = std::max(at, i.bottom);
            }
            return {first, inside};
        }
        // Where the text that is next to the line above ends, or where the one next to the line below starts.
        float end_of(std::pair<float, float> room) const
        {
            float at = y0;
            for (const Item& i : all(&Item::top)) {
                if (i.top - at > (at > y0 ? room.second : room.first))
                    return (at + i.top) / 2;
                at = std::max(at, i.bottom);
            }
            return kEnd;
        }
        float start_of(std::pair<float, float> room) const
        {
            const std::vector<Item> list = all(&Item::bottom);
            float at = y1;
            for (size_t k = list.size(); k-- > 0; at = std::min(at, list[k].top))
                if (at - list[k].bottom > (at < y1 ? room.second : room.first))
                    return (at + list[k].bottom) / 2;
            return -kEnd;
        }
    };

    static std::vector<Span1> inner(std::vector<Span1> g, float least)
    {
        g.erase(std::remove_if(g.begin(), g.end(), [&](const Span1& x) { return x.from <= -kEnd || x.to >= kEnd || x.to - x.from < least; }), g.end());
        return g;
    }

    static std::string line_text(const Sheet1& s, const Line& l)
    {
        std::string out;
        for (int w = l.first; w >= 0; w = s.next[(size_t)w])
            out.append(text(s, w), s.page.words[(size_t)w].count);
        return out;
    }

    // Where nothing of the band is.
    static std::vector<Span1> free_of(const Sheet1& s, const Band& b, float least)
    {
        std::vector<Span1> used;
        const auto add = [&](const Item& i) {
            for (int w = s.lines[(size_t)i.index].first; w >= 0; w = s.next[(size_t)w])
                used.push_back({s.page.words[(size_t)w].x0, s.page.words[(size_t)w].x1});
        };
        for (const Item& i : b.items)
            add(i);
        const std::vector<Span1> free = inner(gaps(used, least), least);
        for (const Item& i : b.titles)
            if (std::none_of(free.begin(), free.end(), [&](const Span1& g) { return i.x0 < g.from + 1 && i.x1 > g.to - 1; }))
                add(i);
        return gaps(used, least);
    }

    // The lines of each column. A title goes to the one that it covers most.
    static std::vector<std::vector<int>> cells_of(const Band& b, const std::vector<Span1>& between, const std::vector<Span1>& edges)
    {
        std::vector<std::vector<int>> out(between.size() + 1);
        for (const Item& i : b.items)
            out[column_of(between, (i.x0 + i.x1) / 2)].push_back(i.index);
        for (const Item& i : b.titles) {
            size_t best = column_of(between, i.x0);
            float most = 0;
            for (size_t c = 0; c < edges.size(); c++) {
                const float both = std::min(i.x1, edges[c].to) - std::max(i.x0, edges[c].from);
                if (both > most)
                    most = both, best = c;
            }
            out[best].push_back(i.index);
        }
        return out;
    }

    static size_t filled(const std::vector<std::vector<int>>& cells)
    {
        return (size_t)std::count_if(cells.begin(), cells.end(), [](const std::vector<int>& c) { return !c.empty(); });
    }

    // Finds them, and puts each one in the place of its lines of text.
    void ruled_tables(Sheet1& s, std::vector<Item>& items, std::vector<Block>& tables)
    {
        const std::vector<PdfRule>& rules = s.across; // from the top
        if (rules.size() < 3 || rules.size() > 2000)
            return;
        struct Group {
            PdfRule r;
            std::vector<float> y;
        };
        std::vector<Group> groups;
        for (const PdfRule& r : rules) {
            auto g = std::find_if(groups.begin(), groups.end(), [&](const Group& o) { return std::abs(o.r.from - r.from) < 3 && std::abs(o.r.to - r.to) < 3; });
            if (g == groups.end())
                g = groups.insert(g, Group{r, {}});
            g->y.push_back(r.at);
        }
        // The lines of a row can have a cut between its columns.
        for (size_t i = 0; i < groups.size(); i++)
            for (size_t k = 0; k < groups.size(); k++) {
                Group &a = groups[i], &b = groups[k];
                const size_t n = std::min(a.y.size(), b.y.size());
                const float gap = std::max(a.r.from, b.r.from) - std::min(a.r.to, b.r.to);
                if (i == k || n < 3 || gap < 0 || gap > 40 || !std::equal(a.y.begin(), a.y.begin() + (ptrdiff_t)n, b.y.begin(), [](float u, float v) { return std::abs(u - v) < 1.5f; }))
                    continue;
                a.r.from = std::min(a.r.from, b.r.from), a.r.to = std::max(a.r.to, b.r.to);
                if (b.y.size() > n)
                    a.y = b.y;
                b.y.clear();
                k = (size_t)-1;
            }
        std::vector<Span1> over; // tops of the pictures that have text on them, and where they start
        for (const PdfPicture& i : s.page.pictures)
            if (i.y1 - i.y0 < 0.6f * s.page.height && std::any_of(items.begin(), items.end(), [&](const Item& t) { return t.kind == Item::Text && t.x0 > i.x0 && t.x1 < i.x1 && t.top > i.y0 && t.bottom < i.y1; }))
                over.push_back({i.y0, i.x0});
        for (const Group& g : groups) {
            const PdfRule r = g.r;
            const std::vector<float>& y = g.y;
            if (y.size() < 3 || y.size() > 500 || r.to - r.from < 60)
                continue;
            // The names of the columns can be before the first line, and the last row after the last one.
            std::vector<Band> bands(y.size() + 1);
            std::vector<float> sizes;
            size_t bold = 0;
            for (const Item& i : items) {
                if (i.x1 < r.from - 3 || i.x0 > r.to + 3)
                    continue;
                const float at = (i.top + i.bottom) / 2;
                Band& b = bands[(size_t)(std::upper_bound(y.begin(), y.end(), at) - y.begin())];
                if (i.kind != Item::Text || i.x0 < r.from - 6 || i.x1 > r.to + 6) {
                    b.cut = std::min(b.cut, i.top);
                    continue;
                }
                if (b.items.size() < 1000)
                    b.items.push_back(i);
                else
                    b.good = false;
                if (at > y[0] && at < y.back()) {
                    const Line& l = s.lines[(size_t)i.index];
                    sizes.insert(sizes.end(), std::min(l.chars, 200u), l.size);
                    bold += l.bold ? std::min(l.chars, 200u) : 0;
                }
            }
            if (sizes.empty())
                continue;
            std::nth_element(sizes.begin(), sizes.begin() + (ptrdiff_t)(sizes.size() / 2), sizes.end());
            const float size = sizes[sizes.size() / 2];
            for (const Span1& o : over)
                if (o.to < r.to) {
                    Band& b = bands[(size_t)(std::upper_bound(y.begin(), y.end(), o.from + 1) - y.begin())];
                    b.cut = std::min(b.cut, o.from);
                }
            for (size_t k = 0; k < bands.size(); k++) {
                Band& b = bands[k];
                b.y0 = k ? y[k - 1] : -kEnd, b.y1 = k < y.size() ? y[k] : kEnd;
                if (!k || b.cut >= kEnd)
                    continue;
                for (const PdfRule& o : rules) // the box of what is there
                    if (o.at > y[k - 1] + 2 && o.at < b.cut && std::min(o.to, r.to) - std::max(o.from, r.from) > 0.5f * (r.to - r.from))
                        b.cut = o.at;
                b.items.erase(std::remove_if(b.items.begin(), b.items.end(), [&](const Item& i) { return i.bottom > b.cut + 1; }), b.items.end());
                b.good = !b.items.empty();
            }
            for (Band& b : bands)
                for (size_t k = b.items.size(); k-- > 0;) {
                    const Line& l = s.lines[(size_t)b.items[k].index];
                    if (l.size > 1.08f * size || (l.bold && bold * 3 < sizes.size() * 2)) {
                        b.titles.push_back(b.items[k]);
                        b.items.erase(b.items.begin() + (ptrdiff_t)k);
                    }
                }
            // Over the first line and under the last one, only what is next to them.
            std::pair<float, float> after = bands[1].room(size);
            after.first = std::max(after.first, 1.3f * size);
            bands[0] = bands[0].split(bands[0].start_of(after));
            bands.back().split(bands.back().end_of(bands[bands.size() - 2].room(size)));
            for (size_t i = 0; i < bands.size();)
                i = bands[i].empty() || !bands[i].good ? i + 1 : ruled_table(s, bands, i, size, r, items, tables);
        }
    }

    // The table that starts in a band. Returns the band where to go on.
    size_t ruled_table(Sheet1& s, std::vector<Band>& bands, size_t from, float size, const PdfRule& r, std::vector<Item>& items, std::vector<Block>& tables)
    {
        // The first one can have the names, that do not always keep inside of their columns.
        if (from && from + 1 < bands.size()) { // what is between two tables
            const float at = bands[from].start_of({kEnd, bands[from + 1].room(size).second + 0.3f * size});
            const float cut = bands[from].cut;
            if (at > -kEnd)
                bands[from] = bands[from].split(at);
            bands[from].cut = cut;
        }
        Band& head = bands[from];
        const bool real = !head.titles.empty() && !head.items.empty() && from; // titles over their text: it is a row as the others
        std::vector<int> big_ones;
        for (const Item& i : head.titles)
            big_ones.push_back(i.index);
        head.titles.insert(head.titles.end(), head.items.begin(), head.items.end());
        head.items.clear();
        std::stable_sort(head.titles.begin(), head.titles.end(), By<Item>{&Item::x0});
        std::string names;
        for (const Item& i : head.titles)
            names += line_text(s, s.lines[(size_t)i.index]) + '\t';
        const bool known = head.titles.size() > 1 && names == ruled_.names && std::abs(ruled_.x0 - r.from) < 3 && std::abs(ruled_.x1 - r.to) < 3;

        const float least = std::max(5.0f, 0.75f * size), thin = known ? 3 : 0.4f * size;
        std::vector<Span1> between(1, Span1{-kEnd, kEnd});
        if (known)
            between = ruled_.between;
        size_t to = from + 1;
        for (size_t have = between.size(), rows = 0; to < bands.size() && bands[to].good && bands[to - 1].cut >= kEnd; to++) {
            const Band& b = bands[to];
            if (b.items.size() + b.titles.size() < 2) // a name for the rows that come
                continue;
            std::vector<Span1> now = meet(between, free_of(s, b, thin), thin);
            size_t left = known ? now.size() : inner(now, least).size();
            const auto bad = [&] { return !left || (left < have && (known || rows > 1)); };
            if (to > from + 1) { // it can be the last row, with what comes after the table
                Band row = b, rest = row.split(b.end_of(bands[to - 1].room(size)));
                const std::vector<Item> first = rest.all(&Item::top);
                if (!row.empty() && !first.empty() && (bad() || std::any_of(rest.titles.begin(), rest.titles.end(), [&](const Item& i) { return i.index == first[0].index; }))) {
                    now = meet(between, free_of(s, row, thin), thin);
                    left = known ? now.size() : inner(now, least).size();
                    if (!bad()) {
                        rest.cut = row.cut;
                        row.cut = 0;
                        bands[to] = std::move(row);
                        bands.insert(bands.begin() + (ptrdiff_t)to + 1, std::move(rest));
                    }
                }
            }
            if (bad())
                break;
            between.swap(now);
            have = left;
            rows++;
        }
        if (!known)
            between = inner(between, least);
        if (between.empty())
            return from + 1;
        // What crosses from a column to the next one is text, not names.
        std::vector<Span1> own, over;
        for (const Item& i : bands[from].titles) {
            own.clear();
            for (int w = s.lines[(size_t)i.index].first; w >= 0; w = s.next[(size_t)w])
                own.push_back({s.page.words[(size_t)w].x0, s.page.words[(size_t)w].x1});
            const std::vector<Span1> free = gaps(own, 0.4f * size);
            for (const Span1& g : between)
                if (i.x0 < g.from && i.x1 > g.to && std::none_of(free.begin(), free.end(), [&](const Span1& f) { return f.from < g.to && f.to > g.from; }))
                    return from + 1;
            over.insert(over.end(), own.begin(), own.end());
        }
        // A whole name can be between two columns of amounts: it is of the first one that has none.
        over = gaps(over, 0.4f * size);
        float named = -kEnd; // where the column before ends
        for (Span1& g : between) {
            const Span1 whole = g;
            for (const Span1& f : over)
                if (std::min(f.to, whole.to) - std::max(f.from, whole.from) > 1) {
                    g = {std::max(f.from, whole.from), std::min(f.to, whole.to)};
                    if (f.from > named) // there is something between both
                        break;
                }
            named = g.to;
        }
        {
            Strip t;
            t.items = bands[from].titles;
            divide(s, t, between);
            if (t.items.size() > bands[from].titles.size()) { // the page has the new pieces too, whatever this is
                items.erase(std::remove_if(items.begin(), items.end(), [&](const Item& i) { return i.kind == Item::Text && std::any_of(t.items.begin(), t.items.end(), [&](const Item& o) { return o.index == i.index; }); }), items.end());
                items.insert(items.end(), t.items.begin(), t.items.end());
                bands[from].titles.swap(t.items);
            }
        }

        std::vector<Span1> edges;
        std::vector<std::vector<std::vector<int>>> cells;
        const auto arrange = [&] {
            edges.assign(between.size() + 1, Span1{kEnd, -kEnd});
            for (size_t k = from; k < to; k++)
                for (const Item& i : bands[k].items) {
                    Span1& e = edges[column_of(between, (i.x0 + i.x1) / 2)];
                    e.from = std::min(e.from, i.x0), e.to = std::max(e.to, i.x1);
                }
            cells.clear();
            for (size_t k = from; k < to; k++)
                cells.push_back(cells_of(bands[k], between, edges));
        };
        arrange();
        // A name that is not over its amounts would have a column for itself.
        for (size_t c = 0; !known && c <= between.size() && !between.empty(); c++) {
            size_t n = 0, row = 0;
            for (size_t k = 0; k < cells.size(); k++)
                if (!cells[k][c].empty())
                    n++, row = k;
            if (n > 1 || cells.size() < 4)
                continue;
            const bool right = c < between.size() && (!n || cells[row][c + 1].empty());
            if (!right && (!c || (n && !cells[row][c - 1].empty())))
                continue;
            between.erase(between.begin() + (ptrdiff_t)(right ? c : c - 1));
            arrange();
            c = (size_t)-1;
        }
        const size_t columns = between.size() + 1;
        // It starts and ends with a row that has several things.
        while (!cells.empty() && filled(cells.back()) < 2)
            cells.pop_back(), to--;
        while (!cells.empty() && filled(cells[0]) < 2)
            cells.erase(cells.begin()), from++;

        size_t rows = 0, good = 0, closed = 0, several = 0, loose = 0;
        std::vector<size_t> titled(columns), texts(columns);
        const auto is_title = [&](size_t k, int line) { return k == from && real ? std::find(big_ones.begin(), big_ones.end(), line) != big_ones.end() : std::any_of(bands[k].titles.begin(), bands[k].titles.end(), [&](const Item& t) { return t.index == line; }); };
        for (size_t k = from; k < to; k++) {
            const std::vector<std::vector<int>>& row = cells[k - from];
            const size_t n = filled(row);
            rows += n > 0;
            good += n > 1;
            closed += n > 1 && k > from && k + 1 < bands.size();
            std::vector<std::pair<float, bool>> starts; // of what can be more rows: their height, and if the one before had room
            for (size_t c = 0; c < columns; c++) {
                std::vector<int> mine = row[c];
                std::stable_sort(mine.begin(), mine.end(), [&](int a, int b) { return s.lines[(size_t)a].y < s.lines[(size_t)b].y; });
                const size_t big = (size_t)std::count_if(mine.begin(), mine.end(), [&](int i) { return is_title(k, i); });
                texts[c] += (k > from || real) && big < mine.size();
                titled[c] += (k > from || real) && big && big < mine.size();
                // Several rows between two lines: they have the same height in all the columns, and some does not fill its own.
                for (size_t j = 1; j < mine.size(); j++) {
                    const Line &a = s.lines[(size_t)mine[j - 1]], &b = s.lines[(size_t)mine[j]];
                    bool also = false;
                    for (size_t o = 0; o < columns && !also; o++)
                        for (const int i : row[o])
                            also = also || (o != c && std::abs(s.lines[(size_t)i].y - b.y) < 0.3f * b.size);
                    if (!also || a.bold != b.bold || std::abs(a.size - b.size) > 0.05f * b.size)
                        continue;
                    const bool room = had_room(s, a, b, edges[c]);
                    auto at = std::find_if(starts.begin(), starts.end(), [&](const std::pair<float, bool>& o) { return std::abs(o.first - b.y) < 0.3f * b.size; });
                    if (at == starts.end())
                        at = starts.insert(at, {b.y, false});
                    at->second = at->second || room;
                }
            }
            several += starts.size();
            loose += (size_t)std::count_if(starts.begin(), starts.end(), [](const std::pair<float, bool>& o) { return o.second; });
        }
        if (loose * 4 > several)
            return std::max(to, from + 1);
        if (!good || (!known && (rows < 3 || closed < 2 || good * 10 < rows * 6)))
            return from + 1;
        if (!known) {
            ruled_.titled.clear();
            for (size_t c = 0; c < columns; c++)
                ruled_.titled.push_back(titled[c] > 1 && titled[c] * 10 >= texts[c] * 7);
            ruled_.x0 = r.from, ruled_.x1 = r.to;
            ruled_.names = names;
        }
        ruled_.between = between;

        Block b;
        std::vector<int> used;
        float top = kEnd, bottom = -kEnd;
        for (size_t k = from; k < to; k++) {
            if (bands[k].empty())
                continue;
            Strip t;
            t.items.swap(bands[k].items);
            divide(s, t, between);
            bands[k].items.swap(t.items);
            std::vector<std::vector<int>> row = cells_of(bands[k], between, edges);
            for (const std::vector<Item>* list : {&bands[k].items, &bands[k].titles})
                for (const Item& i : *list) {
                    count_size(table_sizes_, s.lines[(size_t)i.index].size, s.lines[(size_t)i.index].chars);
                    used.push_back(i.index);
                    top = std::min(top, i.top), bottom = std::max(bottom, i.bottom);
                }
            b.rows.emplace_back();
            std::vector<TableCell>& out = b.rows.back();
            for (size_t c = 0; c < columns; c++) {
                if (what.tables && ruled_.titled[c]) { // in a workbook, a column of its own
                    std::vector<int> title;
                    for (size_t j = row[c].size(); (k > from || real) && j-- > 0;)
                        if (is_title(k, row[c][j])) {
                            title.push_back(row[c][j]);
                            row[c].erase(row[c].begin() + (ptrdiff_t)j);
                        }
                    out.push_back(make_cell(s, title, edges[c].from, edges[c].to, b.rows.size() - 1, out.size(), out.size()));
                }
                out.push_back(make_cell(s, row[c], edges[c].from, edges[c].to, b.rows.size() - 1, out.size(), out.size()));
                in.used += 2 * kCellBytes;
            }
        }
        finish_table(b);
        open_.resize(tables.size() + 1);
        open_.back() = {!from, to == bands.size()};
        std::sort(used.begin(), used.end());
        items.erase(std::remove_if(items.begin(), items.end(), [&](const Item& i) { return i.kind == Item::Text && std::binary_search(used.begin(), used.end(), i.index); }), items.end());
        tables.push_back(std::move(b));
        items.push_back({r.from, r.to, top, bottom, Item::Table, (int)tables.size() - 1});
        return to;
    }

    // ---- Pages ----

    int read_picture(const PdfPicture& p)
    {
        const std::string name = std::to_string(p.object);
        const auto known = pictures.find(name);
        if (known != pictures.end())
            return known->second;
        std::vector<uint8_t> data;
        const PictureStatus status = pdf_picture(file, p.object, in.image_room, &data);
        int image = -1;
        if (status == PictureStatus::Ok)
            image = add_image_data(in, std::move(data), p.x1 - p.x0, p.y1 - p.y0);
        else if (status == PictureStatus::Unknown)
            in.note(L"Some images are in a format that only PDF programs read, and were left out. Convert the PDF to PNG to have them");
        pictures[name] = image;
        return image;
    }

    static void add_margin(const Sheet1& s, const Line& l, Margin& m)
    {
        bool digit = false;
        for (int i = l.first; i >= 0; i = s.next[(size_t)i])
            for (uint32_t k = 0; k < s.page.words[(size_t)i].count; k++) {
                const char c = text(s, i)[k];
                const bool d = c >= '0' && c <= '9';
                m.letters = m.letters || (c | 32) >= 'a' || (uint8_t)c >= 0x80;
                if (!d || !digit)
                    m.text = (m.text ^ (uint8_t)(d ? '#' : c)) * 1099511628211ull;
                if (d && !digit)
                    m.numbers.push_back(0);
                if (d)
                    m.numbers.back() = m.numbers.back() * 10 + (c - '0');
                digit = d;
            }
        m.pieces++;
    }

    // Turns the page if its text goes to a side, finds the lines, and what can be a header.
    void prepare(Sheet1& s)
    {
        PageView& p = s.page;
        letters += p.letters;
        unknown += p.unknown;
        drawn += p.drawn;
        cut = cut || p.cut;
        size_t turns[5] = {};
        for (const PdfWord& w : p.words)
            turns[w.turn] += w.count;
        const int turn = (int)(std::max_element(turns, turns + 4) - turns);
        if (turn) {
            const float dx = turn == 2 ? -1 : 0, dy = turn == 1 ? 1 : turn == 3 ? -1 : 0;
            for (PdfRule& r : p.rules) {
                float x0 = r.vertical ? r.at : r.from, y0 = r.vertical ? r.from : r.at, x1 = r.vertical ? r.at : r.to, y1 = r.vertical ? r.to : r.at;
                const float u0 = x0 * dx + y0 * dy, v0 = y0 * dx - x0 * dy, u1 = x1 * dx + y1 * dy, v1 = y1 * dx - x1 * dy;
                r.vertical = r.vertical == (turn == 2);
                r.at = r.vertical ? u0 : v0;
                r.from = r.vertical ? std::min(v0, v1) : std::min(u0, u1);
                r.to = r.vertical ? std::max(v0, v1) : std::max(u0, u1);
            }
            for (PdfPicture& i : p.pictures) {
                const float u0 = i.x0 * dx + i.y0 * dy, v0 = i.y0 * dx - i.x0 * dy, u1 = i.x1 * dx + i.y1 * dy, v1 = i.y1 * dx - i.x1 * dy;
                i = {i.object, std::min(u0, u1), std::min(v0, v1), std::max(u0, u1), std::max(v0, v1)};
            }
        }
        s.next.assign(p.words.size(), -1);
        std::vector<int> cells(p.words.size(), -1);
        find_tables(s);
        place_words(s, turn, cells);
        make_lines(s, cells, turn, s.lines);
        make_lines(s, cells, turn, s.others);
        std::vector<PdfRule>().swap(p.rules);
        for (Line& l : s.lines) {
            if (turn || p.dots.empty() || l.mark)
                continue;
            for (const PdfDot& d : p.dots)
                if (d.x1 < l.x0 && l.x0 - d.x1 < 2 * l.size && d.y < l.y && d.y > l.y - 0.7f * l.size && d.x1 - d.x0 < 0.7f * l.size) {
                    l.mark = 1;
                    l.dot = d.x0;
                    l.text = l.x0;
                    break;
                }
        }
        // Rows from the top and from the bottom.
        if (!turn && p.height > 0) {
            for (const bool top : {true, false}) {
                float at = -kEnd;
                int rows = 0;
                for (size_t i = 0; i < s.lines.size(); i++) {
                    const size_t k = top ? i : s.lines.size() - 1 - i;
                    const Line& l = s.lines[k];
                    if (top ? l.y > 0.14f * p.height : l.y < 0.86f * p.height)
                        break;
                    if (std::abs(l.y - at) > 0.3f * l.size && ++rows > 3)
                        break;
                    if (std::abs(l.y - at) > 0.3f * l.size) {
                        at = l.y;
                        s.margins.push_back({at, 14695981039346656037ull, {}, 0, top, false, s.number});
                    }
                    add_margin(s, l, s.margins.back());
                }
            }
        }
        s.ready = true;
    }

    // Leaves out the headers, footers and numbers of the pages.
    void drop_margins(Sheet1& s, const std::deque<Sheet1>& near_)
    {
        for (const Margin& m : s.margins) {
            bool before = false, after = false;
            for (const Sheet1& o : near_)
                for (const Margin& k : o.margins)
                    if (k.page != m.page && m.same(k))
                        (k.page < m.page ? before : after) = true;
            if ((!before && !after) || (!before && m.pieces > 2)) // the names of the columns of a table that starts here
                continue;
            const bool keep = s.number == first_page && m.letters;
            if (keep && m.top) // the head of a letter
                continue;
            dropped++;
            for (Line& l : s.lines)
                if (l.words && std::abs(l.y - m.y) <= 0.3f * l.size && l.cell < 0) {
                    if (keep) {
                        if (!last_words.empty())
                            add_text(last_words, "\n");
                        add_words(s, l, last_words, false);
                    }
                    l.words = 0;
                }
        }
        s.lines.erase(std::remove_if(s.lines.begin(), s.lines.end(), [](const Line& l) { return !l.words; }), s.lines.end());
    }

    void add_page(Sheet1& s, bool more)
    {
        std::vector<Block> tables, blocks;
        std::vector<About> seen;
        std::vector<Item> items;
        for (size_t i = 0; i < s.lines.size(); i++)
            if (s.lines[i].cell < 0) {
                const Line& l = s.lines[i];
                items.push_back({l.x0, l.x1, l.y - 0.8f * l.size, l.y + 0.2f * l.size, Item::Text, (int)i});
            }
        for (const Lattice& t : s.tables) {
            tables.push_back(lattice_table(s, t));
            items.push_back({t.x[0], t.x.back(), t.y[0], t.y.back(), Item::Table, (int)tables.size() - 1});
        }
        const float area = s.page.width * s.page.height;
        for (size_t i = 0; what.pictures && !what.tables && i < s.page.pictures.size(); i++) {
            const PdfPicture& p = s.page.pictures[i];
            const float w = p.x1 - p.x0, h = p.y1 - p.y0;
            if (w < 10 || h < 10 || !std::isfinite(w * h) || (s.page.letters > 30 && w * h > 0.7f * area)) // a mark, or the paper under the text
                continue;
            if (pictures.count(std::to_string(p.object)) && (p.y1 < 0.15f * s.page.height || p.y0 > 0.85f * s.page.height)) // the logo of every page
                continue;
            items.push_back({p.x0, p.x1, p.y0, p.y1, Item::Picture, (int)i});
        }
        open_.clear();
        ruled_tables(s, items, tables);
        flow(s, std::move(items), blocks, seen, tables, 0);
        // Turned text, that has no place among the others.
        s.lines.swap(s.others);
        items.clear();
        for (size_t i = 0; i < s.lines.size() && !what.tables; i++)
            items.push_back({s.lines[i].x0, s.lines[i].x1, 0, 0, Item::Text, (int)i});
        paragraphs(s, items, blocks, seen, tables, false);
        if (what.tables)
            for (size_t i = blocks.size(); i-- > 0;)
                if (blocks[i].kind != BlockKind::Table) {
                    // What is between two tables says that they are not the same one.
                    if (i && i + 1 < blocks.size())
                        seen[i + 1].lines = 1;
                    blocks.erase(blocks.begin() + (ptrdiff_t)i);
                    seen.erase(seen.begin() + (ptrdiff_t)i);
                }
        if (!blocks.empty())
            join_pages(s, blocks, seen, more);
        if (what.tables)
            join_numbered(s, blocks, seen);
        for (size_t i = 0; i < blocks.size(); i++) {
            seen[i].page = s.number;
            in.doc.blocks.push_back(std::move(blocks[i]));
            about.push_back(seen[i]);
        }
    }

    static std::string row_text(const std::vector<TableCell>& row)
    {
        std::string out;
        for (const TableCell& c : row)
            out += plain_text(c.spans) + '\t';
        return out;
    }

    // Joins a paragraph with its other half, that is in the next column or page.
    static bool continues(Block& last, About& a, Block& first, const About& b)
    {
        if ((last.kind != BlockKind::Paragraph && last.kind != BlockKind::ListItem) || first.kind != BlockKind::Paragraph || last.spans.empty() || first.spans.empty() || first.spans[0].image >= 0 || first.align)
            return false;
        const std::string end = last.spans.back().text, start = first.spans[0].text;
        const uint8_t c = start.empty() ? 0 : (uint8_t)start[0];
        if (end.empty() || strchr(".:;!?", end.back()) || !a.full || a.mono || a.bold != b.bold || std::abs(a.size - b.size) > 0.05f * b.size || !(isalnum(c) || c >= 0x80 || c == '('))
            return false;
        std::string& t = last.spans.back().text;
        if (t.back() == '-' && c >= 'a')
            t.pop_back();
        else
            t += ' ';
        append_spans(last.spans, std::move(first.spans));
        a.chars += b.chars;
        a.lines += b.lines;
        a.full = b.full;
        return true;
    }

    static size_t columns_of(const Block& b)
    {
        size_t most = 0;
        for (const auto& row : b.rows) {
            size_t n = 0;
            for (const TableCell& c : row)
                n += c.colspan;
            most = std::max(most, n);
        }
        return most;
    }

    static void append_rows(Block& to, Block& from, size_t first)
    {
        to.rows.insert(to.rows.end(), std::make_move_iterator(from.rows.begin() + (ptrdiff_t)first), std::make_move_iterator(from.rows.end()));
    }

    // In a workbook, a table with the same names whose numbers go on is the same one, whatever is between. The names can be
    // missing, because what repeats at the top of the pages is left out.
    void join_numbered(const Sheet1& s, std::vector<Block>& blocks, std::vector<About>& seen)
    {
        const auto number = [](const std::vector<TableCell>& row) {
            const std::string t = row.empty() ? std::string() : plain_text(row[0].spans);
            return t.empty() || t.size() > 9 || t.find_first_not_of("0123456789") != std::string::npos ? -1 : atoi(t.c_str());
        };
        for (size_t i = 0; i < blocks.size(); i++) {
            Block& b = blocks[i];
            const size_t start = b.header;
            if (b.kind != BlockKind::Table || b.rows.size() <= start || number(b.rows[start]) < 2)
                continue;
            for (size_t k = in.doc.blocks.size(); k-- > 0;) {
                Block& a = in.doc.blocks[k];
                if (a.kind != BlockKind::Table || a.rows.empty() || a.rows[0].size() != b.rows[0].size() || std::abs(about[k].x0 - seen[i].x0) > 3 || std::abs(about[k].x1 - seen[i].x1) > 3 || (start && row_text(a.rows[0]) != row_text(b.rows[0])))
                    continue;
                if (number(a.rows.back()) + 1 == number(b.rows[start])) {
                    append_rows(a, b, start);
                    about[k].page = s.number;
                    blocks.erase(blocks.begin() + (ptrdiff_t)i);
                    seen.erase(seen.begin() + (ptrdiff_t)i);
                    i--;
                }
                break;
            }
        }
    }

    // A paragraph or a table that goes on from the page before.
    void join_pages(const Sheet1& s, std::vector<Block>& blocks, std::vector<About>& seen, bool more)
    {
        if (in.doc.blocks.empty())
            return;
        Block& first = blocks[0];
        size_t at = in.doc.blocks.size() - 1;
        if (first.kind == BlockKind::Table) {
            Block& last = in.doc.blocks[at];
            if (last.kind == BlockKind::Table && about[at].page == s.number - 1 && columns_of(last) == columns_of(first) && std::abs(about[at].x0 - seen[0].x0) < 12) {
                size_t skip = row_text(first.rows[0]) == row_text(last.rows[0]);
                about[at].page = s.number;
                // Without a line at the end of a page nor at the start of the next one, it is a row that was cut.
                std::vector<TableCell>&up = last.rows.back(), &down = first.rows[0];
                const bool goes_on = up.size() == down.size() && std::any_of(down.begin(), down.end(), [&](const TableCell& c) {
                    return c.spans.empty() ? !up[(size_t)(&c - &down[0])].spans.empty() : c.spans[0].text[0] >= 'a' && c.spans[0].text[0] <= 'z';
                });
                if (!skip && seen[0].open_start && about[at].open_end && goes_on) {
                    for (size_t c = 0; c < up.size(); c++) {
                        if (!up[c].spans.empty() && !down[c].spans.empty())
                            up[c].spans.back().text += ' ';
                        append_spans(up[c].spans, std::move(down[c].spans));
                    }
                    skip = 1;
                }
                about[at].open_end = seen[0].open_end;
                append_rows(last, first, skip);
                blocks.erase(blocks.begin());
                seen.erase(seen.begin());
                return;
            }
        } else {
            for (int back = 0; at && back < 6 && about[at].page == s.number - 1 && about[at].size && about[at].size < 0.93f * seen[0].size; back++) // notes at the foot
                at--;
            if (about[at].page == s.number - 1 && continues(in.doc.blocks[at], about[at], first, seen[0])) {
                if (blocks.size() == 1) // it can go on in the next one too
                    about[at].page = s.number;
                blocks.erase(blocks.begin());
                seen.erase(seen.begin());
                return;
            }
        }
        if (more && !what.tables) { // the page before ended before its end
            Block b;
            b.kind = BlockKind::PageBreak;
            in.doc.blocks.push_back(std::move(b));
            about.emplace_back();
        }
    }

    // ---- The whole document ----

    static void count_size(std::vector<std::pair<int, size_t>>& sizes, float size, size_t chars)
    {
        const int n = (int)(size * 10 + 0.5f);
        auto k = std::find_if(sizes.begin(), sizes.end(), [&](const std::pair<int, size_t>& p) { return std::abs(p.first - n) <= 2; });
        if (k == sizes.end() && sizes.size() < 1000)
            sizes.push_back({n, chars});
        else if (k != sizes.end())
            k->second += chars;
    }
    std::vector<std::pair<int, size_t>> table_sizes_; // the ones of the tables with lines between their rows

    void find_headings()
    {
        std::vector<std::pair<int, size_t>> sizes; // in tenths of a point, and their letters
        size_t all = 0, mono = 0, bold = 0;
        for (const About& a : about) {
            if (!a.chars)
                continue;
            count_size(sizes, a.size, a.chars);
            all += a.chars;
            mono += a.mono ? a.chars : 0;
            bold += a.bold ? a.chars : 0;
        }
        if (sizes.empty())
            return;
        size_t in_tables = 0;
        for (const auto& k : table_sizes_)
            in_tables += k.second;
        for (size_t i = 0; i < table_sizes_.size() && in_tables > 4 * all; i++) // almost all of it is a table
            count_size(sizes, (float)table_sizes_[i].first / 10, table_sizes_[i].second);
        const float body = (float)std::max_element(sizes.begin(), sizes.end(), [](const std::pair<int, size_t>& a, const std::pair<int, size_t>& b) { return a.second < b.second; })->first / 10;
        const bool code = mono * 2 < all, strong = bold * 3 < all;
        std::vector<float> levels;
        const auto big = [&](size_t i) {
            const About& a = about[i];
            const BlockKind k = in.doc.blocks[i].kind;
            return a.size > 1.12f * body && a.chars && a.chars < 250 && a.lines < 5 && !a.mono && (k == BlockKind::Paragraph || (k == BlockKind::ListItem && in.doc.blocks[i].ordered));
        };
        for (size_t i = 0; i < about.size(); i++)
            if (big(i) && std::none_of(levels.begin(), levels.end(), [&](float s) { return std::abs(s - about[i].size) < 0.04f * s; }) && levels.size() < 1000)
                levels.push_back(about[i].size);
        std::sort(levels.begin(), levels.end(), std::greater<float>());
        for (size_t i = 0; i < about.size(); i++) {
            Block& b = in.doc.blocks[i];
            const About& a = about[i];
            if (code && a.mono && a.chars && b.kind == BlockKind::Paragraph && (a.lines > 1 || a.chars > 60)) {
                b.kind = BlockKind::Code;
                std::string t = plain_text(b.spans);
                // The lines keep the spaces that they have before the first one of all.
                size_t least = 1000;
                for (size_t at = 0; at < t.size(); at = std::min(t.find('\n', at), t.size()) + 1) {
                    const size_t from = std::min(t.find_first_not_of(' ', at), t.size());
                    if (from < t.size() && t[from] != '\n')
                        least = std::min(least, from - at);
                }
                for (size_t at = 0; least && least < 1000 && at < t.size(); at = std::min(t.find('\n', at), t.size()) + 1)
                    t.erase(at, std::min(least, std::min(t.find_first_not_of(' ', at), t.size()) - at));
                b.spans.assign(1, Span());
                b.spans[0].text = t;
                b.align = 0;
                continue;
            }
            if (!code)
                for (Span& p : b.spans)
                    p.style &= (uint8_t)~kCode;
            size_t level = 0;
            if (big(i)) {
                level = 1;
                while (level <= levels.size() && levels[level - 1] > a.size * 1.04f)
                    level++;
            } else if (strong && a.bold && a.chars && a.lines == 1 && a.chars < 120 && a.size > 0.97f * body && (b.kind == BlockKind::Paragraph || (b.ordered && (i + 1 == about.size() || in.doc.blocks[i + 1].kind != BlockKind::ListItem)))) {
                const std::string t = plain_text(b.spans);
                if (!strchr(".,;:", t.back()) && i + 1 < about.size())
                    level = levels.size() + 1;
            }
            if (!level)
                continue;
            if (b.kind == BlockKind::ListItem)
                b.spans.insert(b.spans.begin(), Span()), b.spans[0].text = std::to_string(b.number) + ". ";
            b.kind = BlockKind::Heading;
            b.ordered = false;
            b.level = (uint8_t)std::min<size_t>(level, 6);
            for (Span& p : b.spans)
                p.style &= (uint8_t)~kBold;
        }
    }

    bool run(const char* data, size_t size, const PdfHelp& help, std::wstring* error)
    {
        if (!file.open(data, size, what.password, help, in.stop, error))
            return false;
        if (!file.can_copy) {
            *error = L"The author of the PDF does not allow to copy its text. It can be converted with the password of the author, or to PNG and JPG without it";
            return false;
        }
        std::vector<int> wanted;
        if (!parse_pages(what.pages, (int)file.pages.size(), &wanted, error))
            return false;
        in.doc.title = file.text(file.info("Title"));
        if (!in.doc.title.compare(0, 17, "Microsoft Word - "))
            in.doc.title.erase(0, 17);
        std::replace_if(in.doc.title.begin(), in.doc.title.end(), [](char c) { return (uint8_t)c < 32; }, ' ');
        if (in.doc.title.find_first_not_of(' ') == std::string::npos)
            in.doc.title.clear();
        first_page = wanted.empty() ? 0 : wanted[0];
        // Two pages before and two after say what repeats. Only the ones to come are complete.
        std::deque<Sheet1> window;
        size_t next = 0, done = 0, base = 0;
        bool short_page = false;
        const auto stop = [this] { return in.stop && in.stop(); };
        while (done < wanted.size()) {
            while (next < wanted.size() && next <= done + 2) {
                window.emplace_back();
                Sheet1& s = window.back();
                s.number = wanted[next];
                if (!read_pdf_page(file, fonts, file.pages[(size_t)wanted[next]], stop, &s.page))
                    return false;
                prepare(s);
                next++;
            }
            Sheet1& s = window[done - base];
            drop_margins(s, window);
            float bottom = 0;
            for (const Line& l : s.lines)
                bottom = std::max(bottom, l.y);
            for (const PdfPicture& p : s.page.pictures)
                bottom = std::max(bottom, p.y1);
            const size_t blocks = in.doc.blocks.size();
            add_page(s, short_page);
            if (in.doc.blocks.size() > blocks)
                short_page = bottom < 0.72f * s.page.height;
            if (progress)
                progress((double)(done + 1) / (double)wanted.size());
            Sheet1 empty; // only what is at its margins is needed now
            empty.number = s.number;
            empty.margins.swap(s.margins);
            s = std::move(empty);
            done++;
            if (done - base > 2) {
                window.pop_front();
                base++;
            }
            if (in.stopped())
                return false;
        }
        find_headings();
        if (!last_words.empty() && !what.tables) {
            Block b;
            b.spans.swap(last_words);
            in.doc.blocks.push_back(std::move(b));
        }
        const bool pictures_only = letters < 10 && !what.tables && !in.doc.images.empty();
        if (!pictures_only && letters < 1) {
            *error = L"The PDF has no text: its pages are pictures or drawings, as when a paper is scanned. Convert it to PNG or JPG";
            return false;
        }
        if (pictures_only)
            in.note(L"The pages of the PDF are pictures, as when a paper is scanned, so their text cannot be edited");
        if (unknown * 20 > letters)
            in.note(L"The PDF does not say which letters some of its text has. They were replaced with \xFFFD");
        if (dropped && !what.tables)
            in.note(L"Headers, footers and page numbers that repeat were left out");
        if (drawn > 40 && !what.tables)
            in.note(L"Drawings and charts were left out. Convert the PDF to PNG to have them");
        if (cut)
            in.note(L"Some pages have too many things to read, so they are not complete");
        if (!what.tables)
            in.note(L"A PDF does not keep its paragraphs and tables, so they were found by their position. Check the result");
        finish_doc(in.doc);
        return true;
    }
    std::function<void(double)> progress;
};

} // namespace

bool read_pdf(const char* data, size_t size, const PdfRead& what, const PdfHelp& help, DocInput& in, std::wstring* error)
{
    Reader r(in, what);
    r.progress = what.progress;
    return r.run(data, size, help, error);
}
