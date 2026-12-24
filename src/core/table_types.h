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
enum : unsigned { kFindNumbers = 1, kFindDates = 2 };

// A column has a type only if all its cells are of that type and can be written back exactly
// as they were. Any doubt leaves it as text.
std::vector<Column> plan_columns(const Sheet& sheet, unsigned find, bool month_first, std::vector<std::wstring>* notes);

// True when the first row looks like the names of the columns.
bool guess_header(const Sheet& sheet);

// True when the cells that only fill are too many for the ones that have something, so a small
// file cannot take all the memory.
inline bool too_sparse(size_t empty, size_t filled) { return empty > 10000000 && empty / 20 > filled; }

// Gives a number to each different name, from 0.
class NameIndex {
public:
    size_t find(const char* name, size_t size); // adds it if it is new
    const std::vector<std::string>& names() const { return names_; }

private:
    struct Slot { uint32_t hash = 0, name = 0; };
    std::vector<Slot> slots_{64};
    std::vector<std::string> names_;
};

// Names of the columns, never empty and never repeated.
std::vector<std::string> column_names(const Sheet& sheet);

// "-12.50", with sep as decimal separator, without zeros at the left and with no more than 15
// digits. decimals gets how many there are.
bool scan_number(const char* s, size_t n, char sep, int* decimals);

// Years from 1900-03-01, where the dates of Excel start to be right, to 9999.
bool scan_date(const char* s, size_t n, bool month_first, DateLook* look, Moment* m);

int days_from_1970(int year, int month, int day);
Moment date_from_1970(int days);

// Adds text with %s and %zu, and nothing else. Joining strings with + takes much more code.
void add_format(std::string& to, const char* format, ...) __attribute__((format(gnu_printf, 2, 3)));

// A double with 15 digits, as Excel shows it: "0.1", "1234567890123450000", "1E+30".
std::string number_text(double v);

// True for names that Excel or Windows take as the same one ("Año" and "AÑO").
using SameName = bool (*)(const std::string& a, const std::string& b);

// Makes a name that is not in used, with no more than most UTF-16 units, and adds it.
std::string unique_name(const std::string& name, size_t most, std::vector<std::string>* used, SameName same);

// Moves p over the next code point and tells the columns that it takes in a fixed font: 0, 1 or 2.
int next_width(const char*& p, const char* end);
