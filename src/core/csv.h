#pragma once

#include "deflate.h"
#include "table_types.h"

// Tables as text with separators (CSV, TSV).

// Adds one sheet. text is UTF-8 and the cells point into it. delimiter 0 finds it; tabs makes
// the tab win when there is any.
bool read_csv(Table& table, std::string text, char delimiter, bool tabs, const TableStep& step, std::wstring* error);

char find_delimiter(const char* data, size_t size, bool tabs);

// Quotes only the cells that need it, or that have a character that find_delimiter could take for
// the delimiter. All the rows have the same number of columns. formulas tells if some text would
// run as a formula when a spreadsheet opens the file.
bool write_csv(const Sheet& sheet, char delimiter, const ByteSink& out, const TableStep& step, bool* formulas);
