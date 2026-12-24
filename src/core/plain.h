#pragma once

#include "doc_util.h"

// Text files: paragraphs between empty lines, and the lines as they are.

void read_plain(const std::string& text, DocInput& in);
std::string write_plain(const Doc& doc, const Stop& stop = nullptr);
