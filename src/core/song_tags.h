#pragma once

#include <string>

#include "pcm.h"

// What a song says about itself, in UTF-8.
struct Tags {
    std::string title, artist, album, album_artist, genre, year, track, comment;
    std::string cover; // a JPEG or PNG file
    bool empty() const { return title.empty() && artist.empty() && album.empty() && album_artist.empty() && genre.empty() && year.empty() && track.empty() && comment.empty() && cover.empty(); }
};

// data starts after "OpusTags" or "\3vorbis".
bool parse_vorbis_comment(const uint8_t* data, size_t size, Tags* out);

// The whole ID3v2 block, from "ID3".
bool parse_id3(const uint8_t* data, size_t size, Tags* out);

// Titles inside WAV and AIFF files: LIST INFO, NAME, AUTH and ID3.
void read_chunk_tags(const ReadAt& read, uint64_t size, bool aiff, Tags* out);

// The picture inside data that may have something before it. Empty if it is not JPEG or PNG.
std::string picture_only(const std::string& data);

// The start of a WAV or FLAC file that Windows cannot write.
std::string wav_info(const Tags& t);                 // a LIST chunk; empty without titles
std::string flac_picture(const std::string& cover);  // a metadata block that is not the last
