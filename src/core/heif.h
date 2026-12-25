#pragma once

#include <string>
#include <vector>

#include "pcm.h"

// The box around the photos of HEIC: where their pieces are, how they go together, and what is
// known about their colors and the camera. The pieces themselves are HEVC.

struct HeifPart {
    uint64_t at = 0, size = 0;
};

struct HeifPhoto {
    int photos = 0;             // in the file; this is the main one
    int width = 0, height = 0;  // of all the tiles together, before cutting and turning
    int left = 0, top = 0, show_width = 0, show_height = 0; // what is seen of it, before turning
    int turn = 1;               // as EXIF says it: 1 to 8
    int columns = 1, rows = 1;
    struct Tile {
        std::vector<HeifPart> parts; // that go one after the other
        int headers = 0;             // which of them
    };
    std::vector<Tile> tiles;
    std::vector<std::vector<uint8_t>> headers;
    bool transparent = false; // there is a picture with its transparency
    // Colors with the numbers of the standard, when the file says them. 2 is not known.
    bool colors = false, full = true;
    int primaries = 2, transfer = 2, matrix = 2;
    std::string icc;
    std::vector<HeifPart> exif;
};

// False when it is damaged or its photo is not HEVC.
bool read_heif(const ReadAt& read, uint64_t size, HeifPhoto* out);
