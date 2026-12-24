#pragma once

#include "job.h"
#include "table.h"

// Writes the table in the format of the job (XLSX, CSV, TSV, JSON, NDJSON, HTML, MD, TXT) and
// fills the result. Several sheets in a format with only one give several files. PDF and DOCX
// go through save_document. Used by every engine that ends in a table.
void save_table(const Job& job, Table& table, Result* result);
