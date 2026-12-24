#pragma once

#include <atomic>
#include <memory>

#include "image.h"

// What the window shows of a file: a picture, or the first lines of its text.
struct Preview {
    Bitmap image;
    bool checkers = false; // it has transparent parts
    std::wstring text;
    int full_width = 0, full_height = 0; // size of an image file
};

// Runs in a thread of its own. temp is a folder for its files. Without a preview the result
// has neither image nor text.
std::shared_ptr<Preview> make_preview(const std::wstring& path, Fmt format, int width, int height, const std::wstring& temp, const std::atomic<bool>* cancel = nullptr);
