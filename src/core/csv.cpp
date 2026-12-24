#include "csv.h"

#include <cstring>

// How the first rows would look with this delimiter.
struct Trial {
    size_t rows = 0;
    size_t same = 0;   // rows with the most common number of columns
    size_t columns = 1; // that number
};

static Trial try_delimiter(const char* p, const char* end, bool cut, char delimiter)
{
    Trial t;
    size_t counts[257] = {};
    size_t columns = 1;
    bool start = true, content = false;
    const auto row = [&] {
        if (content) {
            counts[columns < 256 ? columns : 256]++;
            t.rows++;
        }
        columns = 1;
        start = true;
        content = false;
    };
    for (; p < end && t.rows < 1000; p++) {
        if (*p == '"' && start) {
            const char* q = p + 1;
            while (q < end && !(*q == '"' && (q + 1 == end || q[1] != '"')))
                q += *q == '"' ? 2 : 1;
            content = true;
            start = false;
            if (q >= end)
                break;
            p = q;
        } else if (*p == delimiter) {
            columns++;
            content = start = true;
        } else if (*p == '\n' || *p == '\r') {
            row();
        } else {
            content = true;
            start = false;
        }
    }
    if (!t.rows || !cut)
        row();
    for (size_t i = 2; i < 257; i++)
        if (counts[i] > t.same) {
            t.same = counts[i];
            t.columns = i;
        }
    if (counts[1] > t.same)
        t.same = 0;
    return t;
}

char find_delimiter(const char* data, size_t size, bool tabs)
{
    const char* end = data + (size < 262144 ? size : 262144);
    // In this order: in files with decimal comma both "," and ";" can fit.
    static const char kinds[] = {'\t', ';', '|', ','};
    char best = tabs ? '\t' : ',';
    Trial most;
    for (const char d : kinds) {
        const Trial t = try_delimiter(data, end, end < data + size, d);
        if (!t.same)
            continue;
        if (tabs && d == '\t')
            return d;
        // Compares the share of rows without a division.
        const size_t a = t.same * most.rows, b = most.same * t.rows;
        if (!most.same || a > b || (a == b && t.rows < 3 && t.columns > most.columns)) {
            most = t;
            best = d;
        }
    }
    return best;
}

bool read_csv(Table& table, std::string text, char delimiter, bool tabs, const TableStep& step)
{
    // The storage belongs to the table and nobody else has it yet, so quotes are removed in place.
    std::string& all = const_cast<std::string&>(table.keep(std::move(text)));
    char* p = &all[0];
    char* const begin = p;
    char* const end = p + all.size();
    if (all.size() > 4 && !memcmp(p, "sep=", 4) && (all.size() == 5 || p[5] == '\r' || p[5] == '\n')) {
        if (!delimiter)
            delimiter = p[4];
        p += 5;
        p += p < end && *p == '\r';
        p += p < end && *p == '\n';
    }
    if (!delimiter)
        delimiter = find_delimiter(p, (size_t)(end - p), tabs);

    table.sheets.emplace_back();
    Sheet& sheet = table.sheets.back();
    // Room for all the cells, from what the start of the file has. Growing would copy them.
    {
        const char* stop = end - p > 1 << 20 ? p + (1 << 20) : end;
        size_t cells = 0, rows = 0;
        for (const char* q = p; q < stop; q++) {
            rows += *q == '\n';
            cells += *q == delimiter || *q == '\n';
        }
        const double more = stop > p ? (double)(end - p) / (double)(stop - p) * (stop < end ? 1.05 : 1.0) : 0;
        sheet.cells.reserve((size_t)((double)cells * more) + 16);
        sheet.row_start.reserve((size_t)((double)rows * more) + 16);
    }

    bool special[256] = {};
    special[(uint8_t)delimiter] = special['\n'] = special['\r'] = special[0] = true; // the string ends in 0
    bool open_quote = false;
    size_t used_rows = 0;
    while (p < end) {
        if ((sheet.rows() & 0x3FFF) == 0 && !step((double)(p - begin) / (double)all.size()))
            return false;
        sheet.row_start.push_back(sheet.cells.size());
        if (*p == '\n' || *p == '\r') {
            p += *p == '\r' && p[1] == '\n' ? 2 : 1;
            continue;
        }
        for (;;) {
            char *from = p, *to = p; // the text of the cell
            if (*p == '"') {
                char* q = p + 1;
                bool doubles = false;
                while ((q = (char*)memchr(q, '"', (size_t)(end - q))) && q[1] == '"') {
                    q += 2;
                    doubles = true;
                }
                if (!q && !open_quote) {
                    // The quote never closes: it is part of the text. Only the first time, or a
                    // file full of them would be read again and again.
                    open_quote = true;
                    table.notes.push_back(L"A quote never closes, so it was read as text");
                } else {
                    if (!q)
                        q = end;
                    from = p + 1;
                    to = q;
                    if (doubles) {
                        to = from;
                        for (const char* s = from; s < q; s++) {
                            *to++ = *s;
                            s += *s == '"';
                        }
                    }
                    p = q < end ? q + 1 : end;
                }
            }
            // The text after a closing quote joins what was inside.
            char* const rest = p;
            while (!special[(uint8_t)*p] || (!*p && p < end))
                p++;
            if (to != rest)
                memmove(to, rest, (size_t)(p - rest));
            to += p - rest;
            Cell c;
            c.data = from;
            c.size = (uint32_t)(to - from);
            c.type = c.size ? CellType::Text : CellType::Empty;
            sheet.cells.push_back(c);
            if (p >= end || *p != delimiter)
                break;
            p++;
        }
        used_rows = sheet.rows();
        if (p < end)
            p += *p == '\r' && p[1] == '\n' ? 2 : 1;
    }
    sheet.row_start.resize(used_rows); // the empty lines at the end are not rows
    return true;
}

bool write_csv(const Sheet& sheet, char delimiter, const ByteSink& out, const TableStep& step, bool* formulas)
{
    bool special[256] = {};
    special[(uint8_t)delimiter] = special['\n'] = special['\r'] = special['"'] = true;
    const size_t columns = sheet.columns();
    std::string b = "\xEF\xBB\xBF"; // so Excel knows that it is UTF-8
    for (size_t r = 0; r < sheet.rows(); r++) {
        if ((r & 0xFFF) == 0 && !step((double)r / (double)sheet.rows()))
            return false;
        const Cell* row = sheet.row(r);
        const size_t n = sheet.row_size(r);
        for (size_t i = 0; i < columns; i++) {
            if (i)
                b += delimiter;
            if (i >= n || !row[i].size) {
                if (columns == 1)
                    b += "\"\""; // so it is not an empty line
                continue;
            }
            const Cell& c = row[i];
            const char* s = c.data;
            const char* end = s + c.size;
            if (c.type == CellType::Text && c.size > 1 && (*s == '=' || *s == '@' || ((*s == '+' || *s == '-') && (s[1] < '0' || s[1] > '9'))))
                *formulas = true;
            const char* q = s;
            while (q < end && !special[(uint8_t)*q])
                q++;
            // Excel would take a first line like "sep=;" as an order.
            if (q == end && !(r == 0 && i == 0 && c.size > 3 && !memcmp(s, "sep=", 4))) {
                b.append(s, c.size);
                continue;
            }
            b += '"';
            while (const char* quote = (const char*)memchr(s, '"', (size_t)(end - s))) {
                b.append(s, quote + 1);
                b += '"';
                s = quote + 1;
            }
            b.append(s, end);
            b += '"';
        }
        b += "\r\n";
        if (b.size() > 200000) {
            if (!out((const uint8_t*)b.data(), b.size()))
                return false;
            b.clear();
        }
    }
    return out((const uint8_t*)b.data(), b.size());
}
