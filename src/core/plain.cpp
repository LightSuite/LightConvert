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
            if (*s == '\t' || gap)
                for (int i = 0; i < width; i++)
                    line += "\xC2\xA0";
            else
                line += *s;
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

// Splits a cell into lines that fit in its column.
static std::vector<std::pair<std::string, size_t>> wrap(const std::string& s, size_t most)
{
    std::vector<std::pair<std::string, size_t>> out;
    const char *p = s.data(), *end = p + s.size();
    do {
        const char *from = p, *cut = nullptr;
        size_t width = 0, cut_width = 0;
        while (p < end && *p != '\n') {
            if (*p == ' ') {
                cut = p;
                cut_width = width;
            }
            const char* before = p;
            const size_t w = width_of(next_utf8(p, end));
            if (width + w > most && before > from) {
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
        const char* to = !line_end && p < end && cut && p == cut + 1 ? cut : p;
        out.emplace_back(std::string(from, to), width);
        p += line_end;
    } while (p < end);
    return out;
}

static void write_table(std::string& out, const std::string& before, const Block& b, const Stop& stop)
{
    static const size_t kWidest = 48;
    const Grid g = make_grid(b);
    std::vector<size_t> widths(g.columns);
    for (const bool wide : {false, true}) // the cells over several columns go last
        for (size_t r = 0; r < g.rows.size(); r++) {
            if (!(r & 255) && halt(stop, out.size()))
                return;
            const auto& row = g.rows[r];
            for (size_t c = 0; c < row.size(); c++) {
                if (!row[c].first || (row[c].cell->colspan > 1) != wide || (!wide && widths[c] >= kWidest))
                    continue;
                size_t most = 0, last = c, room = widths[c];
                for (const auto& l : wrap(inline_plain(row[c].cell->spans), kWidest))
                    most = std::max(most, l.second);
                while (++last < row.size() && last < c + row[c].cell->colspan)
                    room += widths[last] + 2;
                widths[last - 1] += most > room ? most - room : 0;
            }
        }
    std::vector<std::vector<std::pair<std::string, size_t>>> cells(g.columns);
    for (size_t r = 0; r < g.rows.size(); r++) {
        if (!(r & 255) && halt(stop, out.size()))
            return;
        size_t lines = 1;
        for (size_t c = 0; c < g.columns; c++) {
            cells[c].clear();
            const GridCell cell = g.at(r, c);
            if (!cell.first)
                continue;
            size_t room = widths[c];
            for (size_t k = c + 1; k < g.columns && k < c + cell.cell->colspan; k++)
                room += widths[k] + 2;
            cells[c] = wrap(inline_plain(cell.cell->spans), room);
            lines = std::max(lines, cells[c].size());
        }
        for (size_t l = 0; l < lines; l++) {
            out += before;
            size_t at = 0, column = 0; // where the text is, and where the column starts
            for (size_t c = 0; c < g.columns; c++) {
                if (l < cells[c].size()) {
                    const size_t spare = widths[c] > cells[c][l].second ? widths[c] - cells[c][l].second : 0;
                    const size_t start = column + (g.at(r, c).cell->align == 2 ? spare : g.at(r, c).cell->align == 1 ? spare / 2 : 0);
                    if (start > at && !cells[c][l].first.empty())
                        out.append(start - at, ' ');
                    out += cells[c][l].first;
                    if (!cells[c][l].first.empty())
                        at = start + cells[c][l].second;
                }
                column += widths[c] + 2;
            }
            out += '\n';
        }
        if (b.header && !r) {
            out += before;
            for (size_t c = 0; c < g.columns; c++)
                out += std::string(std::max<size_t>(widths[c], 1), '-') + (c + 1 < g.columns ? "  " : "\n");
        }
    }
}

std::string write_plain(const Doc& doc, const Stop& stop)
{
    size_t steps = 0;
    std::string out;
    Nesting nest;
    const auto nothing = [](const Nesting::Level&) {};
    const auto prefix = [&](size_t count) {
        std::string s;
        for (size_t i = 0; i < count; i++)
            s += nest.levels[i].quote ? "> " : std::string((size_t)nest.levels[i].width, ' ');
        return s;
    };
    BlockKind last = BlockKind::PageBreak;
    int last_level = 0;
    for (const Block& b : doc.blocks) {
        if (!(++steps & 255) && halt(stop, out.size()))
            return "";
        const bool same = nest.move_to(b, nothing, nothing);
        const bool item = b.kind == BlockKind::ListItem;
        if (last != BlockKind::PageBreak && b.kind != BlockKind::PageBreak && !(item && last == BlockKind::ListItem && (same || b.level > last_level)))
            out += '\n';
        last = b.kind;
        last_level = b.level;
        std::string first = prefix(nest.levels.size() - same), before = first;
        if (item) {
            std::string marker = b.ordered ? std::to_string(b.number) + ". " : "- ";
            if (same)
                nest.levels.pop_back();
            nest.levels.push_back({false, b.ordered, b.level, b.number, (int)marker.size(), 0});
            before = prefix(nest.levels.size());
            if (b.check >= 0)
                marker += b.check ? "[x] " : "[ ] ";
            first += marker;
        }
        switch (b.kind) {
        case BlockKind::Rule: out += first + std::string(40, '-') + "\n"; continue;
        case BlockKind::PageBreak: out += '\f'; continue;
        case BlockKind::Table: write_table(out, first, b, stop); continue;
        case BlockKind::Code: first = before += "    "; break;
        default: break;
        }
        const std::string text = b.kind == BlockKind::Code ? plain_text(b.spans) : inline_plain(b.spans);
        size_t widest = 0;
        const char *p = text.data(), *end = p + text.size();
        do {
            const char* nl = p < end ? (const char*)memchr(p, '\n', (size_t)(end - p)) : nullptr;
            const char* e = nl ? nl : end;
            if (!(++steps & 4095))
                halt(stop, out.size());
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
    // Text files of Windows.
    std::string crlf;
    crlf.reserve(out.size() + out.size() / 32);
    for (const char c : out) {
        if (c == '\n')
            crlf += '\r';
        crlf += c;
    }
    return crlf;
}
