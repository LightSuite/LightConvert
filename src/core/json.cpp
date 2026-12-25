#include "json.h"

#include <cstring>

#include "text.h"

static const size_t kDepth = 256;
static const size_t kMostName = 10000, kMostNames = 32 << 20; // bytes of one name and of all

// Thrown for what is right but does not fit in a table.
struct TooMuch { const wchar_t* why; };

static bool digit(char c) { return c >= '0' && c <= '9'; }

static const char* spaces(const char* p, const char* end)
{
    while (p < end && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t'))
        p++;
    return p;
}

static const char* number_end(const char* p, const char* end)
{
    const char* const from = p;
    p += p < end && *p == '-';
    const char* q = p;
    while (p < end && digit(*p))
        p++;
    if (p == q || (*q == '0' && p - q > 1))
        return from;
    if (p < end && *p == '.') {
        q = ++p;
        while (p < end && digit(*p))
            p++;
        if (p == q)
            return from;
    }
    if (p < end && (*p == 'e' || *p == 'E')) {
        p++;
        p += p < end && (*p == '+' || *p == '-');
        q = p;
        while (p < end && digit(*p))
            p++;
        if (p == q)
            return from;
    }
    return p;
}

// From after the first quote to after the last one, or null when it is wrong.
static const char* string_end(const char* p, const char* end, const wchar_t** why, const char** bad)
{
    const char* const from = p;
    for (;; p++) {
        while (p < end && *p != '"' && *p != '\\')
            p++;
        if (p >= end) {
            *why = L"a text never closes";
            *bad = from - 1;
            return nullptr;
        }
        if (*p == '"')
            return p + 1;
        const char* const slash = p;
        bool good = ++p < end && *p && strchr("\"\\/bfnrtu", *p);
        for (int i = 0; good && slash[1] == 'u' && i < 4; i++) {
            const char c = ++p < end ? (char)(*p | 0x20) : 0;
            good = digit(c) || (c >= 'a' && c <= 'f');
        }
        if (!good) {
            *why = L"there is a wrong \\ in a text";
            *bad = slash;
            return nullptr;
        }
    }
}

// Checks all the text first, so what comes later can trust it. Without recursion.
static bool check(const char* p, const char* const end, bool lines, std::wstring* error)
{
    const char* const begin = p;
    const char* bad = nullptr;
    const wchar_t* why = nullptr;
    std::string open; // the brackets around p
    enum { Value, Key, After } state = Value;
    bool any = false;
    while (!why) {
        p = spaces(p, end);
        bad = p;
        if (state == After) {
            if (open.empty()) {
                if (p == end)
                    return true;
                if (!lines) {
                    why = L"there is more text after the end";
                    break;
                }
                state = Value;
                continue;
            }
            if (p < end && *p == ',') {
                p++;
                state = open.back() == '{' ? Key : Value;
            } else if (p < end && *p == (open.back() == '{' ? '}' : ']')) {
                p++;
                open.pop_back();
            } else {
                why = p == end ? L"the file ends too soon" : L"there is something missing here, like a comma or a bracket";
            }
            continue;
        }
        if (p == end) {
            if (state == Value && open.empty() && any && lines)
                return true;
            why = any ? L"the file ends too soon" : L"the file is empty";
            break;
        }
        any = true;
        if (state == Key) {
            if (*p != '"') {
                why = L"a name between quotes was expected";
            } else if ((p = string_end(p + 1, end, &why, &bad))) {
                bad = p = spaces(p, end);
                if (p == end || *p++ != ':')
                    why = L"a colon was expected";
                state = Value;
            }
            continue;
        }
        state = After;
        if (*p == '{' || *p == '[') {
            if (open.size() == kDepth) {
                why = L"it has too many levels";
                break;
            }
            const char close = *p == '{' ? '}' : ']';
            open += *p;
            p = spaces(p + 1, end);
            if (p < end && *p == close) {
                p++;
                open.pop_back();
            } else {
                state = close == '}' ? Key : Value;
            }
        } else if (*p == '"') {
            p = string_end(p + 1, end, &why, &bad);
        } else {
            const size_t left = (size_t)(end - p);
            const char* after = number_end(p, end);
            if (after == p)
                after += left >= 4 && (!memcmp(p, "true", 4) || !memcmp(p, "null", 4)) ? 4 : left >= 5 && !memcmp(p, "false", 5) ? 5 : 0;
            if (after == p || (after < end && !strchr(" \t\r\n,]}", *after)))
                why = L"this is not a JSON value";
            p = after;
        }
    }
    size_t line = 1, character = 1;
    for (const char* q = begin; q < bad; q++) {
        character += ((uint8_t)*q & 0xC0) != 0x80;
        if (*q == '\n') {
            line++;
            character = 1;
        }
    }
    *error = L"The JSON is wrong in line " + std::to_wstring(line) + L", character " + std::to_wstring(character) + L": " + why;
    return false;
}

// ---- Reading what is already checked ----

static char* spaces(char* p) // there is always something after them, at least a 0
{
    while (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')
        p++;
    return p;
}

static char* skip_string(char* p)
{
    for (p++; *p != '"'; p++)
        p += *p == '\\';
    return p + 1;
}

static char* skip_value(char* p)
{
    if (*p == '"')
        return skip_string(p);
    if (*p != '{' && *p != '[') {
        while (*p && !strchr(" \t\r\n,]}", *p))
            p++;
        return p;
    }
    size_t depth = 0;
    do {
        if (*p == '"') {
            p = skip_string(p);
            continue;
        }
        depth += *p == '{' || *p == '[';
        depth -= *p == '}' || *p == ']';
        p++;
    } while (depth);
    return p;
}

static uint32_t hex4(const char* p)
{
    uint32_t v = 0;
    for (int i = 0; i < 4; i++)
        v = v << 4 | (uint32_t)(digit(p[i]) ? p[i] - '0' : (p[i] | 0x20) - 'a' + 10);
    return v;
}

// Decodes a string in its own place, because the result is never longer.
static char* read_string(char* p, Cell* c, bool* damaged)
{
    char* const from = ++p;
    while (*p != '"' && *p != '\\')
        p++;
    char* to = p;
    std::string one;
    while (*p != '"') {
        if (*p != '\\') {
            *to++ = *p++;
            continue;
        }
        p++;
        if (*p != 'u') {
            static const char codes[] = "b\bf\fn\nr\rt\t";
            const char* code = strchr(codes, *p);
            *to++ = code ? code[1] : *p;
            p++;
            continue;
        }
        uint32_t cp = hex4(p + 1);
        p += 5;
        if (cp >= 0xD800 && cp < 0xDC00 && p[0] == '\\' && p[1] == 'u') {
            const uint32_t low = hex4(p + 2);
            if (low >= 0xDC00 && low < 0xE000) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                p += 6;
            }
        }
        *damaged |= cp >= 0xD800 && cp < 0xE000; // half of a character
        one.clear();
        append_utf8(one, cp);
        memcpy(to, one.data(), one.size());
        to += one.size();
    }
    c->type = CellType::Text;
    c->data = from;
    c->size = (uint32_t)(to - from);
    return p + 1;
}

// Any value as one cell. Lists and objects become JSON text without spaces.
static char* read_value(char* p, Cell* c, bool* damaged)
{
    *c = Cell();
    if (*p == '"')
        return read_string(p, c, damaged);
    char* const from = p;
    char* const end = skip_value(p);
    if (*p == 'n')
        return end;
    c->type = *p == 't' || *p == 'f' ? CellType::Bool : CellType::Number;
    char* to = end;
    if (*p == '{' || *p == '[') {
        c->type = CellType::Text;
        to = p;
        while (p < end) {
            if (*p == '"') {
                char* const after = skip_string(p);
                memmove(to, p, (size_t)(after - p));
                to += after - p;
                p = after;
            } else {
                if (*p != ' ' && *p != '\n' && *p != '\r' && *p != '\t')
                    *to++ = *p;
                p++;
            }
        }
    }
    c->data = from;
    c->size = (uint32_t)(to - from);
    return end;
}

namespace {
class Rows {
public:
    Rows(Table& table, Sheet& sheet, const char* begin, const char* end, const TableStep& step, TableSize* size, bool* damaged) : table_(table), sheet_(sheet), begin_(begin), end_(end), step_(step), size_(*size), damaged_(damaged) {}

    // The elements of a list from after its bracket, or the values until the end of the text.
    char* read(char* p, bool list, bool* stopped)
    {
        bool objects = false, lists = false;
        for (char* q = spaces(p); *q && *q != ']' && !objects; q = spaces(*q == ',' ? q + 1 : q)) {
            objects = *q == '{';
            lists |= *q == '[';
            q = spaces(skip_value(q));
        }
        std::vector<Cell> row;
        std::vector<size_t> last; // the row that wrote each column
        for (p = spaces(p); *p && !(list && *p == ']'); p = spaces(*p == ',' ? p + 1 : p)) {
            if ((sheet_.rows() & 0xFFF) == 0 && !step_((double)(p - begin_) / (double)(end_ - begin_))) {
                *stopped = true;
                return p;
            }
            sheet_.row_start.push_back(sheet_.cells.size());
            row.clear();
            if (objects) {
                path_.clear();
                next_ = 0;
                if (*p == '{') {
                    p = object(p, &row, &last);
                } else {
                    Cell c;
                    p = read_value(p, &c, damaged_);
                    set("value", 5, c, &row, &last);
                }
            } else if (lists && *p == '[') {
                for (p = spaces(p + 1); *p != ']'; p = spaces(*p == ',' ? p + 1 : p)) {
                    row.emplace_back();
                    p = spaces(read_value(p, &row.back(), damaged_));
                    if (row.size() > kMostTableColumns)
                        throw TooMuch{L"This JSON has a list with too many values for a row: more than 1 million"};
                }
                p++;
            } else {
                row.emplace_back();
                p = read_value(p, &row.back(), damaged_);
            }
            if (!objects)
                size_.filled += row.size();
            size_.empty_rows += row.empty();
            if (size_.too_big())
                throw TooMuch{L"This JSON has too many values for a table: more than 200 million"};
            sheet_.cells.insert(sheet_.cells.end(), row.begin(), row.end());
            p = spaces(p);
        }
        if (objects)
            add_header();
        else
            sheet_.header = guess_header(sheet_);
        return p;
    }

    // One object alone.
    char* read_object(char* p)
    {
        std::vector<Cell> row;
        std::vector<size_t> last;
        sheet_.row_start.push_back(0);
        p = object(p, &row, &last);
        sheet_.cells = std::move(row);
        add_header();
        return p;
    }

private:
    // Calls itself for the objects inside, never more than kDepth times.
    char* object(char* p, std::vector<Cell>* row, std::vector<size_t>* last)
    {
        const size_t outer = path_.size();
        for (p = spaces(p + 1); *p != '}'; p = spaces(*p == ',' ? p + 1 : p)) {
            Cell key, c;
            p = spaces(read_string(p, &key, damaged_));
            p = spaces(p + 1);
            const char* name = key.data;
            size_t size = key.size;
            const bool inside = *p == '{' && *spaces(p + 1) != '}';
            if (outer + size > kMostName)
                throw TooMuch{L"This JSON has names that are too long for the columns of a table"};
            if (inside || outer) {
                path_.resize(outer);
                path_.append(name, size);
                name = path_.data();
                size = path_.size();
            }
            if (inside) {
                path_ += '.';
                p = object(p, row, last);
            } else {
                p = read_value(p, &c, damaged_);
                set(name, size, c, row, last);
            }
            p = spaces(p);
        }
        path_.resize(outer);
        return p + 1;
    }

    void set(const char* name, size_t size, const Cell& c, std::vector<Cell>* row, std::vector<size_t>* last)
    {
        // The objects of a list usually have the same names in the same order.
        size_t i = next_;
        const std::vector<std::string>& names = index_.names();
        if (i >= names.size() || names[i].size() != size || memcmp(names[i].data(), name, size) != 0)
            i = index_.find(name, size);
        if (i == last->size()) {
            last->push_back(0);
            names_size_ += size;
            if (names_size_ > kMostNames || i >= kMostTableColumns)
                throw TooMuch{L"The objects of this JSON have too many different names for the columns of a table"};
        }
        next_ = i + 1;
        size_.filled++;
        if (row->size() <= i) {
            size_.empty += i - row->size();
            if (size_.sparse())
                throw TooMuch{L"The objects of this JSON have names too different from each other for one table"};
            row->resize(i + 1);
        }
        if ((*last)[i] == sheet_.rows() && !repeated_) {
            repeated_ = true;
            table_.notes.push_back(L"Some objects repeat a name: only the last value was kept");
        }
        (*last)[i] = sheet_.rows();
        (*row)[i] = c;
    }

    // The names are known only at the end.
    void add_header()
    {
        std::vector<Cell> header;
        for (const std::string& n : index_.names())
            header.push_back(table_.make(CellType::Text, n));
        for (size_t& r : sheet_.row_start)
            r += header.size();
        sheet_.cells.insert(sheet_.cells.begin(), header.begin(), header.end());
        sheet_.row_start.insert(sheet_.row_start.begin(), 0);
        sheet_.header = true;
    }

    Table& table_;
    Sheet& sheet_;
    const char* begin_;
    const char* end_;
    const TableStep& step_;
    NameIndex index_;
    std::string path_;
    size_t next_ = 0, names_size_ = 0;
    TableSize& size_;
    bool repeated_ = false;
    bool* damaged_;
};
}

static bool read_tables(Table& table, std::string text, bool lines, const TableStep& step, std::wstring* error, bool* damaged)
{
    std::string& all = const_cast<std::string&>(table.keep(std::move(text)));
    char* p = &all[0];
    const char* const end = p + all.size();
    // Some files with one object in each line are called .json.
    const char* first = spaces(p, end);
    if (!check(p, end, lines || (first < end && *first == '{'), error))
        return false;
    p = spaces(p);
    TableSize size;
    bool stopped = false;
    const auto add = [&](const std::string& name) -> Sheet& {
        table.sheets.emplace_back();
        table.sheets.back().name = name;
        return table.sheets.back();
    };

    const bool alone = !*spaces(skip_value(p));
    if (*p == '[' && alone && !lines) {
        Rows(table, add(""), p, end, step, &size, damaged).read(p + 1, true, &stopped);
        return !stopped;
    }
    if (*p != '{' || !alone || lines) {
        Rows(table, add(""), p, end, step, &size, damaged).read(p, false, &stopped);
        return !stopped;
    }

    // One object: with lists of objects it is a group of tables.
    size_t members = 0, lists = 0, rows = 0;
    for (char* q = spaces(p + 1); *q != '}'; q = spaces(*q == ',' ? q + 1 : q)) {
        q = spaces(spaces(skip_string(q)) + 1);
        const char in = *q == '[' ? *spaces(q + 1) : 0;
        members++;
        lists += in == '{';
        rows += in == '[' || in == ']';
        q = spaces(skip_value(q));
    }
    if (!lists && !(rows && rows == members)) {
        Rows(table, add(""), p, end, step, &size, damaged).read_object(p);
        return true;
    }
    const bool all_lists = lists + rows == members;
    if (lists + rows > kMostSheets)
        throw TooMuch{L"This JSON has too many lists: more than 10,000 tables"};
    std::wstring left_out;
    for (p = spaces(p + 1); *p != '}'; p = spaces(*p == ',' ? p + 1 : p)) {
        Cell key;
        p = spaces(spaces(read_string(p, &key, damaged)) + 1);
        if (*p == '[' && (*spaces(p + 1) == '{' || all_lists)) {
            p = Rows(table, add(key.str()), all.data(), end, step, &size, damaged).read(p + 1, true, &stopped);
            if (stopped)
                return false;
            p++;
        } else {
            add_name(&left_out, key.str());
            p = skip_value(p);
        }
        p = spaces(p);
    }
    if (!left_out.empty())
        table.notes.push_back(L"Only the lists of objects were converted. Left out: " + left_out);
    return true;
}

bool read_json(Table& table, std::string text, bool lines, const TableStep& step, std::wstring* error)
{
    bool damaged = false;
    try {
        if (!read_tables(table, std::move(text), lines, step, error, &damaged))
            return false;
    } catch (const TooMuch& e) {
        *error = e.why;
        return false;
    }
    if (damaged)
        table.notes.push_back(kDamagedText);
    return true;
}

// ---- Writer ----

bool rewrite_json(std::string text, bool lines, bool to_lines, const ByteSink& out, const TableStep& step, std::wstring* error)
{
    char* p = spaces(&text[0]);
    char* const end = &text[0] + text.size();
    if (!check(text.data(), end, lines || *p == '{', error))
        return false;
    const bool list = *p == '[' && !lines; // its elements are the values
    p = spaces(p + list);
    if (!*p || (list && *p == ']')) {
        *error = L"The file has no data";
        return false;
    }
    std::string b = to_lines ? "" : "[\n";
    for (size_t n = 0; *p && !(list && *p == ']'); n++) {
        if ((n & 0xFFF) == 0 && !step((double)(p - text.data()) / (double)text.size()))
            return false;
        if (n)
            b += to_lines ? "\n" : ",\n";
        bool quoted = false;
        for (const char* const after = skip_value(p); p < after; p++) {
            if (b.size() > 200000) {
                if (!out((const uint8_t*)b.data(), b.size()) || !step((double)(p - text.data()) / (double)text.size()))
                    return false;
                b.clear();
            }
            if (*p == '"')
                quoted = !quoted;
            if ((uint8_t)*p > 32 || (quoted && *p == ' ')) {
                b += *p;
                if (*p == '\\')
                    b += *++p;
            } else if (quoted) { // some programs do not escape them, but a new line would cut the value
                add_format(b, "\\u00%zu", (size_t)(*p >> 4));
                b += "0123456789abcdef"[*p & 15];
            }
        }
        p = spaces(p);
        p = spaces(p + (list && *p == ','));
    }
    b += to_lines ? "\n" : "\n]\n";
    return out((const uint8_t*)b.data(), b.size());
}

static void append_value(std::string& b, const Cell& c, ColumnKind kind)
{
    if (c.type == CellType::Empty) {
        b += "null";
        return;
    }
    if (c.type == CellType::Bool) {
        b += c.size && (c.data[0] | 0x20) == 't' ? "true" : "false";
        return;
    }
    if (c.type == CellType::Text && c.size && kind != ColumnKind::Text && kind != ColumnKind::Date) {
        if (kind == ColumnKind::Bool) {
            b += c.size == 4 ? "true" : "false";
            return;
        }
        const size_t from = b.size();
        b.append(c.data, c.size);
        const size_t comma = kind == ColumnKind::Comma ? b.find(',', from) : std::string::npos;
        if (comma != std::string::npos)
            b[comma] = '.';
        return;
    }
    if (c.type == CellType::Number && c.size && number_end(c.data, c.data + c.size) == c.data + c.size) {
        b.append(c.data, c.size);
        return;
    }
    append_json(b, c.data, c.size);
}

bool write_json(const Table& table, const std::vector<std::vector<Column>>& columns, bool lines, const ByteSink& out, const TableStep& step)
{
    std::string b;
    size_t total = 1, done = 0;
    for (const Sheet& s : table.sheets)
        total += s.rows();
    const bool several = table.sheets.size() > 1 && !lines;
    UniqueNames sheets(1 << 30, [](const std::string& s) { return s; });
    // The names of the columns are copied, and in a workbook many can be the same long text.
    size_t names = 0;
    for (const Sheet& s : table.sheets)
        for (size_t i = 0; s.header && i < s.row_size(0); i++)
            names += s.row(0)[i].size;
    if (names > kMostNames)
        return false;
    const auto flush = [&] {
        const bool ok = out((const uint8_t*)b.data(), b.size()) && step((double)done / (double)total);
        b.clear();
        return ok;
    };
    if (several)
        b += "{\n";
    for (size_t t = 0; t < table.sheets.size(); t++) {
        const Sheet& sheet = table.sheets[t];
        if (several) {
            const std::string name = sheets.add(sheet.name);
            append_json(b, name.data(), name.size());
            b += ": ";
        }
        if (!lines)
            b += "[\n";
        std::vector<std::string> keys;
        if (sheet.header)
            for (const std::string& name : column_names(sheet)) {
                keys.emplace_back();
                append_json(keys.back(), name.data(), name.size());
                keys.back() += ':';
            }
        for (size_t r = sheet.header; r < sheet.rows(); r++) {
            if ((++done & 0xFFF) == 0 && !step((double)done / (double)total))
                return false;
            const size_t n = sheet.row_size(r);
            const Cell* row = sheet.row(r);
            const size_t most = sheet.header ? keys.size() : n;
            if (b.size() > 200000 && !flush())
                return false;
            b += sheet.header ? '{' : '[';
            for (size_t i = 0; i < most; i++) {
                if (i)
                    b += ',';
                if (sheet.header)
                    b += keys[i];
                append_value(b, i < n ? row[i] : Cell(), columns[t][i].kind);
                if (b.size() > 200000 && !flush())
                    return false;
            }
            b += sheet.header ? '}' : ']';
            b += !lines && r + 1 < sheet.rows() ? ",\n" : "\n";
        }
        if (!lines)
            b += "]";
        if (several && t + 1 < table.sheets.size())
            b += ",\n";
    }
    if (several)
        b += "\n}";
    if (!lines)
        b += "\n";
    return out((const uint8_t*)b.data(), b.size());
}
