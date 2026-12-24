#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

// What the header of a JPEG says, without decoding it.
struct JpegInfo {
    int width = 0;
    int height = 0;
    int components = 0;  // 1 gray, 3 color, 4 CMYK
    int bits = 0;
    int orientation = 1; // EXIF: 1 to 8
    double dpi_x = 0, dpi_y = 0; // 0 when it does not say
    bool adobe = false;  // CMYK values are inverted
    std::string icc;     // color profile
};

bool read_jpeg_info(const uint8_t* data, size_t size, JpegInfo* out);
