#pragma once

#include <memory>

#include "deflate.h"

// Animated GIF that repeats forever. Each frame only draws the pixels that changed, with the
// palette of the last one while it is still good.
class GifWriter {
public:
    GifWriter(ByteSink sink, int width, int height); // up to 65535
    ~GifWriter();

    // 32 bits, blue first; the fourth byte is not used. time is in hundredths of a second.
    bool add(const uint8_t* pixels, int stride, int64_t time);
    bool finish(int64_t end);

private:
    struct State;
    std::unique_ptr<State> s_;
};
