#pragma once

#include "job.h"

// Bits for each second that a video needs to look good.
double video_bitrate(int width, int height, double fps, int quality, bool wmv);

// The most that the result can weigh, in bytes. 0 has no limit.
double size_limit(const Options& o);

// A video that has to fit in a size.
struct SizeAsk {
    double bytes = 0, seconds = 0;
    int width = 0, height = 0; // as the user sees it
    double fps = 0;
    double bitrate = 0;        // what this video needs with its size to look as it does now; 0 when it is not known
    int channels = 0;          // of its sound; 0 when it has none
    int below = 0;             // the height was too much for those bits: only less than this one
};

struct SizePlan {
    int height = 0;            // the size and the speed that look best with those bits
    double fps = 0;
    double video = 0;          // bits for each second
    int kbps = 0, channels = 0; // of the sound
    double least = 0;          // when nothing fits: the bytes that it would need
};

// What the options ask for is kept. False when nothing that can be watched fits.
bool plan_size(const SizeAsk& ask, const Options& o, SizePlan* p);
