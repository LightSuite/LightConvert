#pragma once

#include <cstdint>
#include <string>
#include <vector>

// Writes PNG by pieces of rows, so several threads can work on the same picture. The encoder of
// Windows uses one, and most of the time of a conversion to PNG went there.
struct PngInfo {
    int width = 0, height = 0;
    enum Pixels : uint8_t { Gray, Indexed, Bgr, Bgra } pixels = Bgr; // 16 bits: red first
    int bits = 8;                  // of each channel. Indexed can have 1, 2, 4 or 8, Gray also 16
    std::vector<uint32_t> palette; // 0xAARRGGBB
    double dpi_x = 0, dpi_y = 0;
};

size_t png_stride(const PngInfo& info); // bytes of a row, without padding

// Everything before the pixels.
std::string png_start(const PngInfo& info);

struct PngPiece {
    std::string chunk;
    uint32_t adler = 1;
    uint64_t raw = 0;
};

// Some rows. above is the row before the first one, or nullptr at the top.
PngPiece png_piece(const PngInfo& info, const uint8_t* rows, const uint8_t* above, int count);

// Joins the checksum of the next piece. Start with 1.
uint32_t png_join(uint32_t adler, const PngPiece& next);
std::string png_end(uint32_t adler);
