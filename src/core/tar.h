#pragma once

#include <functional>
#include <string>

#include "deflate.h"

// Tar files (ustar, GNU long names and pax), as a stream in both directions.

struct ArchiveEntry {
    enum Kind : uint8_t { File, Folder, Link, Other };

    std::string name;    // UTF-8, as it is in the file: check it before using it as a path
    uint64_t size = 0;
    uint64_t packed = 0; // 0 when it is not known
    int64_t time = 0;    // seconds since 1970, UTC
    uint32_t nanos = 0;
    uint32_t mode = 0644;
    uint32_t uid = 0, gid = 0;
    std::string user, group;
    Kind kind = File;
};

// True for the first 512 bytes of a tar file.
bool is_tar_header(const uint8_t* block);

class TarReader {
public:
    // Each function returns false to stop. data comes only after a File.
    std::function<bool(ArchiveEntry&)> on_entry;
    ByteSink on_data;
    std::function<bool()> on_end;

    // False when it stopped or the file is damaged.
    bool feed(const uint8_t* data, size_t size);
    bool damaged() const { return damaged_; }
    bool ended() const { return zeros_ > 0; } // the end mark was there
    bool between() const { return !left_ && !pad_ && !used_ && !extended_ && !map_; } // nothing is cut

    bool lost_attributes = false;
    bool extra = false; // there was something after the end mark

private:
    bool header();
    bool finish_part();
    bool bad();
    bool read_pax();

    uint8_t block_[512];
    size_t used_ = 0;
    uint64_t left_ = 0;
    size_t pad_ = 0;
    int zeros_ = 0;
    bool damaged_ = false;
    bool map_ = false;      // the next block has more holes of a sparse file
    uint64_t after_map_ = 0;

    enum class Part : uint8_t { None, Data, Skip, LongName, Pax } part_ = Part::None;
    std::string meta_;

    // What the extra headers say about the next entry.
    bool extended_ = false;
    std::string name_;
    bool has_name_ = false, has_size_ = false, has_time_ = false, has_owner_ = false, sparse_ = false;
    uint64_t size_ = 0;
    int64_t time_ = 0;
    uint32_t nanos_ = 0;
};

class TarWriter {
public:
    explicit TarWriter(ByteSink out) : out_(std::move(out)) {}
    bool begin(const ArchiveEntry& e); // the name of a folder has no slash at the end
    bool write(const void* data, size_t size);
    bool end(); // false if the data is not as long as the entry says
    bool finish();

private:
    bool put(const void* data, size_t size);
    ByteSink out_;
    uint64_t at_ = 0, left_ = 0;
};
