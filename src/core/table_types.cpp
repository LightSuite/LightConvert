#include "table_types.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "text.h"

static bool digit(char c) { return c >= '0' && c <= '9'; }

bool scan_number(const char* s, size_t n, char sep, int* decimals)
{
    const char *p = s, *end = s + n;
    if (n > 18) // a sign, a zero, a point and 15 digits
        return false;
    const bool minus = p < end && *p == '-';
    p += minus;
    const char* whole = p;
    bool zero = true;
    while (p < end && digit(*p))
        zero &= *p++ == '0';
    size_t digits = (size_t)(p - whole);
    if (!digits || (*whole == '0' && digits > 1))
        return false;
    digits -= *whole == '0';
    *decimals = 0;
    if (p < end) {
        if (*p++ != sep || p == end)
            return false;
        const char* from = p;
        while (p < end && digit(*p))
            zero &= *p++ == '0';
        if (p < end)
            return false;
        *decimals = (int)(end - from);
        digits += (size_t)*decimals;
    }
    return digits <= 15 && !(minus && zero);
}

// 1.234 can be a number with decimals or, in half of the world, one thousand and something.
static bool maybe_thousands(const char* s, size_t n, int decimals)
{
    const size_t minus = s[0] == '-';
    return decimals == 3 && n - minus <= 7 && s[minus] != '0';
}

bool scan_points(const char* s, size_t n, int* decimals, bool* clear)
{
    char plain[24];
    if (n > sizeof plain)
        return false;
    size_t size = 0, group = 0, points = 0;
    int value = 0;
    bool fraction = false, address = true; // 192.168.100.101 is not a number
    for (size_t i = 0; i <= n; i++) {
        const char c = i < n ? s[i] : ',';
        if (!fraction && (c == '.' || c == ',')) {
            if (points ? group != 3 : !group)
                return false;
            address = address && value < 256 && s[i - group] != '0';
            points += c == '.';
            group = 0;
            value = 0;
            fraction = c == ',' && i < n;
        } else if (c == '.') {
            return false;
        } else if (digit(c) && !fraction) {
            if (++group > 3)
                return false;
            value = value * 10 + c - '0';
        }
        if (c != '.' && i < n)
            plain[size++] = c;
    }
    if (!scan_number(plain, size, ',', decimals))
        return false;
    *clear = fraction ? points || !maybe_thousands(s, n, *decimals) : points > 1 && !(points == 3 && address);
    return true;
}

void append_number(std::string& to, const Cell& c, ColumnKind kind)
{
    const size_t from = to.size();
    to.append(c.data, c.size);
    if (kind == ColumnKind::Points)
        to.erase(std::remove(to.begin() + (ptrdiff_t)from, to.end(), '.'), to.end());
    const size_t comma = kind == ColumnKind::Number ? std::string::npos : to.find(',', from);
    if (comma != std::string::npos)
        to[comma] = '.';
}

// ---- Dates ----

int days_from_1970(int y, int m, int d)
{
    y -= m <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const int yoe = y - era * 400;
    const int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}

Moment date_from_1970(int days)
{
    days += 719468;
    const int era = (days >= 0 ? days : days - 146096) / 146097;
    const int doe = days - era * 146097;
    const int yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const int mp = (5 * doy + 2) / 153;
    Moment m;
    m.day = doy - (153 * mp + 2) / 5 + 1;
    m.month = mp + (mp < 10 ? 3 : -9);
    m.year = yoe + era * 400 + (m.month <= 2);
    return m;
}

// Reads from least to most digits. Returns how many, or 0.
static int scan_field(const char*& p, const char* end, int least, int most, int* value)
{
    int n = 0;
    *value = 0;
    while (p < end && digit(*p) && n < most) {
        *value = *value * 10 + (*p++ - '0');
        n++;
    }
    return n < least || (p < end && digit(*p)) ? 0 : n;
}

bool scan_date(const char* s, size_t n, bool month_first, DateLook* look, Moment* m)
{
    if (n < 8 || n > 19 || !digit(s[0]))
        return false;
    const char *p = s, *end = s + n;
    int v[3], len[3];
    for (int i = 0; i < 3; i++) {
        if (i) {
            if (p >= end || (*p != '-' && *p != '/' && *p != '.') || (i == 2 && *p != look->sep))
                return false;
            look->sep = *p++;
        }
        len[i] = scan_field(p, end, 1, 4, &v[i]);
        if (!len[i])
            return false;
    }
    look->year_first = len[0] == 4;
    look->month_first = month_first;
    const int day = look->year_first ? 2 : month_first ? 1 : 0;
    const int month = look->year_first ? 1 : month_first ? 0 : 1;
    const int year = look->year_first ? 0 : 2;
    if (len[year] != 4 || len[day] > 2 || len[month] > 2)
        return false;
    m->year = v[year];
    m->month = v[month];
    m->day = v[day];
    look->day = len[day] == 1 ? 2 : m->day < 10 ? 1 : 0;
    look->month = len[month] == 1 ? 2 : m->month < 10 ? 1 : 0;
    static const uint8_t kDays[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (m->month < 1 || m->month > 12 || m->day < 1 || m->year < 1900 || (m->year == 1900 && m->month < 3))
        return false;
    const bool leap = m->month == 2 && m->year % 4 == 0 && (m->year % 100 || m->year % 400 == 0);
    if (m->day > kDays[m->month - 1] + leap)
        return false;
    m->hour = m->minute = m->second = 0;
    look->join = 0;
    look->seconds = false;
    if (p == end)
        return true;
    look->join = *p++;
    if ((look->join != ' ' && look->join != 'T') || scan_field(p, end, 2, 2, &m->hour) != 2 || p == end || *p++ != ':' || scan_field(p, end, 2, 2, &m->minute) != 2)
        return false;
    if (p < end) {
        look->seconds = true;
        if (*p++ != ':' || scan_field(p, end, 2, 2, &m->second) != 2 || p != end)
            return false;
    }
    return m->hour < 24 && m->minute < 60 && m->second < 60;
}

// ---- Columns ----

namespace {
struct Guess {
    bool dot = true, comma = true, points = true, logic = true;
    bool clear = false;     // the points can only be of thousands
    bool address = false;   // some text is like 192.168.100.101
    bool date[2] = {};      // with the day first, and with the month first
    bool any = false;       // some text was read
    bool fraction = false;  // some number has decimals
    bool sure = false;      // they cannot be thousands
    bool number = false, other = false; // for the alignment
    int least = 99, most = 0;           // decimals
    DateLook look[2];
};
}

static bool same_look(DateLook* a, const DateLook& b, bool first)
{
    if (first) {
        *a = b;
        return true;
    }
    if (a->year_first != b.year_first || a->sep != b.sep || a->join != b.join || a->seconds != b.seconds || (a->day && b.day && a->day != b.day) || (a->month && b.month && a->month != b.month))
        return false;
    a->day = a->day ? a->day : b.day;
    a->month = a->month ? a->month : b.month;
    return true;
}

static void look_at(Guess* g, const Cell& c)
{
    const char* s = c.data;
    const size_t n = c.size;
    if (g->dot || g->comma) {
        int decimals = 0, with_comma = 0;
        const bool dot = scan_number(s, n, '.', &decimals), comma = scan_number(s, n, ',', &with_comma);
        decimals = dot ? decimals : with_comma;
        g->dot &= dot;
        g->comma &= comma;
        if (dot || comma) {
            g->least = decimals < g->least ? decimals : g->least;
            g->most = decimals > g->most ? decimals : g->most;
            g->fraction |= decimals > 0;
            g->sure |= decimals ? !maybe_thousands(s, n, decimals) : n - (s[0] == '-') > 3;
        }
    }
    if (g->points) {
        int decimals = 0;
        bool clear = false;
        g->points = scan_points(s, n, &decimals, &clear);
        g->clear |= clear;
        g->address |= g->points && !clear && std::count(s, s + n, '.') > 1;
    }
    g->logic = g->logic && ((n == 4 && !memcmp(s, "TRUE", 4)) || (n == 5 && !memcmp(s, "FALSE", 5)));
    for (int k = 0; k < 2; k++) {
        DateLook look;
        Moment m;
        g->date[k] = g->date[k] && scan_date(s, n, k == 1, &look, &m) && same_look(&g->look[k], look, !g->any);
    }
    g->any = true;
}

std::vector<Column> plan_columns(const Sheet& sheet, unsigned find, std::vector<std::wstring>* notes)
{
    const size_t count = sheet.columns();
    std::vector<Guess> guess(count);
    for (Guess& g : guess) {
        g.dot = g.comma = g.points = g.logic = find & kFindNumbers;
        g.date[0] = (find & kFindDates) && (find & kDayFirst);
        g.date[1] = (find & kFindDates) && (find & kMonthFirst);
    }
    for (size_t r = sheet.header; r < sheet.rows(); r++) {
        const Cell* cells = sheet.row(r);
        const size_t n = sheet.row_size(r);
        for (size_t i = 0; i < n; i++) {
            const Cell& c = cells[i];
            Guess& g = guess[i];
            if (!c.size)
                continue;
            if (c.type == CellType::Number) {
                int decimals = 0;
                g.number = true;
                if (!scan_number(c.data, c.size, '.', &decimals))
                    decimals = -1; // the numbers of the column do not look the same
                g.least = decimals < g.least ? decimals : g.least;
                g.most = decimals > g.most ? decimals : g.most;
            } else if (c.type != CellType::Text) {
                g.other = true;
            } else if (g.dot || g.comma || g.points || g.logic || g.date[0] || g.date[1]) {
                look_at(&g, c);
            } else {
                g.any = true;
            }
        }
    }
    // One column that is clear says what a point is in all the table.
    const bool proof = std::any_of(guess.begin(), guess.end(), [](const Guess& g) { return g.any && g.points && g.clear && !g.comma; });
    std::vector<Column> out(count);
    bool thousands = false, taken = false, either = false;
    for (size_t i = 0; i < count; i++) {
        const Guess& g = guess[i];
        Column& c = out[i];
        if (g.any) {
            const bool doubt = (g.dot || g.comma) && g.fraction && !g.sure;
            if (doubt && !proof) {
                thousands = true;
            } else if (g.points && (doubt || (!g.dot && !g.comma && (g.clear || (proof && !g.address))))) {
                c.kind = ColumnKind::Points;
                taken |= !g.clear;
            } else if (g.dot) {
                c.kind = ColumnKind::Number;
            } else if (g.comma) {
                c.kind = ColumnKind::Comma;
            } else if (g.logic) {
                c.kind = ColumnKind::Bool;
            } else if (g.date[0] && g.date[1] && !g.look[0].year_first) {
                either = true;
            } else if (g.date[0] || g.date[1]) {
                c.kind = ColumnKind::Date;
                c.date = g.look[!g.date[0]];
            }
        }
        const bool numbers = c.kind == ColumnKind::Number || c.kind == ColumnKind::Comma;
        if (g.least == g.most && g.least > 0 && (numbers || !g.any))
            c.decimals = g.least;
        c.right = !g.other && (g.any ? numbers || c.kind == ColumnKind::Points : g.number);
    }
    if (thousands && notes)
        notes->push_back(L"Some numbers like 1.234 or 1,234 can be thousands or decimals, so they stay as text");
    if (taken && notes)
        notes->push_back(L"Numbers like 1.234 were read as thousands, because another column of the table shows that they are. Check them if the table also has decimals with a point");
    if (either && notes)
        notes->push_back(L"Some dates like 03/04/2026 can have the day or the month first, so they stay as text. Choose the order in the options to get real dates");
    return out;
}

bool guess_header(const Sheet& sheet)
{
    if (sheet.rows() < 2)
        return false;
    const size_t n = sheet.row_size(0);
    size_t filled = 0;
    for (size_t i = 0; i < n; i++) {
        const Cell& c = sheet.row(0)[i];
        if (!c.size)
            continue;
        if (c.type != CellType::Text || c.size > 250)
            return false;
        bool digits = false, letters = false;
        for (size_t k = 0; k < c.size; k++) {
            const char low = (char)(c.data[k] | 0x20);
            digits |= digit(c.data[k]);
            letters |= (low >= 'a' && low <= 'z') || (uint8_t)c.data[k] >= 0x80;
        }
        if (digits && !letters)
            return false;
        filled++;
    }
    return filled * 2 > sheet.columns();
}

size_t NameIndex::find(const char* name, size_t size)
{
    uint32_t h = 2166136261u ^ seed_;
    for (size_t i = 0; i < size; i++)
        h = (h ^ (uint8_t)name[i]) * 16777619u;
    size_t at = h & (slots_.size() - 1);
    for (; slots_[at].name; at = (at + 1) & (slots_.size() - 1)) {
        const std::string& n = names_[slots_[at].name - 1];
        if (slots_[at].hash == h && n.size() == size && !memcmp(n.data(), name, size))
            return slots_[at].name - 1;
    }
    names_.emplace_back(name, size);
    slots_[at] = {h, (uint32_t)names_.size()};
    if (names_.size() * 2 > slots_.size()) {
        std::vector<Slot> old(slots_.size() * 2);
        old.swap(slots_);
        for (const Slot& s : old) {
            for (at = s.hash & (slots_.size() - 1); slots_[at].name; at = (at + 1) & (slots_.size() - 1)) {}
            if (s.name)
                slots_[at] = s;
        }
    }
    return names_.size() - 1;
}

std::vector<std::string> column_names(const Sheet& sheet)
{
    NameIndex index;
    const size_t given = sheet.header ? sheet.row_size(0) : 0;
    std::vector<size_t> next(sheet.columns(), 2); // number for the next column with the same name
    for (size_t i = 0; i < next.size(); i++) {
        std::string wanted, name;
        if (i < given)
            wanted = sheet.row(0)[i].str();
        if (wanted.empty())
            add_format(wanted, "column_%zu", i + 1);
        const size_t first = index.find(wanted.data(), wanted.size());
        while (index.names().size() == i) { // it was there already
            name = wanted;
            add_format(name, "_%zu", next[first]++);
            index.find(name.data(), name.size());
        }
    }
    return index.names();
}

// ---- Text of numbers and names ----

void add_format(std::string& to, const char* format, ...)
{
    va_list args;
    va_start(args, format);
    for (const char* p = format; *p; p++) {
        if (*p != '%') {
            to += *p;
        } else if (*++p == 's') {
            to += va_arg(args, const char*);
        } else {
            char digits[24];
            char* d = digits + sizeof digits;
            size_t v = va_arg(args, size_t);
            do
                *--d = (char)('0' + v % 10);
            while (v /= 10);
            to.append(d, (size_t)(digits + sizeof digits - d));
            p++;
        }
    }
    va_end(args);
}

std::string number_text(double v)
{
    char b[40];
    if (!std::isfinite(v))
        return "";
    snprintf(b, sizeof b, "%.14e", v);
    // "-1.23450000000000e+03" to its digits and its exponent.
    std::string out(b[0] == '-' ? "-" : ""), digits;
    const char* p = b;
    for (; *p && *p != 'e'; p++)
        if (digit(*p))
            digits += *p;
    const int e = atoi(p + 1);
    while (digits.size() > 1 && digits.back() == '0')
        digits.pop_back();
    if (digits == "0")
        return "0";
    if (e > 20 || e < -15) {
        out += digits[0];
        if (digits.size() > 1)
            out += "." + digits.substr(1);
        snprintf(b, sizeof b, "E%+03d", e);
        return out + b;
    }
    if (e < 0)
        return out + "0." + std::string((size_t)(-e - 1), '0') + digits;
    if ((int)digits.size() <= e + 1)
        return out + digits + std::string((size_t)e + 1 - digits.size(), '0');
    return out + digits.substr(0, (size_t)e + 1) + "." + digits.substr((size_t)e + 1);
}

size_t fitting(const char* s, size_t n, size_t units)
{
    if (n <= units)
        return n;
    const char *p = s, *end = s + n;
    for (size_t used = 0; p < end;) {
        const char* before = p;
        used += next_utf8(p, end) >= 0x10000 ? 2 : 1;
        if (used > units)
            return (size_t)(before - s);
    }
    return n;
}

bool UniqueNames::take(const std::string& name)
{
    const std::string key = fold_(name);
    const size_t before = used_.names().size();
    return used_.find(key.data(), key.size()) == before;
}

std::string UniqueNames::add(const std::string& name)
{
    std::string out = name.substr(0, fitting(name.data(), name.size(), most_));
    if (take(out))
        return out;
    // " (2)" and what follows. Each start remembers its next number, so many equal names do not
    // try the same ones again.
    for (size_t digits = 1, first = 2, end = 10;; digits++, first = end, end *= 10) {
        const std::string start = name.substr(0, fitting(name.data(), name.size(), most_ - 3 - digits));
        std::string key = fold_(start);
        key += (char)('0' + digits);
        const size_t i = starts_.find(key.data(), key.size());
        if (i == next_.size())
            next_.push_back(first);
        while (next_[i] < end) {
            out = start;
            add_format(out, " (%zu)", next_[i]++);
            if (take(out))
                return out;
        }
    }
}

std::string one_line(const std::string& name)
{
    std::string out;
    for (const char *p = name.data(), *end = p + name.size(); p < end;) {
        const uint32_t c = next_utf8(p, end);
        append_utf8(out, c < 32 || (c >= 0x7F && c < 0xA0) || c == 0x2028 || c == 0x2029 ? ' ' : c);
    }
    return out;
}

void add_name(std::wstring* list, const std::string& name)
{
    static const wchar_t more[] = L", \x2026";
    if (list->size() > 200) {
        if (list->compare(list->size() - 3, 3, more))
            *list += more;
        return;
    }
    const size_t n = fitting(name.data(), name.size(), 40);
    *list += (list->empty() ? L"" : L", ") + widen(name.data(), n) + (n < name.size() ? L"\x2026" : L"");
}

int next_width(const char*& p, const char* end)
{
    if ((uint8_t)*p < 0x80) {
        p++;
        return 1;
    }
    const uint32_t c = next_utf8(p, end);
    if ((c >= 0x300 && c < 0x370) || (c >= 0x200B && c < 0x2010) || (c >= 0xFE00 && c < 0xFE10) || (c >= 0x1F3FB && c <= 0x1F3FF))
        return 0;
    const bool wide = (c >= 0x1100 && c < 0x1160) || (c >= 0x2E80 && c < 0xA4D0) || (c >= 0xAC00 && c < 0xD7A4) || (c >= 0xF900 && c < 0xFB00) || (c >= 0xFE30 && c < 0xFE70) ||
                      (c >= 0xFF00 && c < 0xFF61) || (c >= 0x1F300 && c < 0x1FB00) || (c >= 0x20000 && c < 0x3FFFE);
    return wide ? 2 : 1;
}
