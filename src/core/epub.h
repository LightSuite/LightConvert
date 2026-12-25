#pragma once

#include "doc_util.h"

// Electronic books: a ZIP file with web pages, and a list that gives their order.

struct EpubRead {
    std::function<std::string(const uint8_t* data, size_t size)> decode; // a web page to UTF-8
    bool breaks = false; // each file of the book starts in a new page
    std::function<void(double)> progress; // 0 to 1
};

// data must be alive while it reads. False with a reason.
bool read_epub(const void* data, size_t size, const EpubRead& what, DocInput& in, std::wstring* error);
