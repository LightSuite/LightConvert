#pragma once

#include <string>
#include <vector>

#include "deflate.h"

// ZIP files, for archives, XLSX and DOCX. The reader does not trust anything it reads.

struct ZipTime { // local time, as ZIP stores it
    uint16_t date = 0x5A21; // 2025-01-01
    uint16_t time = 0;
};

struct ZipEntry {
    std::string name;       // UTF-8, with "/"; as it is in the file, so check it before using it as a path
    uint64_t size = 0;
    uint64_t packed = 0;
    uint64_t offset = 0;    // of its local header
    uint32_t crc = 0;
    uint16_t method = 0;    // 0 stored, 8 deflate
    ZipTime time;
    bool folder = false;
    bool link = false;      // symbolic link
    bool encrypted = false;
};

// Reads size bytes at a position. False when they are not there.
using ReadAt = std::function<bool(uint64_t at, void* to, size_t size)>;

enum class ZipStatus { Ok, Damaged, TooBig, Encrypted, Unsupported, Stopped };
const wchar_t* zip_error(ZipStatus s);

class ZipReader {
public:
    ZipStatus open(ReadAt read, uint64_t size);
    ZipStatus open(const void* data, size_t size); // data must outlive the reader

    const std::vector<ZipEntry>& entries() const { return entries_; }
    // Ignores case, as Office does. again says if there is another one with the name.
    const ZipEntry* find(const std::string& name, bool* again = nullptr) const;

    // Checks the size and the checksum. limit is the most bytes it can give.
    ZipStatus extract(const ZipEntry& e, const ByteSink& out, uint64_t limit) const;
    ZipStatus extract(const ZipEntry& e, std::string* out, uint64_t limit) const;
    // False when the header before the data says another name or method than the index at the
    // end, which is the one that entries() has. Other programs can use that one. It ignores case.
    bool agrees(const ZipEntry& e) const;

private:
    ReadAt read_;
    uint64_t size_ = 0;
    std::vector<ZipEntry> entries_;
};

// Writes at the end, and goes back to complete the header of each entry.
class ZipWriter {
public:
    using Patch = std::function<bool(uint64_t at, const void* data, size_t size)>;
    ZipWriter(ByteSink out, Patch patch) : out_(std::move(out)), patch_(std::move(patch)) {}

    void set_time(ZipTime t) { time_ = t; }

    // A name that ends in "/" is a folder. big must be true if the entry can go over 4 GB.
    bool begin(const std::string& name, int effort = 5, bool big = false); // effort 0 stores
    bool write(const void* data, size_t size);
    bool end();
    bool add(const std::string& name, const std::string& data, int effort = 5) { return begin(name, effort, data.size() > 0xFFFF0000u) && write(data.data(), data.size()) && end(); }

    // Data that is already deflated.
    bool add_packed(const std::string& name, const std::string& packed, uint16_t method, uint64_t size, uint32_t crc);

    bool finish();

private:
    bool put(const void* data, size_t size);
    bool header(const std::string& name, uint16_t method, bool big);

    ByteSink out_;
    Patch patch_;
    ZipTime time_;
    uint64_t at_ = 0;
    ZipEntry now_;
    bool big_ = false;
    std::unique_ptr<Deflater> deflater_;
    std::string central_;
    uint64_t count_ = 0;
};
