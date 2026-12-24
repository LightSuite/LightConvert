#pragma once

#include <string>

#include "pcm.h"

// The edit lists of MP4 and MOV files, which say when each track starts. Media Foundation does
// not read or write them, and without them sound and picture do not match.

// Seconds at the start of each track that are not shown and Windows shows. Less than 0 is a
// wait before it.
struct Mp4Edits {
    double video = 0, audio = 0;
    bool parts = false; // some track has more pieces, that nobody applies
};

Mp4Edits read_mp4_edits(const ReadAt& read, uint64_t size);

// Puts edit lists in a "moov" box, header included. The delay that B frames give to the first
// picture is added to video. False if it is not as expected, and then it does not change.
bool add_mp4_edits(std::string* moov, const Mp4Edits& edits);

// Where the "moov" box is. False when there is none or its size is absurd.
bool find_moov(const ReadAt& read, uint64_t size, uint64_t* at, uint64_t* bytes);
