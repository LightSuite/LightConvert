#pragma once

#include "deflate.h"
#include "table_types.h"

// Tables for people to read. columns has the plan of each sheet, for the alignment. Several
// sheets go one after the other with their names.

using TablePlans = std::vector<std::vector<Column>>;

bool write_table_html(const Table& table, const TablePlans& columns, const std::string& title, const ByteSink& out, const TableStep& step);
bool write_table_markdown(const Table& table, const TablePlans& columns, const ByteSink& out, const TableStep& step);
// Columns aligned with spaces. joined tells if the lines of some cell became one.
bool write_table_text(const Table& table, const TablePlans& columns, const ByteSink& out, const TableStep& step, bool* joined);
