#pragma once

#include "table_types.h"
#include "zip.h"

// Excel workbooks (XLSX).

// Reads every visible sheet with something in it. Dates are ISO and numbers have up to 15
// digits. With as_shown, for formats that are only text, the cells written by write_xlsx get
// back the look they had (31/12/2026, 1,50), and numbers get the zeros of their format (1.50).
// False with a reason.
bool read_xlsx(Table& table, const ZipReader& zip, bool as_shown, const TableStep& step, std::wstring* error);

// Text cells are read with the plan of their column; the rest have their own type. Text is
// never a formula. notes gets what does not fit in Excel. A file with two sheets of the same name
// does not open, so same must know at least what Excel does.
bool write_xlsx(const Table& table, const std::vector<std::vector<Column>>& columns, const ByteSink& out, const ZipWriter::Patch& patch, SameName same, const TableStep& step, std::vector<std::wstring>* notes);

// What the format of a number shows.
enum class Shows : uint8_t { Number, Date, Time, DateTime, Elapsed };
Shows format_shows(const std::string& format);
