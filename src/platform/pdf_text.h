#pragma once

#include "doc_util.h"
#include "job.h"

// Reads the text, the tables and the pictures of a PDF. False with a reason.
bool read_pdf_document(const Job& job, DocInput& in, std::wstring* error);

// For the tests: what the reader asks to Windows.
struct PdfHelp;
const PdfHelp& windows_pdf_help();
