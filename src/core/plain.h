#pragma once

#include "doc_util.h"

// Text files: paragraphs between empty lines, and the lines as they are.

void read_plain(const std::string& text, DocInput& in);
// Returns what the sink has not received yet.
std::string write_plain(const Doc& doc, const Stop& stop = nullptr, std::vector<std::wstring>* notes = nullptr, const TextSink& sink = nullptr);
