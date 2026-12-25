#pragma once

#include "doc_util.h"
#include "pdf_file.h"

// A PDF to a document. The file only says where each letter goes, so the paragraphs, headings,
// lists, columns and tables are found by looking at the page.

struct PdfRead {
    std::string password;
    std::wstring pages;    // as in Options
    bool pictures = true;  // the result can have them
    bool tables = false;   // only the tables are wanted
    std::function<void(double)> progress; // 0 to 1
};

// The data must stay until the end. False with a reason.
bool read_pdf(const char* data, size_t size, const PdfRead& what, const PdfHelp& help, DocInput& in, std::wstring* error);
