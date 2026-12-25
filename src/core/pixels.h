#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

// Work on the planes of a video frame. NV12 is a plane of brightness and one of color with two
// numbers together and half the width and height.

// Bicubic, with a wider filter when the picture gets smaller so no detail flickers.
// It keeps its tables: use the same object for every frame.
class PlaneScaler {
public:
    void scale(const uint8_t* src, int stride, int width, int height, int channels, uint8_t* to, int to_stride, int to_width, int to_height);

private:
    struct Axis {
        int from = 0, to = 0, taps = 0;
        std::vector<int> start;       // for each output pixel
        std::vector<int16_t> weights; // taps numbers for each one; they add up to 1 << 14
        void prepare(int from_size, int to_size);
    };
    Axis x_, y_;
    std::vector<int16_t> rows_;
    std::vector<int32_t> sums_;
    std::vector<uint8_t> split_;
    std::vector<int16_t> halves_;
};

// Turns a plane clockwise by 0, 90, 180 or 270 degrees. width and height are those of the source.
void rotate_plane(const uint8_t* src, int stride, int width, int height, int channels, uint8_t* to, int to_stride, int degrees);

struct YuvColor {
    bool bt709 = true;
    bool full = false; // 0 to 255 instead of 16 to 235
};

// Brightness and color planes of the same size to 32 bits, blue first.
void yuv_to_bgra(const uint8_t* y, int y_stride, const uint8_t* uv, int uv_stride, int width, int height, YuvColor color, uint8_t* to, int to_stride);

// Rows of a photo in NV12 or P010 to 24 bits, blue first, or to 48, red first. The color, that
// has half the size, is smooth between its points.
class PhotoRows {
public:
    PhotoRows(int matrix, bool full, bool deep);
    // The color of the half row that is closest, and of the other one around.
    void row(const uint8_t* y, const uint8_t* near_uv, const uint8_t* far_uv, int width, uint8_t* to);

private:
    template <class T> void any(const T* y, const T* near_uv, const T* far_uv, int width, T* to);
    const bool deep_;
    int64_t light_, red_, blue_, green_u_, green_v_;
    int base_;
    std::vector<int> mixed_;
};

// Opaque pixels to NV12 with the usual range. width and height are even.
void bgra_to_nv12(const uint8_t* src, int stride, int width, int height, bool bt709, uint8_t* y, uint8_t* uv, int to_stride);

// Full range to the usual one, in place.
void limit_range(uint8_t* y, uint8_t* uv, int stride, int width, int height);

// From the colors of BT.709 to those of BT.601, or the other way, in place.
void change_matrix(uint8_t* y, uint8_t* uv, int stride, int width, int height, bool to_bt709);
