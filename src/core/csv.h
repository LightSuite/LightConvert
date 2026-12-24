#pragma once

#include "deflate.h"
#include "table_types.h"

// Tables as text with separators (CSV, TSV).

// Adds one sheet. text is UTF-8 and the cells point into it. delimiter 0 finds it; tabs makes
// the tab win when there is any.
bool read_csv(Table& table, std::string text, char delimiter, bool tabs, const TableStep& step);

char find_delimiter(const char* data, size_t size, bool tabs);

// Quotes only where they are needed, and the same number of columns in every row. formulas
// tells if some text would run as a formula when a spreadsheet opens the file.
bool write_csv(const Sheet& sheet, char delimiter, const ByteSink& out, const TableStep& step, bool* formulas);
