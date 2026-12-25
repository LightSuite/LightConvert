#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "zip.h"

// The container of RAR files, of version 5 and of the ones before: names, sizes and dates. What is
// inside is decompressed by someone else. The reader does not trust anything it reads.

struct RarFile {
    std::string name;       // UTF-8 with "/"
    uint64_t size = 0;
    uint64_t packed = 0;
    uint64_t at = 0;        // where its data is
    uint32_t crc = 0;
    bool has_crc = false;
    bool folder = false;
    bool link = false;      // it only says where to look
    bool copy = false;      // the same as another file of the archive. Its data is the one of that
                            // file, or it is also a link when that cannot be done
    std::string target;     // the name of that file
    int64_t time = 0;       // seconds since 1970, UTC. In the old version, 0
    uint32_t nanos = 0;
    ZipTime dos;            // only in the old version
    uint32_t mode = 0644;
    uint64_t method = 0;    // how it is compressed, as the file says it
    std::string hash;       // other kind of checksum, as it is in the file
};

struct RarList {
    std::vector<RarFile> files;
    bool old = false;       // before version 5
    bool solid = false;
    bool plain = true;      // names of only ASCII, and no links
    bool end = false;       // it has its end mark
    bool extra = false;     // and something after it

    // Why it could not be read. None of them is a damaged file.
    bool encrypted = false;
    bool part = false;      // of an archive in many files
    bool too_many = false;
    bool unknown = false;   // something that nobody reads
};
bool read_rar_list(const ReadAt& read, uint64_t size, RarList* out);

// The same archive with only the files that have data, and with a number for name. Each header
// goes before the data of its file.
std::string rar_start(const RarList& list);
std::string rar_file(const RarList& list, const RarFile& file, size_t number);
std::string rar_end(const RarList& list);
