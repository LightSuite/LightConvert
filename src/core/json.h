#pragma once

#include "deflate.h"
#include "table_types.h"

// Reads JSON as sheets. The cells point into the text.
//
//   [{...}, {...}]     a row for each object; the columns are its names, in order of appearance.
//                      The objects inside give columns like "address.city", and the lists inside
//                      stay as JSON text in one cell
//   [[...], [...]]     a row for each list
//   {"a": [{...}]}     a sheet for each list of objects
//   {...}              one row
//
// lines is for NDJSON: a value after another, with nothing between them but spaces.
// False with a reason that has the line of the error.
bool read_json(Table& table, std::string text, bool lines, const TableStep& step, std::wstring* error);

// From JSON to NDJSON or back. Each value stays as it was, without the spaces.
bool rewrite_json(std::string text, bool lines, bool to_lines, const ByteSink& out, const TableStep& step, std::wstring* error);

// Rows as objects, or as lists when the sheet has no header. Several sheets give an object with
// a list for each one, except with lines. columns has the plan of each sheet.
bool write_json(const Table& table, const std::vector<std::vector<Column>>& columns, bool lines, const ByteSink& out, const TableStep& step);
