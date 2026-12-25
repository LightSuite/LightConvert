#pragma once

#include "doc_util.h"

// Markdown: CommonMark with the tables, task lists, strikethrough and links of GitHub.

void read_markdown(const std::string& text, DocInput& in);
// Returns what the sink has not received yet.
std::string write_markdown(const Doc& doc, const Stop& stop = nullptr, std::vector<std::wstring>* notes = nullptr, const TextSink& sink = nullptr);
