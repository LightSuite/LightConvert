#pragma once

#include <string>
#include <vector>

// "1-3,5" to the numbers of the pages from 0, in order and each one once. Empty is every
// page, and "4-" goes up to the last one. False with a reason for the user.
bool parse_pages(const std::wstring& text, int count, std::vector<int>* pages, std::wstring* error);
