#include "table_text.h"

#include <cstring>

#include "text.h"

namespace {
// Sends what is in the buffer when there is enough, and tells how it goes.
struct Lines {
    const ByteSink& out;
    const TableStep& step;
    double total = 1;
    size_t done = 0;
    std::string b;

    Lines(const Table& table, const ByteSink& o, const TableStep& s) : out(o), step(s)
    {
        for (const Sheet& sheet : table.sheets)
            total += (double)sheet.rows();
    }
    bool flush()
    {
        const bool ok = out((const uint8_t*)b.data(), b.size()) && step((double)done / total);
        b.clear();
        return ok;
    }
    // After each cell, because a row of long texts can be very big.
    bool cell() { return b.size() < 200000 || flush(); }
    bool row() { return ((++done & 0x3FF) || step((double)done / total)) && cell(); }
};
}

static const Cell& cell_at(const Sheet& s, size_t r, size_t i)
{
    static const Cell none;
    return i < s.row_size(r) ? s.row(r)[i] : none;
}

bool write_table_html(const Table& table, const TablePlans& columns, const std::string& title, const ByteSink& out, const TableStep& step)
{
    Lines l(table, out, step);
    std::string& b = l.b;
    b = "<!DOCTYPE html>\n<html>\n<head>\n<meta charset=\"utf-8\">\n<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">\n<title>";
    append_xml(b, title);
    b += "</title>\n<style>\n"
         ":root { color-scheme: light dark; --line: #8885; --head: #f2f2f2 }\n"
         "@media (prefers-color-scheme: dark) { :root { --head: #2a2a2a } }\n"
         "body { font: 14px/1.4 system-ui, \"Segoe UI\", sans-serif; margin: 1.5em }\n"
         "table { border-collapse: collapse; margin-bottom: 2em }\n"
         "th, td { border: 1px solid var(--line); padding: .3em .6em; text-align: left; vertical-align: top; white-space: pre-wrap }\n"
         "th { background: var(--head); position: sticky; top: 0 }\n";
    // The alignment goes in the style and not in each cell.
    for (size_t t = 0; t < table.sheets.size(); t++)
        for (size_t i = 0; i < columns[t].size(); i++)
            if (columns[t][i].right)
                add_format(b, "#t%zu :is(td, th):nth-child(%zu) { text-align: right }\n", t + 1, i + 1);
    b += "</style>\n</head>\n<body>\n";
    for (size_t t = 0; t < table.sheets.size(); t++) {
        const Sheet& s = table.sheets[t];
        const size_t n = columns[t].size();
        if (table.sheets.size() > 1) {
            b += "<h2>";
            append_xml(b, one_line(s.name));
            b += "</h2>\n";
        }
        add_format(b, "<table id=\"t%zu\">\n", t + 1);
        for (size_t r = 0; r < s.rows(); r++) {
            const bool head = r == 0 && s.header;
            b += head ? "<thead>\n<tr>" : r == s.header ? "<tbody>\n<tr>" : "<tr>";
            for (size_t i = 0; i < n; i++) {
                const Cell& c = cell_at(s, r, i);
                b += head ? "<th>" : "<td>";
                append_xml(b, c.data, c.size);
                b += head ? "</th>" : "</td>";
                if (!l.cell())
                    return false;
            }
            b += head ? "</tr>\n</thead>\n" : "</tr>\n";
            if (!l.row())
                return false;
        }
        b += s.rows() > s.header ? "</tbody>\n</table>\n" : "</table>\n";
    }
    b += "</body>\n</html>\n";
    return l.flush();
}

// special are the characters that mean something in that place.
static void append_markdown(std::string& b, const char* s, size_t n, const char* special = "|*_`[]~")
{
    for (size_t i = 0; i < n; i++) {
        const char ch = s[i], next = i + 1 < n ? s[i + 1] : 0;
        if (strchr(special, ch) && ch)
            (b += '\\') += ch;
        else if (ch == '&' && (next == '#' || ((next | 0x20) >= 'a' && (next | 0x20) <= 'z')))
            b += "&amp;"; // or it could be an entity
        else if (ch == '\n')
            b += "<br>";
        else if (ch == '\r')
            b += next == '\n' ? "" : "<br>";
        else if (ch == '<')
            b += "&lt;"; // or it would be a tag
        else if (ch == '\\' && next && strchr("\\`*_{}[]()#+-.!|<>~\"'$%&,/:;=?@^", next))
            b += "\\\\";
        else
            b += ch;
    }
}

bool write_table_markdown(const Table& table, const TablePlans& columns, const ByteSink& out, const TableStep& step)
{
    Lines l(table, out, step);
    std::string& b = l.b;
    for (size_t t = 0; t < table.sheets.size(); t++) {
        const Sheet& s = table.sheets[t];
        const size_t n = columns[t].size();
        if (t)
            b += '\n';
        if (table.sheets.size() > 1) {
            const std::string name = one_line(s.name);
            b += "## ";
            append_markdown(b, name.data(), name.size(), "|*_`[]~#");
            b += "\n\n";
        }
        // A table of Markdown always has a header, so without one it is empty.
        for (size_t r = s.header ? 0 : (size_t)-1; r + 1 < s.rows() + 1; r++) {
            b += '|';
            for (size_t i = 0; i < n; i++) {
                b += ' ';
                if (r != (size_t)-1)
                    append_markdown(b, cell_at(s, r, i).data, cell_at(s, r, i).size);
                b += " |";
                if (!l.cell())
                    return false;
            }
            b += '\n';
            if (r + 1 == s.header) {
                b += '|';
                for (size_t i = 0; i < n; i++)
                    b += columns[t][i].right ? " ---: |" : " --- |";
                b += '\n';
            }
            if (!l.row())
                return false;
        }
    }
    return l.flush();
}

static const size_t kMost = 60; // a longer text goes over its column instead of making all the lines long

// Up to kMost, or a bit more. It does not read all of a long text.
static size_t text_width(const Cell& c)
{
    if (c.size > 1000)
        return kMost;
    size_t w = 0;
    for (const char *p = c.data, *end = p + c.size; p < end && w < kMost;)
        w += (size_t)next_width(p, end);
    return w;
}

bool write_table_text(const Table& table, const TablePlans& columns, const ByteSink& out, const TableStep& step, bool* joined)
{
    Lines l(table, out, step);
    l.total *= 2;
    std::string& b = l.b;
    for (size_t t = 0; t < table.sheets.size(); t++) {
        const Sheet& s = table.sheets[t];
        const size_t n = columns[t].size();
        if (t)
            b += "\r\n";
        if (table.sheets.size() > 1)
            b += one_line(s.name) + "\r\n\r\n";
        std::vector<size_t> width(n, 1);
        for (size_t r = 0; r < s.rows(); r++) {
            for (size_t i = 0; i < s.row_size(r); i++) {
                const Cell& c = s.row(r)[i];
                if (c.size > width[i] && width[i] < kMost) {
                    const size_t w = text_width(c);
                    width[i] = w > kMost ? kMost : w > width[i] ? w : width[i];
                }
            }
            if (!l.row())
                return false;
        }
        for (size_t r = 0; r < s.rows(); r++) {
            size_t pending = 0; // spaces that are written only if something comes after them
            for (size_t i = 0; i < n; i++) {
                const Cell& c = cell_at(s, r, i);
                const size_t w = text_width(c), pad = w < width[i] ? width[i] - w : 0;
                if (columns[t][i].right)
                    pending += pad;
                if (c.size) {
                    b.append(pending, ' ');
                    pending = 0;
                    const size_t from = b.size();
                    b.append(c.data, c.size);
                    for (size_t k = from; k < b.size(); k++)
                        if (b[k] == '\n' || b[k] == '\r' || b[k] == '\t') {
                            b[k] = ' ';
                            *joined = true;
                        }
                    if (!l.cell())
                        return false;
                }
                if (!columns[t][i].right)
                    pending += pad;
                pending += 2;
            }
            b += "\r\n";
            if (r == 0 && s.header) {
                for (size_t i = 0; i < n; i++)
                    b += std::string(width[i], '-') + (i + 1 < n ? "  " : "\r\n");
            }
            if (!l.row())
                return false;
        }
    }
    return l.flush();
}
