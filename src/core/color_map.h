#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

// From the colors of HDR and of wide screens to the ones that every screen and program knows
// (sRGB). The colors are named with the numbers of the standard: primaries 1 are the usual ones,
// 9 those of HDR video and 12 those of phones; transfer 16 is PQ and 18 is HLG.

class ColorMap {
public:
    ColorMap(int primaries, int transfer);
    static bool needed(int primaries, int transfer) { return primaries == 9 || primaries == 11 || primaries == 12 || transfer == 16 || transfer == 18; }

    // Red, green and blue from 0 to 1.
    void map(float* rgb) const;

private:
    friend struct ColorSteps;
    static const int kIn = 4096;
    std::vector<float> light_, glow_, tone_, code_; // the last three by the bits of the number
    float to_[9];
    const bool hlg_, hdr_;
};

// The same for frames of video: P010 to NV12 with the colors of BT.709.
class FrameMap {
public:
    FrameMap(int primaries, int transfer, int matrix, bool full);
    // Strides in bytes. width and height are even, or there is one more to read.
    void frame(const uint8_t* y, const uint8_t* uv, int stride, int width, int height, uint8_t* to_y, uint8_t* to_uv, int to_stride) const;

private:
    const ColorMap colors_;
    float in_[16], out_[16];
    std::vector<int16_t> gray_; // the light of what has no color
};

// How much red and blue there is in the brightness.
void yuv_weights(int matrix, double* red, double* blue);
