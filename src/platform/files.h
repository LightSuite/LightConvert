#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "job.h"
#include "win.h"

// A block of memory that is not cleared first.
struct Buffer {
    std::unique_ptr<uint8_t[]> data;
    size_t size = 0;

    explicit operator bool() const { return data != nullptr; }
    void allocate(size_t n)
    {
        data.reset(new uint8_t[n ? n : 1]);
        size = n;
    }
};

// Text for the user from an HRESULT or a Windows error: what happened and what to do.
std::wstring error_text(HRESULT hr);
inline std::wstring last_error_text() { return error_text(HRESULT_FROM_WIN32(GetLastError())); }

// Paths of any length: adds the prefix that long ones need.
std::wstring long_path(const std::wstring& path);

bool file_exists(const std::wstring& path);
int64_t file_size(const std::wstring& path); // -1 when it cannot be read
bool make_folder(const std::wstring& path);  // with its parents
void remove_folder(const std::wstring& path); // with its contents, without following links

// False with a reason when the file cannot be read or is over the limit.
bool read_file(const std::wstring& path, Buffer* out, std::wstring* error, uint64_t limit = 2ull << 30);
bool read_start(const std::wstring& path, Buffer* out, size_t most); // the first bytes
Fmt detect_file(const std::wstring& path);

// The file as memory that Windows reads when it is looked at, so a big one does not use as much.
// Only for the disks that nobody can take out, because looking at one that is gone ends the
// program: from the others it reads all.
class FileView {
public:
    FileView() = default;
    ~FileView();
    FileView(const FileView&) = delete;
    FileView& operator=(const FileView&) = delete;
    bool open(const std::wstring& path, std::wstring* error, uint64_t limit = UINT64_MAX);
    const uint8_t* data() const { return view_ ? (const uint8_t*)view_ : copy_.data.get(); }
    size_t size() const { return view_ ? size_ : copy_.size; }

private:
    bool map(const std::wstring& path);
    HANDLE file_ = INVALID_HANDLE_VALUE, map_ = nullptr;
    const void* view_ = nullptr;
    size_t size_ = 0;
    Buffer copy_;
};

// Reads a file at any position, for files that do not fit in memory.
class InputFile {
public:
    InputFile() = default;
    ~InputFile();
    InputFile(const InputFile&) = delete;
    InputFile& operator=(const InputFile&) = delete;
    bool open(const std::wstring& path, std::wstring* error);
    uint64_t size() const { return size_; }
    size_t read(void* to, size_t size);                      // in order; 0 at the end
    bool read_at(uint64_t at, void* to, size_t size) const;  // does not move read()

private:
    HANDLE h_ = INVALID_HANDLE_VALUE;
    uint64_t size_ = 0, at_ = 0;
};

// Asks to write more bytes, for all the files of a conversion together: a file of a few KB can ask
// for terabytes. When it says no, the engine stops, and convert() says why.
bool reserve_output(const Job& job, uint64_t bytes);

// A new file. It has a temporary name until commit(), which gives it the first free name:
// "photo.png", "photo (1).png"... Nothing that exists is ever replaced, and a file that is not
// committed disappears.
class OutputFile {
public:
    OutputFile() = default;
    ~OutputFile() { discard(); }
    OutputFile(const OutputFile&) = delete;
    OutputFile& operator=(const OutputFile&) = delete;

    // keep_open is false when another library writes to temp_path(). With a job, what is written
    // counts for its limit; the other library has to call reserve_output().
    bool open(const std::wstring& folder, const std::wstring& stem, const std::wstring& ext, std::wstring* error, bool keep_open = true, const Job* job = nullptr);
    bool open(const Job& job, std::wstring* error, bool keep_open = true); // named after the input
    const std::wstring& temp_path() const { return temp_; }

    bool write(const void* data, size_t size);
    bool write_at(uint64_t at, const void* data, size_t size); // over data already written
    bool commit(Result* result);
    void discard();

private:
    bool flush();
    bool keep(bool yes);
    HANDLE h_ = INVALID_HANDLE_VALUE;
    const Job* job_ = nullptr;
    std::wstring folder_, stem_, ext_, temp_;
    std::unique_ptr<uint8_t[]> buf_;
    size_t used_ = 0;
    uint64_t at_ = 0; // written to disk
    bool failed_ = false;
};

// Moves the files of a result to a folder of the user, with the first free name. Several files
// move with their own folder. files gets the new paths. It also works between disks.
bool place_result(std::vector<std::wstring>* files, const std::wstring& folder, const std::wstring& stem, std::wstring* error);

// Windows marks what comes from the internet, so Office opens it in Protected View. A file made
// from it keeps the mark.
void copy_internet_mark(const std::wstring& from, const std::vector<std::wstring>& files);

// One file with all the data.
bool save_file(const Job& job, const void* data, size_t size, Result* result);

// Several files that go together in a new folder named after the input. With one file there is
// no folder. Same rules as OutputFile.
class OutputSet {
public:
    explicit OutputSet(const Job& job) : job_(job) {}
    ~OutputSet();
    OutputSet(const OutputSet&) = delete;
    OutputSet& operator=(const OutputSet&) = delete;

    // Path for the file number i, from 0. suffix is what tells it from the others ("page 3").
    bool next(const std::wstring& suffix, std::wstring* path, std::wstring* error);
    bool commit(Result* result);

private:
    const Job& job_;
    std::wstring folder_;
    std::vector<std::wstring> names_;
};
