#pragma once

#include <cstdint>
#include <string>
#include <vector>

// The container of 7z files: names, sizes and dates. What is inside is compressed and
// decompressed by someone else. The reader does not trust anything it reads.

const size_t kMostEntries = 1000000; // of any archive
const size_t kSevenStart = 32; // every position counts from here

struct SevenStart { uint64_t at = 0, size = 0; uint32_t crc = 0; }; // where the header is
bool read_7z_start(const uint8_t* start, SevenStart* out);
std::string make_7z_start(uint64_t header_at, const std::string& header);

struct SevenData {
    uint64_t size = 0;
    uint32_t crc = 0;
    bool has_crc = false; // the writer always has it
};
struct SevenFile : SevenData {
    bool folder = false;
    bool special = false; // a link or the like, only for the reader
    bool no_kind = false; // empty and of no kind of Unix: other programs write hard links like this
    std::string name;
    uint64_t time = 0;    // FILETIME, only for the writer
    uint32_t attributes = 0;
};

struct SevenHeader {
    bool compressed = false; // it is not the header yet: decompress it with single_7z_header()
    bool encrypted = false;
    uint64_t packed_at = 0, packed = 0, unpacked = 0;
    std::vector<SevenFile> files; // when it is compressed, only one: the header itself, with the name "x"
    bool plain_names = true;      // only ASCII without "\\", and none is empty

    bool too_many = false;        // files, or streams of data

    size_t cut[4] = {};             // positions in the header: what is replaced below
};
bool read_7z_header(const std::string& header, SevenHeader* out);

// A header for the same data as only one file named "x", with the data at the start.
std::string single_7z_header(const std::string& header, const SevenHeader& h);

// The same header with the number of each entry instead of its name.
std::string number_7z_names(const std::string& header, const SevenHeader& h);

// Everything is only one LZMA2 stream.
struct SevenPacked { uint64_t at = 0, packed = 0, unpacked = 0; uint8_t dictionary = 0; uint32_t crc = 0; };
std::string make_7z_header(const std::vector<SevenFile>& files, const SevenPacked& data);
std::string make_7z_packed_header(const SevenPacked& header); // for a header that is compressed too
