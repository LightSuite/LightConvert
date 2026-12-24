#pragma once

#include <cstddef>
#include <cstdint>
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
    std::string icc;     // color profile
};

bool read_jpeg_info(const uint8_t* data, size_t size, JpegInfo* out);

// Orientation and resolution of EXIF data, that other formats keep too. True when it also says
// something about the camera, the author or the place.
bool read_exif(const uint8_t* data, size_t size, JpegInfo* out);

// Where the picture ends, or 0 when its end is missing. Phones put videos after it.
size_t jpeg_end(const uint8_t* data, size_t size);

// The same picture, bit by bit, without camera, place, author, comments or anything after it.
std::string strip_jpeg(const uint8_t* data, size_t size);
