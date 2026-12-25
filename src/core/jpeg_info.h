#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

// What the header of a JPEG says, without decoding it.
struct JpegInfo {
    int width = 0;
    int height = 0;
    int components = 0;  // 1 gray, 3 color, 4 CMYK
    int bits = 0;        // 0 for the lossless and arithmetic kinds, that PDF readers do not show
    int orientation = 1; // EXIF: 1 to 8
    double dpi_x = 0, dpi_y = 0; // 0 when it does not say
    bool adobe = false;  // CMYK values are inverted
    bool camera = false; // EXIF data about the camera, the author or the place
    std::string icc;     // color profile
};

bool read_jpeg_info(const uint8_t* data, size_t size, JpegInfo* out);

// Orientation and resolution of EXIF data, that other formats keep too. True when it also says
// something about the camera, the author or the place.
bool read_exif(const uint8_t* data, size_t size, JpegInfo* out);

// Where the picture ends, or 0 when its end is missing. Phones put videos after it.
size_t jpeg_end(const uint8_t* data, size_t size);

// The same picture, bit by bit, without camera, place, author, comments, thumbnails or anything
// after it. whole is false when its end is missing.
std::string strip_jpeg(const uint8_t* data, size_t size, bool* whole = nullptr);

// True when the pixels end too early or make no sense, which decoders do not tell. It only skips
// over their codes. False also when stopped, and for progressive files, that it does not read.
bool jpeg_damaged(const uint8_t* data, size_t size, const std::function<bool()>& stop = nullptr);
