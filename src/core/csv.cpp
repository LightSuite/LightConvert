#include "csv.h"

#include <cstring>

// How the first rows would look with this delimiter.
struct Trial {
    size_t rows = 0;
    size_t same = 0;   // rows with the most common number of columns
    size_t columns = 1; // that number
    bool first = false; // the first row has it
};

// In this order: in files with decimal comma both "," and ";" can fit.
static const char kDelimiters[] = "\t;|,";

static Trial try_delimiter(const char* p, const char* end, bool cut, char delimiter)
{
    Trial t;
    size_t counts[257] = {};
    size_t columns = 1;
    bool start = true, content = false, open_quote = false;
    const auto row = [&] {
        if (content) {
            counts[columns < 256 ? columns : 256]++;
            t.first |= !t.rows++ && columns > 1;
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
            if (q < end)
                p = q;
            else if (cut || open_quote)
                break;
            open_quote |= q >= end; // it never closes, so it is text
        } else if (strchr(kDelimiters, *p) && *p) {
            // A quote after any of them opens a text, also when they are not the one of this trial:
            // in 1,"a;b" the ";" is not a delimiter.
            columns += *p == delimiter;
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

// True when all is numbers with decimal comma between ";", like 1,5;2,5.
static bool comma_numbers(const char* p, const char* end)
{
    bool comma = false;
    while (p < end) {
        const char* q = p;
        while (q < end && *q != ';' && *q != '\n' && *q != '\r')
            q++;
        int decimals = 0;
        if (q > p && !scan_number(p, (size_t)(q - p), ',', &decimals))
            return false;
        comma |= decimals > 0;
        p = q + 1;
    }
    return comma;
}

char find_delimiter(const char* data, size_t size, bool tabs)
{
    const char* end = data + (size < 262144 ? size : 262144);
    if (end < data + size) { // the last row is cut, so it has less columns
        const char* row = end;
        while (row > data && row[-1] != '\n' && row[-1] != '\r')
            row--;
        end = row > data ? row : end;
    }
    char best = tabs ? '\t' : ',';
    Trial most;
    for (const char* k = kDelimiters; *k; k++) {
        const char d = *k;
        const Trial t = try_delimiter(data, end, end < data + size, d);
        if (!t.same)
            continue;
        if ((tabs && d == '\t') || (d == ';' && t.same == t.rows && comma_numbers(data, end)))
            return d;
        // One column with a comma in each text, or with decimal comma, under a name without one.
        if (d == ',' && !t.first && t.columns == 2 && !most.same) {
            for (const char* other = "\t;|"; *other; other++)
                if (!memchr(data, *other, size))
                    return *other;
        }
        // Compares the share of rows without a division.
        const size_t a = t.same * most.rows, b = most.same * t.rows;
        if (!most.same || a > b || (a == b && t.rows < 3 && t.columns > most.columns)) {
            most = t;
            best = d;
        }
    }
    return best;
}

bool read_csv(Table& table, std::string text, char delimiter, bool tabs, const TableStep& step, std::wstring* error)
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
    // Room for all the cells, from what some pieces of the file have. Growing would copy them.
    {
        const size_t size = (size_t)(end - p), piece = 1 << 18, pieces = size > piece * 4 ? 4 : 1;
        size_t cells = 0, rows = 0, seen = 0;
        for (size_t i = 0; i < pieces; i++) {
            const char* q = p + size / pieces * i;
            const char* const stop = pieces > 1 ? q + piece : end;
            seen += (size_t)(stop - q);
            for (; q < stop; q++) {
                rows += *q == '\n';
                cells += *q == delimiter || *q == '\n';
            }
        }
        const double more = seen ? (double)size / (double)seen * (pieces > 1 ? 1.05 : 1.0) : 0;
        const double most = (double)cells * more;
        sheet.cells.reserve((size_t)(most < (double)kMostCells ? most : (double)kMostCells) + 16);
        sheet.row_start.reserve((size_t)((double)rows * more) + 16);
    }

    bool special[256] = {};
    special[(uint8_t)delimiter] = special['\n'] = special['\r'] = special[0] = true; // the string ends in 0
    bool open_quote = false;
    size_t used_rows = 0;
    while (p < end) {
        if ((sheet.rows() & 0x3FFF) == 0 && !step((double)(p - begin) / (double)all.size()))
            return false;
        const size_t before = sheet.cells.size();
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
            if (sheet.cells.size() - before > kMostTableColumns || sheet.cells.size() > kMostCells) {
                *error = sheet.cells.size() > kMostCells ? L"The file has too many cells: more than 200 million" : L"The file has too many columns: more than 1 million";
                return false;
            }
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
    if (delimiter != '\t') // files with tabs do not need it, and many programs read them without quotes
        for (const char* k = kDelimiters; *k; k++)
            special[(uint8_t)*k] = true;
    const size_t columns = sheet.columns();
    std::string b = "\xEF\xBB\xBF"; // so Excel knows that it is UTF-8
    for (size_t r = 0; r < sheet.rows(); r++) {
        if ((r & 0xFFF) == 0 && !step((double)r / (double)sheet.rows()))
            return false;
        const Cell* row = sheet.row(r);
        const size_t n = sheet.row_size(r);
        for (size_t i = 0; i < columns; i++) {
            if (b.size() > 200000) { // also inside of a row, because its texts can be long
                if (!out((const uint8_t*)b.data(), b.size()) || !step((double)r / (double)sheet.rows()))
                    return false;
                b.clear();
            }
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
    }
    return out((const uint8_t*)b.data(), b.size());
}
