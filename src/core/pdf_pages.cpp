#include "pdf_pages.h"

#include <algorithm>

bool parse_pages(const std::wstring& text, int count, std::vector<int>* pages, std::wstring* error)
{
    std::vector<bool> chosen((size_t)count);
    size_t at = 0;
    const auto spaces = [&] {
        while (at < text.size() && text[at] == ' ')
            at++;
    };
    const auto number = [&](int otherwise) {
        spaces();
        int n = -1;
        for (; at < text.size() && text[at] >= '0' && text[at] <= '9'; at++)
            n = (n < 0 ? 0 : n > 1000000 ? 1000000 : n) * 10 + (text[at] - '0');
        spaces();
        return n < 0 ? otherwise : n;
    };
    spaces();
    bool any = false;
    while (at < text.size()) {
        const size_t start = at;
        const int from = number(-1);
        int to = from;
        if (from >= 0 && at < text.size() && text[at] == '-') {
            at++;
            to = number(count);
        }
        if (from < 0 || to < from || (at < text.size() && text[at] != ',')) {
            *error = L"The pages \"" + text + L"\" are not valid. Write them like 1-3,5";
            return false;
        }
        if (from < 1 || to > count) {
            // As the user wrote it: the number can have more digits than fit here.
            std::wstring page = text.substr(start, at - start);
            if (to != from && from >= 1 && from <= count)
                page.erase(0, page.find(L'-') + 1);
            page = page.substr(0, page.find(L'-'));
            page.erase(std::remove(page.begin(), page.end(), L' '), page.end());
            *error = L"Page " + page + L" does not exist. The PDF has " + std::to_wstring(count) + (count == 1 ? L" page" : L" pages");
            return false;
        }
        for (int i = from; i <= to; i++)
            chosen[(size_t)i - 1] = true;
        any = true;
        at++;
    }
    pages->clear();
    for (int i = 0; i < count; i++)
        if (chosen[(size_t)i] || !any)
            pages->push_back(i);
    return true;
}
