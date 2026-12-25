#pragma once

#include <functional>
#include <string>
#include <vector>

#include "table.h"

// What the columns of a table hold, and how to go from text to values and back without losing
// how the text looked.

// Called from time to time with what is done, from 0 to 1. Returns false to stop.
using TableStep = std::function<bool(double)>;

struct Moment {
    int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
};

// How a date is written.
struct DateLook {
    bool year_first = false;
    bool month_first = false; // 12/31/2026
    char sep = '-';
    char join = 0;          // between date and time: ' ' or 'T'; 0 without time
    bool seconds = false;
    char day = 0, month = 0; // 1 "05", 2 "5", 0 when it is not known ("15")
};

enum class ColumnKind : uint8_t {
    Text,   // the cells are what their own type says
    Number,
    Comma,  // numbers with decimal comma
    Points, // and with a point between the thousands: 1.234.567,89
    Bool,   // TRUE and FALSE
    Date
};

struct Column {
    ColumnKind kind = ColumnKind::Text; // how to read its text cells
    int decimals = -1;                  // when all its numbers have the same
    bool right = false;                 // all are numbers, so they go to the right
    DateLook date;
};

// What plan_columns looks for in the cells with text.
// For dates like 03/04/2026 it needs the orders that they can have. With both, some date must be
// over 12 to tell which one it is.
enum : unsigned { kFindNumbers = 1, kFindDates = 2, kDayFirst = 4, kMonthFirst = 8 };

// A column has a type only if all its cells are of that type and can be written back exactly
// as they were. Any doubt leaves it as text, except 1.234 when another column shows that the point
// is of thousands.
std::vector<Column> plan_columns(const Sheet& sheet, unsigned find, std::vector<std::wstring>* notes);

// True when the first row looks like the names of the columns.
bool guess_header(const Sheet& sheet);

// True when the cells that only fill are too many for the ones that have something, so a small
// file cannot take all the memory.
inline bool too_sparse(size_t empty, size_t filled) { return empty > 10000000 && empty / 20 > filled; }

const wchar_t* const kDamagedText = L"Some characters are damaged in the file, and they were replaced with \xFFFD";

// Limits of a table in memory. A cell takes 16 bytes, and it can come from one byte of a file.
const size_t kMostCells = 200000000, kMostTableColumns = 1000000, kMostSheets = 10000;

// What a table takes in memory, for all its sheets together.
struct TableSize {
    size_t filled = 0;     // cells
    size_t empty = 0;      // cells that only fill
    size_t empty_rows = 0; // some programs leave something in the last row of a sheet

    bool sparse() const { return too_sparse(empty + empty_rows / 4, filled); }
    bool too_big() const { return filled + empty + empty_rows / 2 > kMostCells; }
};

// Gives a number to each different name, from 0.
class NameIndex {
public:
    size_t find(const char* name, size_t size); // adds it if it is new
    const std::vector<std::string>& names() const { return names_; }

private:
    struct Slot { uint32_t hash = 0, name = 0; };
    std::vector<Slot> slots_{64};
    std::vector<std::string> names_;
    uint32_t seed_ = (uint32_t)__builtin_ia32_rdtsc(); // so a file cannot be made to collide
};

// Names of the columns, never empty and never repeated.
std::vector<std::string> column_names(const Sheet& sheet);

// "-12.50", with sep as decimal separator, without zeros at the left and with no more than 15
// digits. decimals gets how many there are.
bool scan_number(const char* s, size_t n, char sep, int* decimals);

// "-1.234.567,89", with a point in each place where it goes and the same limits. clear becomes true
// when the points cannot be anything else.
bool scan_points(const char* s, size_t n, int* decimals, bool* clear);

// Adds the text of a cell of a column of numbers as 1234567.89.
void append_number(std::string& to, const Cell& c, ColumnKind kind);

// Years from 1900-03-01, where the dates of Excel start to be right, to 9999.
bool scan_date(const char* s, size_t n, bool month_first, DateLook* look, Moment* m);

int days_from_1970(int year, int month, int day);
Moment date_from_1970(int days);

// Adds text with %s and %zu, and nothing else. Joining strings with + takes much more code.
void add_format(std::string& to, const char* format, ...) __attribute__((format(gnu_printf, 2, 3)));

// A double with 15 digits, as Excel shows it: "0.1", "1234567890123450000", "1E+30".
std::string number_text(double v);

// Bytes of the longest start with no more than units UTF-16 units, as Excel and Windows count.
size_t fitting(const char* s, size_t n, size_t units);

// Gives the same text for the names that Excel or Windows take as the same one ("Año" and "AÑO").
using FoldName = std::string (*)(const std::string&);

// Makes different names, with a number at the end of the repeated ones.
class UniqueNames {
public:
    UniqueNames(size_t most, FoldName fold) : most_(most), fold_(fold) {} // most in UTF-16 units
    std::string add(const std::string& name);

private:
    bool take(const std::string& name);
    size_t most_;
    FoldName fold_;
    NameIndex used_, starts_;
    std::vector<size_t> next_; // number to try for each start
};

// A name of the file, in one line and without control characters.
std::string one_line(const std::string& name);

// Adds a name of the file to the list of a note: only the first ones, and only how they start.
void add_name(std::wstring* list, const std::string& name);

// Moves p over the next code point and tells the columns that it takes in a fixed font: 0, 1 or 2.
int next_width(const char*& p, const char* end);
