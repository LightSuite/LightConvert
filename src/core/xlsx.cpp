#include "xlsx.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "text.h"
#include "xml.h"

static const size_t kMostRows = 1048576, kMostColumns = 16384, kMostText = 32767;
static const int kDay0 = -25569; // 1899-12-30, day 0 of Excel from 1900-03-01, counted from 1970

static const char kXml[] = "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n";

static bool digit(char c) { return c >= '0' && c <= '9'; }
static bool hex(char c) { return digit(c) || ((c | 0x20) >= 'a' && (c | 0x20) <= 'f'); }

// "_x000D_", the way of Excel to write characters that XML does not have.
static bool escape_at(const char* p, const char* end)
{
    return end - p >= 7 && p[0] == '_' && p[1] == 'x' && hex(p[2]) && hex(p[3]) && hex(p[4]) && hex(p[5]) && p[6] == '_';
}

// ---- Formats ----
//
// Three marks tell how the original text was, so it can come back:
//   numbers with decimal comma   0.00;\-0.00;0.00
//   and points in the thousands  #,##0.00;\-#,##0.00;0.00
//   dates that are not ISO       dd\/mm\/yyyy;dd\/mm\/yyyy
// In Excel they show the same as the usual ones, and they are still there if Excel saves the file.
// With #,##0 also for zero, it saves another format that has ( ) for the negative numbers.

static std::string number_format(int decimals, ColumnKind kind)
{
    std::string zero = decimals ? "0." : "0", out;
    zero.append((size_t)decimals, '0');
    const std::string f = (kind == ColumnKind::Points ? "#,##" : "") + zero;
    add_format(out, kind != ColumnKind::Number ? "%s;\\-%s;%s" : "%s", f.c_str(), f.c_str(), zero.c_str());
    return out;
}

static std::string date_format(const DateLook& d)
{
    const char *day = d.day == 2 ? "d" : "dd", *month = d.month == 2 ? "m" : "mm", *year = "yyyy";
    const char sep[] = {'\\', d.sep, 0}, join[] = {'\\', d.join, 0};
    std::string f;
    add_format(f, "%s%s%s%s%s", d.year_first ? year : d.month_first ? month : day, sep, d.year_first || !d.month_first ? month : day, sep, d.year_first ? day : year);
    if (d.join)
        add_format(f, "%s%s", join, d.seconds ? "hh:mm:ss" : "hh:mm");
    if (d.year_first && d.sep == '-' && d.day != 2 && d.month != 2 && (!d.join || (d.join == 'T' && d.seconds)))
        return f; // ISO
    std::string out;
    add_format(out, "%s;%s", f.c_str(), f.c_str());
    return out;
}

Shows format_shows(const std::string& format)
{
    bool date = false, time = false;
    for (size_t i = 0; i < format.size() && format[i] != ';'; i++) {
        const char c = (char)(format[i] | 0x20);
        if (format[i] == '"') {
            i = format.find('"', i + 1);
            if (i == std::string::npos)
                break;
        } else if (format[i] == '\\' || format[i] == '_' || format[i] == '*') {
            i++;
        } else if (format[i] == '[') {
            const size_t end = format.find(']', i);
            if (end == std::string::npos)
                break;
            // "[h]" goes over 24 hours; "[Red]" and "[$-409]" are not about time.
            bool same = end > i + 1 && strchr("hmsHMS", format[i + 1]);
            for (size_t k = i + 2; k < end; k++)
                same = same && format[k] == format[i + 1];
            if (same)
                return Shows::Elapsed;
            i = end;
        } else if (c == 'y' || c == 'd') {
            date = true;
        } else if (c == 'h' || c == 's') {
            time = true;
        } else if (c == 'm') {
            // Minutes when they are next to hours or seconds, and months in the other cases.
            size_t next = i;
            while (next < format.size() && (format[next] | 0x20) == 'm')
                next++;
            while (next < format.size() && strchr(":.\\ ", format[next]))
                next++;
            if (!time && !(next < format.size() && (format[next] | 0x20) == 's'))
                date = true;
        }
    }
    return date ? time ? Shows::DateTime : Shows::Date : time ? Shows::Time : Shows::Number;
}

// ---- Writer ----

namespace {
class Styles {
public:
    // The number of the style, which is new if it did not exist.
    int get(const std::string& format, bool bold = false, bool wrap = false)
    {
        for (size_t i = 0; i < list_.size(); i++)
            if (list_[i].bold == bold && list_[i].wrap == wrap && list_[i].format == format)
                return (int)i;
        list_.push_back({format, bold, wrap});
        return (int)list_.size() - 1;
    }

    std::string xml() const
    {
        std::string formats, cells, out;
        size_t count = 0;
        for (const Style& s : list_) {
            size_t id = s.format.empty() ? 0 : s.format == "0" ? 1 : s.format == "0.00" ? 2 : s.format == "@" ? 49 : 0;
            if (!id && !s.format.empty()) {
                id = 164 + count++;
                add_format(formats, "<numFmt numFmtId=\"%zu\" formatCode=\"%s\"/>", id, s.format.c_str());
            }
            add_format(cells, "<xf numFmtId=\"%zu\" fontId=\"%zu\" fillId=\"0\" borderId=\"0\" xfId=\"0\"%s%s%s", id, (size_t)s.bold, id ? " applyNumberFormat=\"1\"" : "", s.bold ? " applyFont=\"1\"" : "",
                       s.wrap ? " applyAlignment=\"1\"><alignment vertical=\"top\" wrapText=\"1\"/></xf>" : "/>");
        }
        out = kXml;
        out += "<styleSheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\">";
        if (count)
            add_format(out, "<numFmts count=\"%zu\">%s</numFmts>", count, formats.c_str());
        add_format(out,
                   "<fonts count=\"2\"><font><sz val=\"11\"/><name val=\"Calibri\"/><family val=\"2\"/></font><font><b/><sz val=\"11\"/><name val=\"Calibri\"/><family val=\"2\"/></font></fonts>"
                   "<fills count=\"2\"><fill><patternFill patternType=\"none\"/></fill><fill><patternFill patternType=\"gray125\"/></fill></fills>"
                   "<borders count=\"1\"><border><left/><right/><top/><bottom/><diagonal/></border></borders>"
                   "<cellStyleXfs count=\"1\"><xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"0\"/></cellStyleXfs>"
                   "<cellXfs count=\"%zu\">%s</cellXfs>"
                   "<cellStyles count=\"1\"><cellStyle name=\"Normal\" xfId=\"0\" builtinId=\"0\"/></cellStyles></styleSheet>",
                   list_.size(), cells.c_str());
        return out;
    }

private:
    struct Style {
        std::string format;
        bool bold, wrap;
    };
    std::vector<Style> list_;
};

// Some rows of a sheet. A sheet with too many rows gives several.
struct Part {
    size_t sheet, from, to;
    std::string name;
};
}

static std::string column_letters(size_t i)
{
    std::string s;
    for (i++; i; i = (i - 1) / 26)
        s.insert(s.begin(), (char)('A' + (i - 1) % 26));
    return s;
}

static std::string sheet_name(const std::string& name, UniqueNames* names, FoldName fold)
{
    std::string s;
    for (size_t i = 0; i < name.size(); i++) {
        const char c = name[i];
        s += (uint8_t)c < 32 || strchr("[]:*?/\\", c) ? '_' : c;
        // Excel does not open a workbook with U+FFFE or U+FFFF in a name.
        if (s.size() > 2 && (uint8_t)c >= 0xBE && !s.compare(s.size() - 3, 2, "\xEF\xBF"))
            s.replace(s.size() - 3, 3, "_");
    }
    while (!s.empty() && (s.front() == '\'' || s.front() == ' '))
        s.erase(0, 1);
    s.resize(fitting(s.data(), s.size(), 31));
    while (!s.empty() && s.back() == '\'')
        s.pop_back();
    if (s.empty())
        s = "Sheet1";
    if (fold(s) == fold("History")) // Excel has it for itself
        s += '_';
    return names->add(s);
}

static void append_int(std::string& b, size_t v)
{
    char t[24];
    char* p = t + sizeof t;
    do
        *--p = (char)('0' + v % 10);
    while (v /= 10);
    b.append(p, (size_t)(t + sizeof t - p));
}

// Text for a cell. special marks the bytes that cannot go as they are.
static void append_text(std::string& b, const char* s, size_t n, const bool (&special)[256])
{
    const char *end = s + n, *from = s;
    for (const char* p = s; p < end; p++) {
        if (!special[(uint8_t)*p])
            continue;
        const uint8_t c = (uint8_t)*p;
        char code[8];
        const char* to = code;
        size_t size = 1;
        if (c == '&' || c == '<' || c == '>') {
            to = c == '&' ? "&amp;" : c == '<' ? "&lt;" : "&gt;";
        } else if (c == '_') {
            if (!escape_at(p, end))
                continue;
            to = "_x005F_";
        } else if (c == 0xEF) { // U+FFFE and U+FFFF
            if (end - p < 3 || (uint8_t)p[1] != 0xBF || (uint8_t)p[2] < 0xBE)
                continue;
            to = (uint8_t)p[2] == 0xBE ? "_xFFFE_" : "_xFFFF_";
            size = 3;
        } else {
            snprintf(code, sizeof code, "_x%04X_", c);
        }
        b.append(from, p);
        b += to;
        p += size - 1;
        from = p + 1;
    }
    b.append(from, end);
}

// JSON has numbers that the other formats do not. One goes as a number if Excel keeps its digits.
static bool number_for_excel(const Cell& c)
{
    std::string digits;
    bool whole = true;
    for (size_t i = 0; i < c.size && (c.data[i] | 0x20) != 'e'; i++) {
        whole = whole && c.data[i] != '.';
        if (digit(c.data[i]) && (c.data[i] != '0' || !digits.empty()))
            digits += c.data[i];
    }
    char* end = nullptr;
    const std::string s = c.str();
    const double v = strtod(s.c_str(), &end);
    if (!c.size || c.size > 40 || *end || digits.size() > (whole ? 15u : 17u))
        return false;
    if (digits.empty())
        return true; // zero
    if (!(std::fabs(v) > 2.3e-308 && std::fabs(v) < 9.99e307))
        return false;
    if (digits.size() <= 15)
        return true;
    // Programs write 16 or 17 digits so the same binary number comes back. Others lose the last ones.
    char b[40];
    snprintf(b, sizeof b, "%.*e", (int)digits.size() - 1, v);
    size_t same = 0;
    for (const char* p = b; *p != 'e'; p++)
        same += digit(*p) && same < digits.size() && *p == digits[same];
    return same == digits.size();
}

namespace {
class SheetWriter {
public:
    SheetWriter(ZipWriter& zip, Styles& styles, std::vector<std::wstring>* notes) : zip_(zip), styles_(styles), notes_(notes)
    {
        for (int i = 0; i < 32; i++)
            special_[i] = i != '\n' && i != '\t';
        special_[(int)'&'] = special_[(int)'<'] = special_[(int)'>'] = special_[(int)'_'] = special_[0xEF] = true;
        styles_.get("");
        text_ = styles_.get("@");
        wrap_ = styles_.get("", false, true);
        text_wrap_ = styles_.get("@", false, true);
        head_ = styles_.get("", true);
        head_wrap_ = styles_.get("", true, true);
    }

    bool write(const Sheet& s, const Part& part, const std::vector<Column>& columns, const std::function<bool(size_t)>& step)
    {
        const size_t n = columns.size() < kMostColumns ? columns.size() : kMostColumns;
        const bool again = s.header && part.from; // the header is also in the parts that follow
        std::vector<std::string> letters(n);
        for (size_t i = 0; i < n; i++)
            letters[i] = column_letters(i);
        // Text that does not fit in its column goes on under it, and then all the row starts at the top.
        tall_ = s.paragraphs && part.from < s.rows() && std::any_of(s.cells.begin() + (ptrdiff_t)s.row_start[part.from], s.cells.end(), [](const Cell& c) { return c.type == CellType::Text && c.size > 60; });
        plain_ = tall_ ? wrap_ : 0;
        long_ = styles_.get("0", false, tall_);
        for (auto& kind : decimals_)
            for (int& k : kind)
                k = -1;
        dates_.assign(n, 0);
        for (size_t i = 0; i < n; i++)
            if (columns[i].kind == ColumnKind::Date)
                dates_[i] = styles_.get(date_format(columns[i].date), false, tall_);

        std::string& b = b_;
        b = kXml;
        b += "<worksheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\">";
        std::string all;
        add_format(all, "A1:%s%zu", letters[n - 1].c_str(), part.to - part.from + again);
        add_format(b, "<dimension ref=\"%s\"/><sheetViews><sheetView workbookViewId=\"0\">%s</sheetView></sheetViews><cols>", all.c_str(),
                   s.header ? "<pane ySplit=\"1\" topLeftCell=\"A2\" activePane=\"bottomLeft\" state=\"frozen\"/><selection pane=\"bottomLeft\"/>" : "");
        for (size_t i = 0; i < n; i++)
            add_format(b, "<col min=\"%zu\" max=\"%zu\" width=\"%zu\" customWidth=\"1\"/>", i + 1, i + 1, width(s, part, i));
        b += "</cols><sheetData>";
        size_t out_row = 0;
        if (again)
            row(s, 0, ++out_row, columns, letters, false, step);
        for (size_t r = part.from; r < part.to; r++) {
            row(s, r, ++out_row, columns, letters, r + 1 == part.to, step);
            if (stopped_)
                return false;
        }
        // Or Excel would put a green mark in each number that is text.
        add_format(b, "</sheetData><ignoredErrors><ignoredError sqref=\"%s\" numberStoredAsText=\"1\"/></ignoredErrors></worksheet>", all.c_str());
        return zip_.write(b.data(), b.size());
    }

private:
    void note(const wchar_t* text)
    {
        for (const std::wstring& n : *notes_)
            if (n == text)
                return;
        notes_->push_back(text);
    }

    // From the first rows, in characters.
    static size_t width(const Sheet& s, const Part& part, size_t i)
    {
        size_t most = 6;
        const size_t end = part.to < part.from + 500 ? part.to : part.from + 500;
        for (size_t r = part.from; r < end && most < 60; r++) {
            if (i >= s.row_size(r))
                continue;
            const Cell& c = s.row(r)[i];
            size_t w = 0;
            for (const char *p = c.data, *stop = p + (c.size < 1000 ? c.size : 1000); p < stop && *p != '\n' && w < 60;)
                w += (size_t)next_width(p, stop);
            w += r == 0 && s.header; // bold
            most = w > most ? w : most;
        }
        return most + 2;
    }

    int decimals_style(int decimals, ColumnKind kind)
    {
        int& s = decimals_[kind == ColumnKind::Points ? 2 : kind == ColumnKind::Comma][decimals];
        if (s < 0)
            s = styles_.get(number_format(decimals, kind), false, tall_);
        return s;
    }

    // The last cell of the last row is always there, so the empty rows and columns before it are
    // not lost when the file is read again. The reader only trusts a cell without value or style.
    void row(const Sheet& s, size_t r, size_t number, const std::vector<Column>& columns, const std::vector<std::string>& letters, bool last, const std::function<bool(size_t)>& step)
    {
        const Cell* cells = s.row(r);
        size_t n = s.row_size(r);
        while (n && !cells[n - 1].size)
            n--;
        if (!n && !last)
            return;
        if (n > letters.size()) {
            note(L"Excel has room for 16,384 columns: the rest were left out");
            n = letters.size();
        }
        std::string& b = b_;
        row_.clear();
        append_int(row_, number);
        b += "<row r=\"";
        b += row_;
        b += "\">";
        const bool head = r == 0 && s.header;
        for (size_t i = 0; i < n; i++) {
            const Cell& c = cells[i];
            if (!c.size)
                continue;
            if (b.size() > 100000) { // also inside of a row, because its texts can be long
                stopped_ = !zip_.write(b.data(), b.size()) || !step(number);
                if (stopped_)
                    return;
                b.clear();
            }
            b += "<c r=\"";
            b += letters[i];
            b += row_;
            b += '"';
            value(c, columns[i], i, head);
        }
        if (last && n < letters.size())
            add_format(b, "<c r=\"%s%s\"/>", letters.back().c_str(), row_.c_str());
        b += "</row>";
    }

    void style(int s)
    {
        if (!s)
            return;
        b_ += " s=\"";
        append_int(b_, (size_t)s);
        b_ += '"';
    }

    void value(const Cell& c, const Column& column, size_t i, bool head)
    {
        std::string& b = b_;
        int decimals = 0;
        const bool planned = c.type == CellType::Text && !head;
        bool clear = false;
        const ColumnKind kind = planned ? column.kind : c.type == CellType::Number ? ColumnKind::Number : ColumnKind::Text;
        const bool comma = kind == ColumnKind::Comma, points = kind == ColumnKind::Points;
        if (c.type == CellType::Bool || (planned && column.kind == ColumnKind::Bool)) {
            b += (c.data[0] | 0x20) == 't' ? " t=\"b\"><v>1</v></c>" : " t=\"b\"><v>0</v></c>";
        } else if (points ? scan_points(c.data, c.size, &decimals, &clear) : (comma || kind == ColumnKind::Number) && scan_number(c.data, c.size, comma ? ',' : '.', &decimals)) {
            // The format keeps the zeros at the end, and all the digits of the long numbers,
            // that Excel would not show.
            if (points)
                style(decimals_style(decimals, kind));
            else if (!decimals)
                style(c.size > 11 ? long_ : plain_);
            else if (comma || column.decimals > 0 || c.size > 10 || c.data[c.size - 1] == '0')
                style(decimals_style(decimals, kind));
            b += "><v>";
            append_number(b, c, kind);
            b += "</v></c>";
        } else if (c.type == CellType::Number && number_for_excel(c)) {
            b += "><v>";
            b.append(c.data, c.size);
            b += "</v></c>";
        } else if (!date(c, planned, column, i)) {
            text(c, head);
        }
    }

    bool date(const Cell& c, bool planned, const Column& column, size_t i)
    {
        DateLook look;
        Moment m;
        planned = planned && column.kind == ColumnKind::Date;
        if ((!planned && c.type != CellType::Date && c.type != CellType::DateTime) || !scan_date(c.data, c.size, column.date.month_first, &look, &m))
            return false;
        style(planned ? dates_[i] : styles_.get(date_format(look), false, tall_));
        b_ += "><v>";
        append_int(b_, (size_t)(days_from_1970(m.year, m.month, m.day) - kDay0));
        const int seconds = m.hour * 3600 + m.minute * 60 + m.second;
        if (seconds) {
            char t[24];
            snprintf(t, sizeof t, "%.11f", seconds / 86400.0);
            b_ += t + 1; // without its 0
        }
        b_ += "</v></c>";
        return true;
    }

    void text(const Cell& c, bool head)
    {
        if (c.type == CellType::Number)
            note(L"Excel keeps 15 digits of a number, so the longer ones are text");
        const size_t n = fitting(c.data, c.size, kMostText);
        if (n < c.size)
            note(L"Excel has room for 32,767 characters in a cell: the longer texts were cut");
        const char* s = c.data;
        const bool wrap = tall_ || memchr(s, '\n', n);
        // What Excel would take for something else if somebody edits the cell has the format of text.
        const bool fixed = n < 256 && (digit(s[0]) || strchr("=+-@.,'", s[0]));
        style(head ? wrap ? head_wrap_ : head_ : fixed ? wrap ? text_wrap_ : text_ : wrap ? wrap_ : 0);
        const bool keep = (uint8_t)s[0] <= 32 || (uint8_t)s[n - 1] <= 32;
        b_ += keep ? " t=\"inlineStr\"><is><t xml:space=\"preserve\">" : " t=\"inlineStr\"><is><t>";
        append_text(b_, s, n, special_);
        b_ += "</t></is></c>";
    }

    ZipWriter& zip_;
    Styles& styles_;
    std::vector<std::wstring>* notes_;
    std::string b_, row_;
    bool stopped_ = false;
    bool special_[256] = {};
    int decimals_[3][18];
    int text_, wrap_, text_wrap_, head_, head_wrap_, long_ = 0, plain_ = 0;
    bool tall_ = false;
    std::vector<int> dates_;
};
}

bool write_xlsx(const Table& table, const std::vector<std::vector<Column>>& columns, const ByteSink& out, const ZipWriter::Patch& patch, FoldName fold, const TableStep& step, std::vector<std::wstring>* notes)
{
    std::vector<Part> parts;
    UniqueNames names(31, fold);
    double total = 1, done = 0;
    for (size_t t = 0; t < table.sheets.size(); t++) {
        const Sheet& s = table.sheets[t];
        total += (double)s.rows();
        for (size_t from = 0; from == 0 || from < s.rows();) {
            const size_t most = kMostRows - (from && s.header);
            const size_t to = s.rows() - from > most ? from + most : s.rows();
            if (from)
                notes->push_back(L"Excel has room for 1,048,576 rows in a sheet: the rest are in the next sheets");
            if (!step(0))
                return false;
            parts.push_back({t, from, to, sheet_name(s.name, &names, fold)});
            from = to ? to : 1;
        }
    }

    std::string types = kXml, book = kXml, links = kXml;
    types += "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\"><Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/><Default Extension=\"xml\" ContentType=\"application/xml\"/>"
             "<Override PartName=\"/xl/workbook.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml\"/>"
             "<Override PartName=\"/xl/styles.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.styles+xml\"/>";
    book += "<workbook xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\" xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\"><sheets>";
    links += "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\"><Relationship Id=\"rId0\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles\" Target=\"styles.xml\"/>";
    for (size_t i = 0; i < parts.size(); i++) {
        add_format(types, "<Override PartName=\"/xl/worksheets/sheet%zu.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml\"/>", i + 1);
        book += "<sheet name=\"";
        append_xml(book, parts[i].name, true);
        add_format(book, "\" sheetId=\"%zu\" r:id=\"rId%zu\"/>", i + 1, i + 1);
        add_format(links, "<Relationship Id=\"rId%zu\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/worksheet\" Target=\"worksheets/sheet%zu.xml\"/>", i + 1, i + 1);
    }
    types += "</Types>";
    book += "</sheets></workbook>";
    links += "</Relationships>";
    std::string root = kXml;
    root += "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\"><Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"xl/workbook.xml\"/></Relationships>";
    ZipWriter zip(out, patch);
    if (!zip.add("[Content_Types].xml", types) || !zip.add("_rels/.rels", root) || !zip.add("xl/workbook.xml", book) || !zip.add("xl/_rels/workbook.xml.rels", links))
        return false;

    Styles styles;
    SheetWriter writer(zip, styles, notes);
    for (size_t i = 0; i < parts.size(); i++) {
        const Part& p = parts[i];
        const Sheet& s = table.sheets[p.sheet];
        // Room for more than 4 GB only if it can get there.
        double size = 0;
        for (size_t r = p.from; r < p.to; r++)
            for (size_t k = 0; k < s.row_size(r); k++)
                size += 80 + s.row(r)[k].size;
        std::string name;
        add_format(name, "xl/worksheets/sheet%zu.xml", i + 1);
        if (!zip.begin(name, size > 1e8 ? 1 : 5, size > 2e9) ||
            !writer.write(s, p, columns[p.sheet], [&](size_t row) { return step((done + (double)row) / total); }) || !zip.end())
            return false;
        done += (double)(p.to - p.from);
    }
    return zip.add("xl/styles.xml", styles.xml()) && zip.finish();
}

// ---- Reader ----

// The date as the format says, for the formats of date_format.
static std::string render(const char* f, size_t n, const Moment& m)
{
    std::string out;
    bool hour = false;
    for (size_t i = 0; i < n;) {
        size_t run = 1;
        while (i + run < n && f[i + run] == f[i])
            run++;
        char t[16];
        int v = 0;
        switch (f[i]) {
        case 'y': v = m.year; break;
        case 'm': v = hour ? m.minute : m.month; break;
        case 'd': v = m.day; break;
        case 'h': v = m.hour; hour = true; break;
        case 's': v = m.second; break;
        default:
            i += f[i] == '\\' && i + 1 < n;
            out += f[i++];
            continue;
        }
        snprintf(t, sizeof t, "%0*d", (int)(run < 9 ? run : 9), v);
        out += t;
        i += run;
    }
    return out;
}

namespace {
struct Format {
    Shows shows = Shows::Number;
    int decimals = 0;    // least that it shows, for "0.00" and "0.00%"
    size_t zeros = 0;    // digits of a code like "00000"
    bool comma = false;
    bool points = false; // in the thousands, with decimal comma
    bool percent = false;
    bool unit = false;   // "$" or "kg", that a number does not have
    std::string look;    // of a date with a mark
};

// The formats of the workbook. Many cells share few of them.
struct Formats {
    std::vector<Format> list;
    std::vector<uint32_t> cells; // which one each style has
};

// What the result does not have, for the notes.
const unsigned kMerged = 1, kHidden = 2, kNoResult = 4, kFormula = 8, kLinks = 16, kFraction = 32, kUnit = 64, kComments = 128, kPictures = 256, kCharts = 512, kTwice = 1024, kBroken = 2048;
const wchar_t* const kLost[] = {
    L"Merged cells: the value is only in the first one",
    L"The hidden rows and columns are also in the result",
    L"Some formulas have no saved result, so their cells are empty. Open the workbook in Excel and save it to calculate them",
    L"The formulas became their results",
    L"The addresses of the links were left out",
    L"The fractions of a second were rounded",
    L"Some numbers had a symbol or a unit, like $ or kg, that was left out",
    L"The comments were left out",
    L"Images, charts and shapes were left out",
    L"The sheets with only a chart were left out",
    L"Some cells are more than once in the file: only the last value was kept",
    kDamagedText};

// Cuts XML that arrives in pieces into tags and texts, without copies. It is made for the big
// files of a workbook; XmlReader is easier to use for the rest. Like Excel, it stops when the
// elements do not close in order.
template <class T> class XmlPieces {
public:
    explicit XmlPieces(T& to) : to_(to) {}

    // False when the handler wants to stop.
    bool add(const uint8_t* data, size_t size)
    {
        b_.append((const char*)data, size);
        const char *p = b_.data(), *const end = p + b_.size();
        while (p < end) {
            const char* next;
            if (*p != '<') {
                next = (const char*)memchr(p, '<', (size_t)(end - p));
                if (!next)
                    break;
                if (depth_)
                    to_.text(p, (size_t)(next - p), true);
                else if (!blank(p, next))
                    return false;
            } else if (end - p < 9 && !memchr(p, '>', (size_t)(end - p))) {
                break;
            } else if (p[1] == '!' && p[2] == '-') {
                if (!(next = after(p + 4, end, "-->")))
                    break;
            } else if (p[1] == '!' && p[2] == '[') {
                if (!(next = after(p + 9, end, "]]>")))
                    break;
                to_.text(p + 9, (size_t)(next - 3 - p - 9), false);
            } else if (p[1] == '?') {
                if (!(next = after(p + 2, end, "?>")))
                    break;
            } else {
                char quote = 0;
                for (next = p + 1; next < end && (quote || *next != '>'); next++)
                    if (*next == quote)
                        quote = 0;
                    else if (!quote && (*next == '"' || *next == '\''))
                        quote = *next;
                if (next == end)
                    break;
                if (!tag(p + 1, next))
                    return false;
                next++;
            }
            p = next;
        }
        b_.erase(0, (size_t)(p - b_.data()));
        // Real tags and texts are far from this, and a piece without end is read again each time.
        return b_.size() < (1u << 20);
    }

    // False when the XML is cut.
    bool complete() const { return any_ && !depth_ && blank(b_.data(), b_.data() + b_.size()); }

private:
    static const char* after(const char* p, const char* end, const char* what)
    {
        const ptrdiff_t n = (ptrdiff_t)strlen(what);
        for (; end - p >= n; p++) // p can be after the end
            if (!memcmp(p, what, (size_t)n))
                return p + n;
        return nullptr;
    }

    static bool blank(const char* p, const char* end)
    {
        while (p < end && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t'))
            p++;
        return p == end;
    }

    bool tag(const char* p, const char* end)
    {
        const bool close = *p == '/';
        p += close;
        const char *name = p, *q = p;
        uint32_t mark = 0; // enough to tell a name from the others of a workbook, without keeping it
        for (; q < end && *q != ' ' && *q != '/' && *q != '\n' && *q != '\r' && *q != '\t'; q++) {
            mark = mark * 31 + (uint8_t)*q;
            if (*q == ':')
                name = q + 1;
        }
        const size_t n = (size_t)(q - name);
        if (q == p || (!depth_ && (any_ || close)))
            return false;
        const size_t most = sizeof open_ / sizeof *open_;
        if (close) {
            depth_--;
            return (depth_ >= most || open_[depth_] == mark) && to_.close(name, n);
        }
        any_ = true;
        if (end > q && end[-1] == '/')
            return to_.open(name, n, q, end - 1) && to_.close(name, n);
        if (depth_ < most)
            open_[depth_] = mark;
        depth_++;
        return to_.open(name, n, q, end);
    }

    T& to_;
    std::string b_;
    uint32_t open_[64];
    size_t depth_ = 0;
    bool any_ = false;
};

// Finds an attribute by its whole name.
bool attribute(const char* p, const char* end, char name, const char** value, size_t* size)
{
    while (p < end) {
        const char* eq = (const char*)memchr(p, '=', (size_t)(end - p));
        if (!eq || end - eq < 3)
            return false;
        const char* close = (const char*)memchr(eq + 2, eq[1], (size_t)(end - eq - 2));
        if (!close)
            return false;
        if (eq - p >= 2 && eq[-1] == name && (uint8_t)eq[-2] <= 32) {
            *value = eq + 2;
            *size = (size_t)(close - eq - 2);
            return true;
        }
        p = close + 1;
    }
    return false;
}

bool is_hidden(const char* p, const char* end)
{
    if (!memchr(p, 'h', (size_t)(end - p)))
        return false;
    const std::string s(p, end);
    const size_t at = s.find("hidden=");
    return at != std::string::npos && at + 8 < s.size() && (s[at + 8] == '1' || s[at + 8] == 't');
}

bool ascii(const char* p, size_t n)
{
    uint64_t all = 0, word;
    for (; n >= 8; n -= 8, p += 8) {
        memcpy(&word, p, 8);
        all |= word;
    }
    for (; n; n--)
        all |= (uint8_t)*p++;
    return !(all & 0x8080808080808080ull);
}

// Text with entities and with the escapes of Excel, added to the end.
void add_text(std::string& to, const char* p, size_t n, bool entities)
{
    // In XML every end of line is one "\n".
    while (const char* cr = (const char*)memchr(p, '\r', n)) {
        add_text(to, p, (size_t)(cr - p), entities);
        n -= (size_t)(cr - p) + 1;
        p = cr + 1;
        if (!n || *p != '\n')
            to += '\n';
    }
    if (entities && memchr(p, '&', n))
        to += decode_entities(p, n);
    else
        to.append(p, n);
}

// True when it had half of a character, that is not possible in UTF-8.
bool remove_escapes(std::string& s)
{
    size_t at = s.find("_x");
    if (at == std::string::npos)
        return false;
    bool half = false;
    std::string out(s, 0, at);
    const char *p = s.data() + at, *end = s.data() + s.size();
    while (p < end) {
        if (*p != '_' || !escape_at(p, end)) {
            out += *p++;
            continue;
        }
        uint32_t c = (uint32_t)strtoul(std::string(p + 2, 4).c_str(), nullptr, 16);
        p += 7;
        if (c >= 0xD800 && c < 0xDC00 && escape_at(p, end)) {
            const uint32_t low = (uint32_t)strtoul(std::string(p + 2, 4).c_str(), nullptr, 16);
            if (low >= 0xDC00 && low < 0xE000) {
                c = 0x10000 + ((c - 0xD800) << 10) + (low - 0xDC00);
                p += 7;
            }
        }
        half |= c >= 0xD800 && c < 0xE000;
        append_utf8(out, c);
    }
    s = std::move(out);
    return half;
}

bool same(const char* p, size_t n, const char* name) { return strlen(name) == n && !memcmp(p, name, n); }

struct SharedStrings {
    Table& table;
    std::vector<Cell> list;
    std::string now;
    int phonetic = 0;
    bool in = false, broken = false;

    explicit SharedStrings(Table& t) : table(t) {}
    bool open(const char* name, size_t n, const char*, const char*)
    {
        if (same(name, n, "si"))
            now.clear();
        phonetic += same(name, n, "rPh");
        in = !phonetic && same(name, n, "t");
        return true;
    }
    void text(const char* p, size_t n, bool entities)
    {
        if (in)
            add_text(now, p, n, entities);
    }
    bool close(const char* name, size_t n)
    {
        in = false;
        phonetic -= same(name, n, "rPh");
        if (same(name, n, "si")) {
            if (!ascii(now.data(), now.size()) && !valid_utf8(now.data(), now.size()))
                return false;
            broken |= remove_escapes(now);
            list.push_back(table.make(now.empty() ? CellType::Empty : CellType::Text, now));
        }
        return true;
    }
};

// The dates of the strict variant of XLSX: "2026-12-31T13:05:59.000", "13:05:59", "PT42H0M0S".
bool iso_number(const char* p, double* v)
{
    *v = 0;
    double seconds = 0;
    char* end = nullptr;
    if (*p == 'P') {
        for (p++; *p; p = end + 1) {
            p += *p == 'T';
            const double n = strtod(p, &end);
            if (end == p || !*end || !strchr("DHMS", *end))
                return false;
            seconds += n * (*end == 'D' ? 86400 : *end == 'H' ? 3600 : *end == 'M' ? 60 : 1);
        }
        *v = seconds / 86400;
        return true;
    }
    if (strlen(p) >= 10 && p[4] == '-') {
        DateLook look;
        Moment m;
        if (!scan_date(p, 10, false, &look, &m))
            return false;
        *v = days_from_1970(m.year, m.month, m.day) - kDay0;
        p += 10;
        p += *p == 'T';
    }
    for (const int unit : {3600, 60, 1}) {
        if (!*p || *p == 'Z')
            break;
        seconds += strtod(p, &end) * unit;
        if (end == p || (*end && *end != ':' && *end != 'Z'))
            return false;
        p = *end == ':' ? end + 1 : end;
    }
    *v += seconds / 86400;
    return true;
}

struct SheetReader {
    Table& table;
    Sheet& sheet;
    TableSize& memory;
    const std::vector<Cell>& strings;
    const Formats& formats;
    const bool shift_1904, as_shown;
    const wchar_t* error = nullptr;
    unsigned lost = 0;

    std::vector<Cell> row;
    size_t row_number = 0; // of the row that is open, from 1
    size_t column = 0;     // of the next cell
    std::string value;
    char type = 'n';
    size_t style = 0;
    bool in_data = false, in_value = false, has_value = false, formula = false;
    bool bare = false;     // the cell has nothing, not even a style
    bool numbered = false; // the row says its number
    int phonetic = 0;

    SheetReader(Table& t, Sheet& s, TableSize& z, const std::vector<Cell>& shared, const Formats& f, bool from_1904, bool shown) : table(t), sheet(s), memory(z), strings(shared), formats(f), shift_1904(from_1904), as_shown(shown) {}

    // True when all of it is a number. A very big one stays over any limit.
    static bool number(const char* p, size_t n, size_t* v)
    {
        size_t i = 0, all = 0;
        for (; i < n && digit(p[i]); i++)
            all = all < 100000000 ? all * 10 + (size_t)(p[i] - '0') : all;
        *v = all;
        return n && i == n;
    }

    // Excel does not open a sheet with its rows or cells in another order. A row that comes again
    // just after itself is the same row.
    bool in_order(bool yes)
    {
        if (!yes)
            error = L"The workbook is damaged: its rows or cells are not in order";
        return yes;
    }

    bool open(const char* name, size_t n, const char* a, const char* a_end)
    {
        const char* v;
        size_t size;
        if (!in_data) {
            in_data = same(name, n, "sheetData");
            lost |= same(name, n, "mergeCell") ? kMerged : same(name, n, "hyperlink") ? kLinks : same(name, n, "col") && is_hidden(a, a_end) ? kHidden : 0;
            return true;
        }
        if (n == 1 && *name == 'c') {
            type = 'n';
            style = 0;
            value.clear();
            has_value = formula = false;
            bare = true;
            if (attribute(a, a_end, 'r', &v, &size)) {
                size_t i = 0, c = 0;
                for (; i < size && i < 3 && (v[i] | 0x20) >= 'a' && (v[i] | 0x20) <= 'z'; i++)
                    c = c * 26 + (size_t)((v[i] | 0x20) - 'a' + 1);
                size_t r;
                if (c && number(v + i, size - i, &r)) { // Excel ignores the others
                    row_number = !numbered && r > row_number ? r : row_number;
                    numbered = true;
                    if (!in_order(r == row_number && c > column))
                        return false;
                    column = c - 1;
                }
            }
            if (attribute(a, a_end, 't', &v, &size)) {
                bare = false;
                type = same(v, size, "str") ? 'x' : same(v, size, "inlineStr") ? 'i' : size == 1 ? *v : 'n';
            }
            if (attribute(a, a_end, 's', &v, &size)) {
                bare = false;
                number(v, size, &style);
            }
        } else if (n == 1 && *name == 'v') {
            in_value = has_value = true;
        } else if (n == 1 && *name == 't') {
            in_value = has_value = type == 'i' && !phonetic;
        } else if (n == 1 && *name == 'f') {
            formula = true;
            lost |= kFormula;
        } else if (same(name, n, "rPh")) {
            phonetic++;
        } else if (same(name, n, "row")) {
            row.clear();
            column = 0;
            size_t r = 0;
            numbered = attribute(a, a_end, 'r', &v, &size) && number(v, size, &r);
            r = numbered ? r : row_number + 1;
            if (!in_order(r && r >= row_number))
                return false;
            row_number = r;
            lost |= is_hidden(a, a_end) ? kHidden : 0;
        }
        return true;
    }

    void text(const char* p, size_t n, bool entities)
    {
        if (in_value)
            add_text(value, p, n, entities);
    }

    bool close(const char* name, size_t n)
    {
        in_value = false;
        if (!in_data)
            return true;
        if (n == 1 && *name == 'c') {
            const Cell c = finish();
            if (c.size || (bare && !has_value && !formula)) {
                if (column >= kMostColumns || row_number > kMostRows)
                    error = L"The workbook is damaged: a cell is out of the sheet";
                if (error)
                    return false;
                memory.filled++;
                if (row.size() < column) {
                    memory.empty += column - row.size();
                    if (!enough())
                        return false;
                    row.resize(column);
                }
                row.push_back(c);
            }
            column++;
        } else if (same(name, n, "rPh")) {
            phonetic--;
        } else if (same(name, n, "row")) {
            if (!row.empty()) {
                if (sheet.rows() < row_number)
                    memory.empty_rows += row_number - 1 - sheet.rows();
                if (!enough())
                    return false;
                if (sheet.rows() == row_number) { // it is there already
                    const size_t at = sheet.row_start.back();
                    if (sheet.cells.size() - at < row.size())
                        sheet.cells.resize(at + row.size());
                    for (size_t i = 0; i < row.size(); i++)
                        if (row[i].size) {
                            lost |= sheet.cells[at + i].size ? kTwice : 0;
                            sheet.cells[at + i] = row[i];
                        }
                } else {
                    sheet.row_start.resize(row_number, sheet.cells.size());
                    sheet.cells.insert(sheet.cells.end(), row.begin(), row.end());
                }
                row.clear();
            }
        } else if (same(name, n, "sheetData")) {
            in_data = false;
        }
        return !error;
    }

    bool enough()
    {
        if (memory.sparse())
            error = L"The cells of this workbook are too far from each other, so it needs too much memory";
        else if (memory.too_big())
            error = L"The workbook has too many cells: more than 200 million";
        return !error;
    }

    Cell make(CellType t, const std::string& s)
    {
        if (!ascii(s.data(), s.size()) && !valid_utf8(s.data(), s.size()))
            error = L"The workbook is damaged: some characters are not valid";
        return table.make(s.empty() ? CellType::Empty : t, s);
    }

    Cell finish()
    {
        if (type == 'i' || type == 'x') {
            if (remove_escapes(value))
                lost |= kBroken;
            return make(CellType::Text, value);
        }
        if (!has_value || value.empty()) {
            lost |= formula ? kNoResult : 0;
            return Cell();
        }
        if (type == 's') {
            size_t i;
            number(value.data(), value.size(), &i);
            if (!digit(value[0]) || i >= strings.size()) {
                error = L"The workbook is damaged: a text is missing";
                return Cell();
            }
            return strings[i];
        }
        if (type == 'b') {
            const bool yes = value[0] == '1' || value[0] == 't';
            return as_shown ? make(CellType::Text, yes ? "TRUE" : "FALSE") : make(CellType::Bool, yes ? "true" : "false");
        }
        if (type == 'e')
            return make(CellType::Error, value);
        static const Format none;
        const Format& f = style < formats.cells.size() ? formats.list[formats.cells[style]] : none;
        if (type == 'd') {
            double v = 0;
            const Cell c = iso_number(value.c_str(), &v) ? date(v, f, false) : Cell();
            return c.size ? c : make(CellType::Text, value);
        }

        int decimals = 0;
        const bool plain = scan_number(value.data(), value.size(), '.', &decimals);
        if (!plain || f.shows != Shows::Number) {
            // Whole numbers with more digits than a double can hold stay as they are.
            size_t digits = value[0] == '-';
            while (digits < value.size() && digit(value[digits]))
                digits++;
            char* end = nullptr;
            const double v = strtod(value.c_str(), &end);
            if (*end || !std::isfinite(v))
                return make(CellType::Text, value);
            if (f.shows != Shows::Number) {
                const Cell c = date(v, f, shift_1904);
                if (c.size)
                    return c;
            }
            if (!plain && !(digits == value.size() && digits > 15 && digits < 400 && digit(value[value[0] == '-']) && value[value[0] == '-'] != '0'))
                value = number_text(v);
        }
        if (f.unit)
            lost |= kUnit;
        const size_t minus = value[0] == '-';
        if (f.zeros && value.find_first_not_of("0123456789", minus) == std::string::npos) {
            // A postal code or the like: its zeros are part of it.
            if (value.size() - minus < f.zeros)
                value.insert(minus, f.zeros - (value.size() - minus), '0');
            return make(CellType::Text, value);
        }
        if (as_shown && f.percent)
            value = number_text(strtod(value.c_str(), nullptr) * 100);
        if (as_shown && (f.decimals || f.points) && value.find('E') == std::string::npos) {
            size_t point = value.find('.');
            if (point == std::string::npos && f.decimals) {
                // A mixed column can have whole numbers with this format, and they show zeros too.
                point = value.size();
                value += '.';
            }
            while (f.decimals && value.size() - point - 1 < (size_t)f.decimals)
                value += '0';
            if (f.comma || f.points) {
                if (point != std::string::npos)
                    value[point] = ',';
                for (size_t i = std::min(point, value.size()); f.points && i > minus + 3; value.insert(i, 1, '.'))
                    i -= 3;
                return make(CellType::Text, value);
            }
        }
        if (as_shown && f.percent)
            return make(CellType::Text, value + "%");
        return make(CellType::Number, value);
    }

    // Empty when the number is not a date for Excel.
    Cell date(double v, const Format& f, bool from_1904)
    {
        if (v < 0 || v >= 2958466)
            return Cell();
        double day = std::floor(v);
        const double exact = (v - day) * 86400;
        int seconds = (int)std::floor(exact + 0.5);
        lost |= std::fabs(exact - seconds) > 0.0005 ? kFraction : 0;
        if (seconds == 86400) {
            seconds = 0;
            day++;
        }
        char t[40];
        const int h = seconds / 3600, m = seconds / 60 % 60, s = seconds % 60;
        if (f.shows == Shows::Elapsed || (day == 0 && (f.shows == Shows::Time || (f.shows == Shows::DateTime && !from_1904)))) {
            snprintf(t, sizeof t, "%02d:%02d:%02d", (int)day * 24 + h, m, s);
            return make(CellType::Time, t);
        }
        if (from_1904)
            day += 1462;
        if (day < 1 || day >= 2958466)
            return Cell();
        Moment d = date_from_1970((int)day + kDay0 + (day < 60));
        if (day == 60) { // Excel believes that 1900 had this day
            d.year = 1900;
            d.month = 2;
            d.day = 29;
        }
        d.hour = h;
        d.minute = m;
        d.second = s;
        if (as_shown && !f.look.empty())
            return make(CellType::Text, render(f.look.data(), f.look.size(), d));
        const bool time = seconds || f.shows != Shows::Date;
        snprintf(t, sizeof t, time ? "%04d-%02d-%02dT%02d:%02d:%02d" : "%04d-%02d-%02d", d.year, d.month, d.day, h, m, s);
        return make(time ? CellType::DateTime : CellType::Date, t);
    }
};
}

// True for the formats of date_format, and not for others that an editor repeats.
static bool own_date(const char* p)
{
    std::string seen;
    char sep = 0;
    for (int i = 0; i < 3; i++) {
        if (i) {
            if (*p++ != '\\' || !*p || !strchr("-/.", *p) || (sep && *p != sep))
                return false;
            sep = *p++;
        }
        const char c = *p;
        size_t n = 0;
        while (*p == c && c)
            p++, n++;
        if (!c || seen.find(c) != std::string::npos || !(c == 'y' ? n == 4 : (c == 'm' || c == 'd') && n < 3))
            return false;
        seen += c;
    }
    if (*p == '\\' && (p[1] == ' ' || p[1] == 'T')) {
        p += 2;
        return !strcmp(p, "hh:mm") || !strcmp(p, "hh:mm:ss");
    }
    return !*p;
}

static Format read_format(const std::string& code)
{
    Format f;
    f.shows = format_shows(code);
    if (f.shows != Shows::Number) {
        const size_t half = code.size() / 2;
        if (code.size() % 2 && code[half] == ';' && !code.compare(0, half, code, half + 1, half) && own_date(code.substr(0, half).c_str()))
            f.look = code.substr(0, half);
        return f;
    }
    if (code.size() > 1 && code.size() < 40 && code.find_first_not_of('0') == std::string::npos)
        f.zeros = code.size();
    // "[$-" is only a language, and "$" also comes as "[$$-409]".
    for (size_t i = 0; i < code.size() && code[i] != ';'; i++)
        f.unit |= (code[i] == '"' && i + 1 < code.size() && code[i + 1] != '"') || code[i] == '$' ? !(i && code[i - 1] == '[' && i + 1 < code.size() && code[i + 1] == '-') : (uint8_t)code[i] >= 0x80;
    const std::string first = code.substr(0, code.find(';')); // the others are for negative numbers and zero
    f.percent = !first.empty() && first.back() == '%' && first.find_first_not_of("#,0.% \\") == std::string::npos;
    if (f.percent) {
        const size_t point = first.find('.');
        f.decimals = point == std::string::npos ? 0 : (int)std::min<size_t>(first.find_first_not_of('0', point + 1) - point - 1, 30);
        return f;
    }
    size_t n = 2;
    while (n < code.size() && code[n] == '0')
        n++;
    if (n > 2 && n < 40 && !code.compare(0, 2, "0.")) {
        const int decimals = (int)n - 2;
        f.comma = code == number_format(decimals, ColumnKind::Comma);
        f.decimals = f.comma || n == code.size() ? decimals : 0;
    } else if (!code.compare(0, 5, "#,##0")) {
        const int decimals = first.size() > 6 && first.size() < 24 ? (int)first.size() - 6 : 0;
        f.points = code == number_format(decimals, ColumnKind::Points);
        f.decimals = f.points ? decimals : 0;
    }
    return f;
}

// The formats that do not come in the file.
static Format builtin_format(int id)
{
    Format f;
    if ((id >= 14 && id <= 17) || (id >= 27 && id <= 31) || id == 36 || (id >= 50 && id <= 54) || id == 57 || id == 58)
        f.shows = Shows::Date;
    else if ((id >= 18 && id <= 21) || (id >= 32 && id <= 35) || id == 45 || id == 47 || id == 55 || id == 56)
        f.shows = Shows::Time;
    else if (id == 22)
        f.shows = Shows::DateTime;
    else if (id == 46)
        f.shows = Shows::Elapsed;
    else if (id == 2)
        f.decimals = 2;
    else if (id == 9 || id == 10) {
        f.percent = true;
        f.decimals = id == 9 ? 0 : 2;
    } else if ((id >= 5 && id <= 8) || id == 42 || id == 44)
        f.unit = true; // money
    return f;
}

// "../a/b.xml" from "xl/".
static std::string resolve(const std::string& folder, const std::string& target)
{
    if (!target.empty() && target[0] == '/')
        return target.substr(1);
    std::string base = folder, rest = target;
    while (!rest.compare(0, 3, "../") || !rest.compare(0, 2, "./")) {
        if (rest[1] == '.') {
            const size_t slash = base.size() > 1 ? base.rfind('/', base.size() - 2) : std::string::npos;
            base.resize(slash == std::string::npos ? 0 : slash + 1);
        }
        rest.erase(0, rest[1] == '.' ? 3 : 2);
    }
    return base + rest;
}

namespace {
struct Link { std::string id, type, target; };
}

static bool ends_with(const std::string& s, const char* end)
{
    const size_t n = strlen(end);
    return s.size() >= n && !s.compare(s.size() - n, n, end);
}

// The encoding of XML that is not UTF-8. Excel reads it, but almost nobody writes it. Auto for one
// that is not known here.
static bool other_encoding(const std::string& start, Encoding* encoding)
{
    if (start.size() > 1 && (!start[0] || !start[1] || (uint8_t)start[0] >= 0xFE)) {
        *encoding = (uint8_t)start[0] == 0xFE || !start[0] ? Encoding::Utf16Be : Encoding::Utf16Le;
        return true;
    }
    const std::string head = start.substr(0, start.compare(0, 5, "<?xml") ? 0 : start.find("?>"));
    size_t at = head.find("encoding");
    if (at == std::string::npos || (at = head.find_first_of("\"'", at)) == std::string::npos)
        return false;
    std::string name = head.substr(at + 1, head.find(head[at], at + 1) - at - 1);
    for (char& c : name)
        c = c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
    if (name == "utf-8" || name == "us-ascii")
        return false;
    *encoding = name == "iso-8859-1" || name == "windows-1252" ? Encoding::Windows1252 : Encoding::Auto;
    return true;
}

namespace {
// The parts of a workbook. Like Excel, it refuses what two programs could read in two ways.
class Parts {
public:
    Parts(const ZipReader& zip, const TableStep& step) : zip_(zip), step_(step), given_(zip.entries().size()) {}

    // When the ZIP is good, what is wrong is the XML.
    std::wstring why() const { return unknown_ ? L"The workbook has a text encoding that LightConvert does not know. Save it again with Excel" : zip_error(status_ == ZipStatus::Ok || status_ == ZipStatus::Stopped ? ZipStatus::Damaged : status_); }

    // False when a name is there twice.
    bool open()
    {
        for (const ZipEntry& e : zip_.entries()) {
            if ((at_.size() & 0xFFF) == 0xFFF && !step_(0))
                return false;
            const std::string name = key(e.name);
            const size_t i = names_.find(name.data(), name.size());
            if (i < at_.size() && !e.folder)
                return false;
            if (i == at_.size())
                at_.push_back(&e);
        }
        return true;
    }

    const ZipEntry* find(const std::string& name)
    {
        const std::string k = key(name);
        const size_t i = names_.find(k.data(), k.size());
        return i < at_.size() ? at_[i] : nullptr;
    }

    bool extract(const ZipEntry& e, const ByteSink& sink)
    {
        // What a part can expand to: real sheets are far from this. Excel lets several sheets use
        // the same part, and then all of them share the limit.
        uint64_t& given = given_[(size_t)(&e - zip_.entries().data())];
        const uint64_t room = (64ull << 20) + e.packed * 400, most = room > given ? room - given : 0;
        given += e.size;
        bool first = true, other = false;
        Encoding encoding = Encoding::Utf8;
        std::string all;
        status_ = ZipStatus::Damaged;
        if (!zip_.agrees(e))
            return false;
        status_ = zip_.extract(
            e,
            [&](const uint8_t* d, size_t n) {
                if (first) {
                    const std::string start((const char*)d, n < 200 ? n : 200);
                    other = other_encoding(start, &encoding);
                    const size_t mark = start.compare(0, 3, "\xEF\xBB\xBF") ? 0 : 3;
                    d += mark;
                    n -= mark;
                }
                first = false;
                if (!other)
                    return sink(d, n);
                all.append((const char*)d, n);
                return all.size() < kMostXml && step_(0);
            },
            most < left_ ? most : left_);
        left_ -= e.size < left_ ? e.size : left_;
        if (status_ != ZipStatus::Ok || !other)
            return status_ == ZipStatus::Ok;
        status_ = ZipStatus::Damaged;
        unknown_ = encoding == Encoding::Auto;
        if (unknown_)
            return false;
        bool damaged = false;
        all = decode_text((const uint8_t*)all.data(), all.size(), encoding, nullptr, false, &damaged);
        return !damaged && sink((const uint8_t*)all.data(), all.size());
    }

    bool load(const ZipEntry& e, std::string* xml)
    {
        xml->clear();
        if (!extract(e, [&](const uint8_t* d, size_t n) { xml->append((const char*)d, n); return xml->size() < kMostXml && step_(0); }))
            return false;
        status_ = ZipStatus::Damaged;
        return valid_utf8(xml->data(), xml->size());
    }

    // False when they are there and are damaged.
    bool links(const std::string& part, std::vector<Link>* links)
    {
        const size_t slash = part.rfind('/') + 1; // 0 without folder
        const ZipEntry* e = find(part.substr(0, slash) + "_rels/" + part.substr(slash) + ".rels");
        if (!e)
            return true;
        std::string xml;
        if (!load(*e, &xml))
            return false;
        XmlReader x(xml);
        for (XmlReader::Token t; (t = x.next()) != XmlReader::End;)
            if (t == XmlReader::Open && x.is("Relationship"))
                links->push_back({x.get("Id"), x.get("Type"), resolve(part.substr(0, slash), x.get("Target"))});
        return !x.depth();
    }

private:
    static std::string key(std::string name)
    {
        for (char& c : name)
            c = c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
        return name;
    }

    static const size_t kMostXml = 256 << 20;
    const ZipReader& zip_;
    const TableStep& step_;
    ZipStatus status_ = ZipStatus::Damaged;
    bool unknown_ = false;
    uint64_t left_ = 8ull << 30; // for all the parts
    std::vector<uint64_t> given_; // bytes that each entry gave
    NameIndex names_;
    std::vector<const ZipEntry*> at_; // of each name
};
}

bool read_xlsx(Table& table, const ZipReader& zip, bool as_shown, const TableStep& step, std::wstring* error)
{
    const auto fail = [&](const std::wstring& why) {
        *error = why;
        return false;
    };
    Parts files(zip, step);
    std::vector<Link> links;
    if (!files.open())
        return fail(L"The workbook is damaged: it has two parts with the same name");
    if (!files.links("", &links))
        return fail(files.why());
    std::string book = "xl/workbook.xml", xml;
    for (const Link& l : links)
        if (ends_with(l.type, "/officeDocument"))
            book = l.target;
    links.clear();
    if (ends_with(book, ".bin"))
        return fail(L"This is a binary workbook (XLSB). Save it as XLSX in Excel and try again");
    const ZipEntry* e = files.find(book);
    if (!e)
        return fail(L"This is not an Excel workbook, or it is damaged");
    if (!files.load(*e, &xml) || !files.links(book, &links))
        return fail(files.why());

    struct Part { std::string name; const ZipEntry* entry; };
    std::vector<Part> parts, hidden_parts;
    Formats formats;
    NameIndex ids; // of the links, in the same order
    std::vector<size_t> link_at;
    for (size_t i = 0; i < links.size(); i++)
        if (ids.find(links[i].id.data(), links[i].id.size()) == link_at.size())
            link_at.push_back(i);
    unsigned lost = 0;
    bool from_1904 = false, missing = false;
    std::wstring hidden;
    {
        XmlReader x(xml);
        for (XmlReader::Token t; (t = x.next()) != XmlReader::End;) {
            if (t != XmlReader::Open)
                continue;
            if (x.is("workbookPr")) {
                const std::string v = x.get("date1904");
                from_1904 = v == "1" || v == "true";
            } else if (x.is("sheet")) {
                const std::string id = x.get("r:id", x.get("id").c_str()), state = x.get("state");
                const std::string name = x.get("name");
                const size_t at = ids.find(id.data(), id.size());
                const Link* link = at < link_at.size() ? &links[link_at[at]] : nullptr;
                if (!step(0))
                    return false;
                if (parts.size() + hidden_parts.size() >= kMostSheets)
                    return fail(L"The workbook has too many sheets: more than 10,000");
                if (link && !ends_with(link->type, "/worksheet")) {
                    lost |= kCharts;
                    continue;
                }
                const ZipEntry* s = link ? files.find(link->target) : nullptr;
                if (state == "hidden" || state == "veryHidden") {
                    add_name(&hidden, name);
                    if (s)
                        hidden_parts.push_back({name, s});
                } else {
                    missing |= !s;
                    if (s)
                        parts.push_back({name, s});
                }
            }
        }
        missing |= x.depth() != 0; // it is cut
    }
    if (parts.empty() && !missing && !hidden_parts.empty()) {
        parts.swap(hidden_parts); // the only data is there
        table.notes.push_back(L"The sheets with data are hidden, and they were converted: " + hidden);
    } else if (!hidden.empty()) {
        table.notes.push_back(L"Hidden sheets were left out: " + hidden);
    }
    if (parts.empty() && (lost & kCharts))
        return fail(L"This workbook has only charts, and no data");
    if (parts.empty() || missing)
        return fail(L"The workbook is damaged: it has no sheets, or some are missing");

    SharedStrings strings(table);
    for (const Link& l : links) {
        if (ends_with(l.type, "/styles") && (e = files.find(l.target))) {
            if (!files.load(*e, &xml))
                return fail(files.why());
            // Excel has a limit of 65,490 styles.
            NameIndex numbers; // of the formats, in the order of the list
            const size_t most = 200000;
            size_t count = 0;
            bool cells = false;
            formats = Formats();
            XmlReader x(xml);
            for (XmlReader::Token t; (t = x.next()) != XmlReader::End;) {
                if ((++count & 0xFFF) == 0 && !step(0))
                    return false;
                if (x.is("cellXfs")) {
                    cells = t == XmlReader::Open || (cells && t != XmlReader::Close);
                } else if (t == XmlReader::Open && (x.is("numFmt") || (cells && x.is("xf")))) {
                    const std::string id = x.get("numFmtId");
                    const size_t at = numbers.find(id.data(), id.size());
                    if (at == formats.list.size())
                        formats.list.push_back(builtin_format(atoi(id.c_str())));
                    if (x.is("xf"))
                        formats.cells.push_back((uint32_t)at);
                    else
                        formats.list[at] = read_format(x.get("formatCode"));
                    if (formats.list.size() > most || formats.cells.size() > most)
                        return fail(L"The workbook is damaged: it has too many styles");
                }
            }
            if (x.depth())
                return fail(zip_error(ZipStatus::Damaged));
        } else if (ends_with(l.type, "/sharedStrings") && (e = files.find(l.target))) {
            XmlPieces<SharedStrings> pieces(strings);
            if (!files.extract(*e, [&](const uint8_t* d, size_t n) { return pieces.add(d, n) && step(0); }) || !pieces.complete())
                return fail(files.why());
            lost |= strings.broken ? kBroken : 0;
        }
    }

    TableSize size;
    double total = 1, done = 0;
    for (const Part& p : parts)
        total += (double)p.entry->size;
    for (const Part& p : parts) {
        table.sheets.emplace_back();
        Sheet& sheet = table.sheets.back();
        sheet.name = p.name;
        SheetReader reader(table, sheet, size, strings.list, formats, from_1904, as_shown);
        XmlPieces<SheetReader> pieces(reader);
        const bool ok = files.extract(*p.entry, [&](const uint8_t* d, size_t n) {
            done += (double)n;
            return pieces.add(d, n) && step(done / total);
        });
        if (!ok || !pieces.complete())
            return fail(reader.error ? reader.error : files.why());
        sheet.header = guess_header(sheet);
        lost |= reader.lost;
    }
    for (const ZipEntry& z : zip.entries()) {
        const auto has = [&](const char* what) { return z.name.find(what) != std::string::npos; };
        lost |= has("/media/") || has("/charts/") || has("/drawings/drawing") ? kPictures : 0;
        lost |= has("/comments") || has("/threadedComments/") ? kComments : 0;
    }
    if (lost & kNoResult)
        lost &= ~(unsigned)kFormula; // that note already talks about them
    for (size_t i = 0; i < sizeof kLost / sizeof *kLost; i++)
        if (lost >> i & 1)
            table.notes.push_back(kLost[i]);
    return true;
}
