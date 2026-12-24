#pragma once

#include "pcm.h"

// What a sound or video file says that Media Foundation does not tell.
struct MediaFacts {
    double start = 0;  // seconds where the times of an MKV begin; players count from there
    double aspect = 1; // width of each pixel of an MKV, with a height of 1
    bool cut = false;  // the file is shorter than what it says
};

MediaFacts read_media_facts(const ReadAt& read, uint64_t size);
