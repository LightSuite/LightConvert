#include "plain.h"

#include <algorithm>
#include <cstring>

#include "text.h"

// Programs take a very long time with a paragraph of a hundred thousand lines.
static const int kMostLines = 500;

void read_plain(const std::string& text, DocInput& in)
{
    std::vector<Span> spans;
    int lines = 0;
    const auto finish = [&](BlockKind next) {
        if (!spans.empty()) {
            Block b;
            b.spans.swap(spans);
            in.doc.blocks.push_back(std::move(b));
        }
        if (next == BlockKind::PageBreak && !in.doc.blocks.empty()) {
            in.doc.blocks.emplace_back();
            in.doc.blocks.back().kind = next;
        }
        lines = 0;
    };
    in.used += 2 * text.size(); // the file, and its text in the document
    const char *p = text.data(), *end = p + text.size();
    std::string line;
    size_t count = 0;
    while (p < end) {
        if (!(++count & 1023) && in.stopped())
            return;
        const char* e = p;
        while (e < end && *e != '\n' && *e != '\r' && *e != '\f')
            e++;
        const char* last = e;
        while (last > p && (last[-1] == ' ' || last[-1] == '\t'))
            last--;
        // Several spaces in a row place things in columns. As hard spaces they stay in every format.
        line.clear();
        int column = 0;
        bool start = true;
        for (const char* s = p; s < last; s++) {
            start = start && (*s == ' ' || *s == '\t');
            const bool gap = *s == ' ' && (start || s[1] == ' ');
            const int width = *s == '\t' ? 4 - column % 4 : 1;
            if (*s == '\t' || gap) {
                for (int i = 0; i < width; i++)
                    line += "\xC2\xA0";
                in.used += (size_t)width * 2;
            } else {
                line += *s;
            }
            if (!((s - p + 1) & 0xFFFFF) && in.stopped())
                return;
            column += ((uint8_t)*s & 0xC0) == 0x80 ? 0 : width;
        }
        if (line.empty()) {
            finish(BlockKind::Paragraph);
        } else {
            if (lines++)
                add_text(spans, "\n");
            add_text(spans, line);
            if (lines >= kMostLines)
                finish(BlockKind::Paragraph);
        }
        if (e < end && *e == '\f')
            finish(BlockKind::PageBreak);
        p = e + (end - e > 1 && *e == '\r' && e[1] == '\n' ? 2 : 1);
    }
    finish(BlockKind::Paragraph);
    finish_doc(in.doc);
}

// ---- Writer ----

// Columns on the screen: two for Chinese, Japanese and Korean, none for what goes over a letter.
static size_t width_of(uint32_t c)
{
    if ((c >= 0x300 && c < 0x370) || (c >= 0x200B && c < 0x2010) || (c >= 0xFE00 && c < 0xFE10) || c == 0xAD)
        return 0;
    return (c >= 0x1100 && c < 0x1160) || (c >= 0x2E80 && c < 0xA4D0) || (c >= 0xAC00 && c < 0xD7A4) || (c >= 0xF900 && c < 0xFB00) || (c >= 0xFF00 && c < 0xFF61) || (c >= 0x1F300 && c < 0x1FA00) || (c >= 0x20000 && c < 0x40000) ? 2 : 1;
}

static std::string inline_plain(const std::vector<Span>& spans)
{
    std::string out;
    for (size_t i = 0; i < spans.size(); i++) {
        const Span& s = spans[i];
        if (s.image >= 0) {
            out += "[" + (s.text.empty() ? std::string("image") : s.text) + "]";
        } else {
            size_t at = 0;
            for (size_t hard; (hard = s.text.find("\xC2\xA0", at)) != std::string::npos; at = hard + 2) {
                out.append(s.text, at, hard - at);
                out += ' ';
            }
            out.append(s.text, at, std::string::npos);
        }
        // The address goes after the whole link.
        if (!s.link.empty() && s.link[0] != '#' && (i + 1 == spans.size() || spans[i + 1].link != s.link)) {
            std::string shown;
            for (size_t k = i + 1; k-- && spans[k].link == s.link && shown.size() < 4096;)
                shown = spans[k].text + shown;
            if (shown != s.link && "mailto:" + shown != s.link && "http://" + shown != s.link)
                out += " (" + s.link + ")";
        }
    }
    return out;
}

// Splits a cell into lines that fit in its column, one at a time: there can be millions.
struct Wrap {
    std::string text;
    size_t most, at = 0;
    const char* line = nullptr; // the last one, with its size and its width
    size_t size = 0, width = 0;
    bool ended = false;

    bool next()
    {
        if (ended)
            return false;
        const char *p = text.data() + at, *end = text.data() + text.size(), *cut = nullptr;
        line = p;
        width = 0;
        size_t cut_width = 0;
        while (p < end && *p != '\n') {
            if (*p == ' ') {
                cut = p;
                cut_width = width;
            }
            const char* before = p;
            const size_t w = width_of(next_utf8(p, end));
            if (width + w > most && before > line) {
                p = before;
                if (cut) {
                    p = cut + 1;
                    width = cut_width;
                }
                break;
            }
            width += w;
        }
        const bool line_end = p < end && *p == '\n';
        size = (size_t)((!line_end && p < end && cut && p == cut + 1 ? cut : p) - line);
        at = (size_t)(p - text.data()) + line_end;
        ended = at >= text.size();
        return true;
    }
};

// spare: the spaces that can still be used to put things in columns. A few long cells in a wide
// table could ask for gigabytes of them.
static bool write_table(std::string& out, const std::string& before, const Block& b, const Stop& over, size_t* spare)
{
    static const size_t kWidest = 48;
    const Grid g = make_grid(b);
    std::vector<size_t> widths(g.columns), starts(g.columns);
    for (const bool wide : {false, true}) // the cells over several columns go last
        for (const auto& row : g.rows) {
            if (over())
                return false;
            for (size_t c = 0; c < row.size(); c++) {
                if (!row[c].first || (row[c].cell->colspan > 1) != wide || (!wide && widths[c] >= kWidest))
                    continue;
                size_t most = 0, last = c, room = widths[c];
                for (Wrap w{inline_plain(row[c].cell->spans), kWidest}; most < kWidest && w.next();) {
                    if (over())
                        return false;
                    most = std::max(most, w.width);
                }
                while (++last < row.size() && last < c + row[c].cell->colspan)
                    room += widths[last] + 2;
                widths[last - 1] += most > room ? most - room : 0;
            }
        }
    for (size_t c = 1; c < g.columns; c++)
        starts[c] = starts[c - 1] + widths[c - 1] + 2;
    struct Cell {
        size_t column;
        uint8_t align;
        Wrap text;
    };
    std::vector<Cell> cells; // the ones of this row that have more lines
    for (size_t r = 0; r < g.rows.size(); r++) {
        for (size_t c = 0; c < g.rows[r].size(); c++) {
            const GridCell cell = g.rows[r][c];
            if (!cell.first)
                continue;
            size_t room = widths[c];
            for (size_t k = c + 1; k < g.columns && k < c + cell.cell->colspan; k++)
                room += widths[k] + 2;
            cells.push_back({c, cell.cell->align, {inline_plain(cell.cell->spans), room}});
        }
        do {
            if (over())
                return false;
            out += before;
            size_t at = 0;
            for (Cell& c : cells) {
                c.text.next();
                if (!c.text.size)
                    continue;
                const size_t free = widths[c.column] > c.text.width ? widths[c.column] - c.text.width : 0;
                const size_t start = starts[c.column] + (c.align == 2 ? free : c.align == 1 ? free / 2 : 0);
                size_t gap = start > at ? start - at : 0;
                if (gap > *spare) {
                    gap = std::min<size_t>(gap, 2);
                    *spare = 0;
                } else {
                    *spare -= gap;
                }
                out.append(gap, ' ');
                out.append(c.text.line, c.text.size);
                at = start + c.text.width;
            }
            out += '\n';
            cells.erase(std::remove_if(cells.begin(), cells.end(), [](const Cell& c) { return c.text.ended; }), cells.end());
        } while (!cells.empty());
        if (b.header && !r) {
            out += before;
            for (size_t c = 0; c < g.columns; c++)
                out += std::string(std::max<size_t>(widths[c], 1), '-') + (c + 1 < g.columns ? "  " : "\n");
        }
    }
    return true;
}

// Text files of Windows.
static std::string with_crlf(const std::string& s)
{
    std::string out;
    out.reserve(s.size() + s.size() / 32);
    for (const char c : s) {
        if (c == '\n')
            out += '\r';
        out += c;
    }
    return out;
}

std::string write_plain(const Doc& doc, const Stop& stop, std::vector<std::wstring>* notes, const TextSink& sink)
{
    std::string out;
    size_t steps = 0, spare = 64u << 20;
    bool ended = false;
    const TextSink lines = sink ? [&](const std::string& s) { return sink(with_crlf(s)); } : TextSink();
    const Stop over = [&] { return ended = ended || ((!(++steps & 255) || out.size() > kMuchText) && halt(stop, out, lines)); };
    Nesting nest;
    const auto nothing = [](const Nesting::Level&) {};
    BlockKind last = BlockKind::PageBreak;
    int last_level = 0;
    for (const Block& b : doc.blocks) {
        if (over())
            return "";
        const bool same = nest.move_to(b, nothing, nothing);
        const bool item = b.kind == BlockKind::ListItem;
        if (last != BlockKind::PageBreak && b.kind != BlockKind::PageBreak && !(item && last == BlockKind::ListItem && (same || b.level > last_level)))
            out += '\n';
        last = b.kind;
        last_level = b.level;
        std::string first = nest.prefix(nest.levels.size() - same), before = first;
        if (item) {
            std::string marker = b.ordered ? std::to_string(b.number) + ". " : "- ";
            if (same)
                nest.levels.pop_back();
            nest.levels.push_back({false, b.ordered, b.level, b.number, (int)marker.size(), 0});
            before = nest.prefix(nest.levels.size());
            if (b.check >= 0)
                marker += b.check ? "[x] " : "[ ] ";
            first += marker;
        }
        switch (b.kind) {
        case BlockKind::Rule: out += first + std::string(40, '-') + "\n"; continue;
        case BlockKind::PageBreak: out += '\f'; continue;
        case BlockKind::Table:
            if (!write_table(out, first, b, over, &spare))
                return "";
            continue;
        case BlockKind::Code: first = before += "    "; break;
        default: break;
        }
        const std::string text = b.kind == BlockKind::Code ? plain_text(b.spans) : inline_plain(b.spans);
        size_t widest = 0;
        const char *p = text.data(), *end = p + text.size();
        do {
            const char* nl = p < end ? (const char*)memchr(p, '\n', (size_t)(end - p)) : nullptr;
            const char* e = nl ? nl : end;
            if (over())
                return "";
            out += first;
            out.append(p, e);
            size_t width = 0;
            if (b.kind == BlockKind::Heading)
                for (const char* q = p; q < e;)
                    width += width_of(next_utf8(q, e));
            widest = std::max(widest, width);
            while (!out.empty() && out.back() == ' ')
                out.pop_back();
            out += '\n';
            first = before;
            p = nl ? nl + 1 : end;
        } while (p < end);
        if (b.kind == BlockKind::Heading && b.level < 3)
            out += before + std::string(std::min<size_t>(widest, 80), b.level == 1 ? '=' : '-') + "\n";
    }
    if (!spare)
        add_note(notes, L"Some tables are too wide to keep the columns of all their lines in place");
    return ended ? "" : with_crlf(out);
}
