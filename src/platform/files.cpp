#include "files.h"

#include <aclapi.h>

#include <cstring>

void* system_function(const wchar_t* dll, const char* name)
{
    HMODULE m = GetModuleHandleW(dll);
    if (!m)
        m = LoadLibraryExW(dll, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    return m ? reinterpret_cast<void*>(GetProcAddress(m, name)) : nullptr;
}

std::wstring error_text(HRESULT hr)
{
    switch ((unsigned long)hr) {
    case 0x80070002:
    case 0x80070003: return L"The file or folder no longer exists";
    case 0x80070005: return L"Windows denied access. Choose another folder or check the permissions";
    case 0x80070020:
    case 0x80070021: return L"Another program is using the file. Close it and try again";
    case 0x80070027:
    case 0x80070070: return L"The disk is full. Free some space and try again";
    case 0x8007000E: return L"There is not enough memory for this file. If it is small, it may be damaged"; // a wrong size inside asks for too much
    case 0x80004003: // E_POINTER, of a damaged AVIF
    case 0x80004005: return L"Windows could not convert this file. It may be damaged or incomplete"; // E_FAIL, that says nothing: a JPEG XL cut in half gives it
    case 0x80070570:
    case 0x88982F60:  // WINCODEC_ERR_BADIMAGE
    case 0x88982F61:  // WINCODEC_ERR_BADHEADER
    case 0x88982F72:  // WINCODEC_ERR_STREAMREAD
    case 0x88982F07:  // WINCODEC_ERR_UNKNOWNIMAGEFORMAT
    case 0x88982F62:  // WINCODEC_ERR_FRAMEMISSING
    case 0x88982F63:  // WINCODEC_ERR_BADMETADATAHEADER
    case 0xC00D36BE:  // MF_E_INVALID_FILE_FORMAT, of the extensions for WebP, AVIF and HEIC
        return L"The file is damaged or incomplete";
    case 0x88982F50: return L"This Windows cannot open this kind of file"; // WINCODEC_ERR_COMPONENTNOTFOUND
    case 0x88982F51: return L"Windows does not accept the size of this picture. It may be damaged"; // WINCODEC_ERR_IMAGESIZEOUTOFRANGE
    case 0xC00D5212:  // MF_E_TOPO_CODEC_NOT_FOUND, that HEIC and AVIF give when only half of what they need is there
        return L"Windows does not have the decoder for this file. HEIC photos need HEVC Video Extensions from Microsoft Store, and AVIF images need AV1 Video Extension";
    case 0x80070013: return L"The disk is write-protected";
    case 0x800700CE: return L"The path is too long. Choose a folder with a shorter path";
    }
    if (HRESULT_FACILITY(hr) == 13) // the other codes of Media Foundation say nothing to anybody
        return error_text(E_FAIL);
    wchar_t* text = nullptr;
    const DWORD n = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, (DWORD)hr,
                                   MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US), reinterpret_cast<wchar_t*>(&text), 0, nullptr);
    std::wstring out(text ? text : L"", n);
    LocalFree(text);
    while (!out.empty() && (out.back() == L'\n' || out.back() == L'\r' || out.back() == L'.' || out.back() == L' '))
        out.pop_back();
    wchar_t code[24];
    wsprintfW(code, L" (0x%08X)", (unsigned)hr);
    return (out.empty() ? L"Windows could not complete the operation" : out) + code;
}

std::wstring long_path(const std::wstring& path)
{
    if (path.size() < 240 || path.compare(0, 4, L"\\\\?\\") == 0)
        return path;
    std::wstring full(32768, 0);
    const DWORD n = GetFullPathNameW(path.c_str(), (DWORD)full.size(), &full[0], nullptr);
    if (!n || n >= full.size())
        return path;
    full.resize(n);
    return full.compare(0, 2, L"\\\\") == 0 ? L"\\\\?\\UNC" + full.substr(1) : L"\\\\?\\" + full;
}

bool file_exists(const std::wstring& path)
{
    return GetFileAttributesW(long_path(path).c_str()) != INVALID_FILE_ATTRIBUTES;
}

int64_t file_size(const std::wstring& path)
{
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!GetFileAttributesExW(long_path(path).c_str(), GetFileExInfoStandard, &d))
        return -1;
    return (int64_t)d.nFileSizeHigh << 32 | d.nFileSizeLow;
}

bool make_folder(const std::wstring& path)
{
    const DWORD a = GetFileAttributesW(long_path(path).c_str());
    if (a != INVALID_FILE_ATTRIBUTES)
        return a & FILE_ATTRIBUTE_DIRECTORY;
    const std::wstring parent = file_folder(path);
    if (!parent.empty() && parent.size() < path.size() && parent.back() != L':')
        make_folder(parent);
    return CreateDirectoryW(long_path(path).c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS;
}

void remove_folder(const std::wstring& path)
{
    const DWORD a = GetFileAttributesW(long_path(path).c_str());
    if (a == INVALID_FILE_ATTRIBUTES || a & FILE_ATTRIBUTE_REPARSE_POINT) {
        RemoveDirectoryW(long_path(path).c_str()); // the link, not what it points to
        return;
    }
    WIN32_FIND_DATAW fd;
    const HANDLE h = FindFirstFileW(long_path(path + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            const std::wstring name = fd.cFileName;
            if (name == L"." || name == L"..")
                continue;
            const std::wstring full = path + L"\\" + name;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                remove_folder(full);
                continue;
            }
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_READONLY)
                SetFileAttributesW(long_path(full).c_str(), FILE_ATTRIBUTE_NORMAL);
            DeleteFileW(long_path(full).c_str());
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(long_path(path).c_str());
}

// ---- Input ----

InputFile::~InputFile()
{
    if (h_ != INVALID_HANDLE_VALUE)
        CloseHandle(h_);
}

bool InputFile::open(const std::wstring& path, std::wstring* error)
{
    h_ = CreateFileW(long_path(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    LARGE_INTEGER n;
    if (h_ == INVALID_HANDLE_VALUE || !GetFileSizeEx(h_, &n)) {
        if (error)
            *error = last_error_text();
        return false;
    }
    size_ = (uint64_t)n.QuadPart;
    return true;
}

bool InputFile::read_at(uint64_t at, void* to, size_t size) const
{
    uint8_t* p = (uint8_t*)to;
    while (size) {
        OVERLAPPED o{};
        o.Offset = (DWORD)at;
        o.OffsetHigh = (DWORD)(at >> 32);
        DWORD n = 0;
        if (!ReadFile(h_, p, (DWORD)(size < (1u << 30) ? size : 1u << 30), &n, &o) || !n)
            return false;
        p += n;
        at += n;
        size -= n;
    }
    return true;
}

size_t InputFile::read(void* to, size_t size)
{
    if (size > size_ - at_)
        size = (size_t)(size_ - at_);
    if (!size || !read_at(at_, to, size))
        return 0;
    at_ += size;
    return size;
}

bool read_file(const std::wstring& path, Buffer* out, std::wstring* error, uint64_t limit)
{
    InputFile f;
    if (!f.open(path, error))
        return false;
    if (f.size() > limit) {
        *error = L"The file is too big for this conversion";
        return false;
    }
    out->allocate((size_t)f.size());
    if (f.size() && !f.read_at(0, out->data.get(), out->size)) {
        *error = last_error_text();
        return false;
    }
    return true;
}

bool read_start(const std::wstring& path, Buffer* out, size_t most)
{
    InputFile f;
    if (!f.open(path, nullptr))
        return false;
    out->allocate((size_t)(f.size() < most ? f.size() : most));
    return !out->size || f.read_at(0, out->data.get(), out->size);
}

bool FileView::map(const std::wstring& path)
{
    wchar_t volume[MAX_PATH + 1];
    LARGE_INTEGER n;
    if (!GetVolumePathNameW(path.c_str(), volume, MAX_PATH) || GetDriveTypeW(volume) != DRIVE_FIXED)
        return false;
    file_ = CreateFileW(long_path(path).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_RANDOM_ACCESS, nullptr);
    if (file_ == INVALID_HANDLE_VALUE || !GetFileSizeEx(file_, &n) || !n.QuadPart)
        return false;
    map_ = CreateFileMappingW(file_, nullptr, PAGE_READONLY, 0, 0, nullptr);
    view_ = map_ ? MapViewOfFile(map_, FILE_MAP_READ, 0, 0, 0) : nullptr;
    size_ = (size_t)n.QuadPart;
    return view_;
}

FileView::~FileView()
{
    if (view_)
        UnmapViewOfFile(view_);
    if (map_)
        CloseHandle(map_);
    if (file_ != INVALID_HANDLE_VALUE)
        CloseHandle(file_);
}

bool FileView::open(const std::wstring& path, std::wstring* error, uint64_t limit)
{
    if (!map(path))
        return read_file(path, &copy_, error, std::min<uint64_t>(limit, 2ull << 30));
    if (size_ > limit)
        *error = L"The file is too big for this conversion";
    return size_ <= limit;
}

Fmt detect_file(const std::wstring& path)
{
    Buffer head;
    if (!read_start(path, &head, 65536))
        return Fmt::None;
    return detect_format(head.data.get(), head.size, (uint64_t)file_size(path), path);
}

// ---- Output ----

// Names that no other copy of the program uses.
static std::wstring temp_name()
{
    static volatile LONG counter = 0;
    wchar_t b[48];
    // With the time, because the number of a process that did not end well can come back.
    wsprintfW(b, L"~lc%x-%x-%x.tmp", GetCurrentProcessId(), (unsigned)GetTickCount(), (unsigned)InterlockedIncrement(&counter));
    return b;
}

// "D:\" already has its slash.
static std::wstring join(const std::wstring& folder, const std::wstring& name)
{
    return folder + (!folder.empty() && folder.back() == L'\\' ? L"" : L"\\") + name;
}

// Windows allows 255 letters in a name. The end, with the number and the extension, stays.
static std::wstring fit_name(std::wstring stem, const std::wstring& tail)
{
    if (stem.size() + tail.size() > 255) {
        stem.resize(tail.size() < 255 ? 255 - tail.size() : 0);
        if (!stem.empty() && stem.back() >= 0xD800 && stem.back() < 0xDC00) // half of an emoji
            stem.pop_back();
    }
    return stem + tail;
}

static std::wstring numbered(const std::wstring& folder, const std::wstring& stem, const std::wstring& ext, int n)
{
    return join(folder, fit_name(stem, (n ? L" (" + std::to_wstring(n) + L")" : L"") + (ext.empty() ? L"" : L"." + ext)));
}

// Moves to the first free name. Works even if two programs do it at the same time.
static bool move_to_free_name(const std::wstring& from, const std::wstring& folder, const std::wstring& stem, const std::wstring& ext, std::wstring* to)
{
    int waits = 0;
    for (int n = 0; n < 10000; n++) {
        *to = numbered(folder, stem, ext, n);
        if (MoveFileExW(long_path(from).c_str(), long_path(*to).c_str(), 0))
            return true;
        const DWORD e = GetLastError();
        if (e == ERROR_SHARING_VIOLATION && waits++ < 20) { // an antivirus reads each new file
            Sleep(100);
            n--;
            continue;
        }
        // Moving over an existing folder gives "access denied".
        if (e != ERROR_ALREADY_EXISTS && e != ERROR_FILE_EXISTS && !(e == ERROR_ACCESS_DENIED && file_exists(*to))) {
            SetLastError(e);
            return false;
        }
    }
    return false;
}

// A file that moves keeps the permissions of the temporary folder, where only its owner can
// enter. This gives it the ones of its new folder.
static void inherit_permissions(const std::wstring& path)
{
    ACL none;
    if (InitializeAcl(&none, sizeof none, ACL_REVISION))
        SetNamedSecurityInfoW(const_cast<wchar_t*>(long_path(path).c_str()), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION | UNPROTECTED_DACL_SECURITY_INFORMATION, nullptr, nullptr, &none, nullptr);
}

// To another disk Windows has to copy: under a temporary name until it is complete.
static bool move_anywhere(const std::wstring& from, const std::wstring& folder, const std::wstring& stem, const std::wstring& ext, std::wstring* to)
{
    if (move_to_free_name(from, folder, stem, ext, to)) {
        inherit_permissions(*to);
        return true;
    }
    if (GetLastError() != ERROR_NOT_SAME_DEVICE)
        return false;
    const std::wstring temp = join(folder, temp_name());
    if (CopyFileExW(long_path(from).c_str(), long_path(temp).c_str(), nullptr, nullptr, nullptr, COPY_FILE_FAIL_IF_EXISTS) && move_to_free_name(temp, folder, stem, ext, to)) {
        DeleteFileW(long_path(from).c_str());
        return true;
    }
    const DWORD e = GetLastError();
    DeleteFileW(long_path(temp).c_str());
    SetLastError(e);
    return false;
}

bool place_result(std::vector<std::wstring>* files, const std::wstring& folder, const std::wstring& stem, std::wstring* error)
{
    std::wstring to;
    const auto failed = [&] {
        *error = last_error_text();
        return false;
    };
    if (!make_folder(folder))
        return failed();
    if (files->size() == 1) {
        const std::wstring name = file_name((*files)[0]), base = file_stem(name); // "a.tar.gz" keeps both parts
        if (!move_anywhere((*files)[0], folder, stem, name.size() > base.size() ? name.substr(base.size() + 1) : L"", &to))
            return failed();
        (*files)[0] = to;
        return true;
    }
    const std::wstring from = file_folder((*files)[0]);
    if (!move_to_free_name(from, folder, stem, L"", &to)) {
        if (GetLastError() != ERROR_NOT_SAME_DEVICE)
            return failed();
        const std::wstring temp = join(folder, temp_name());
        bool good = CreateDirectoryW(long_path(temp).c_str(), nullptr);
        for (const std::wstring& f : *files)
            good = good && CopyFileExW(long_path(f).c_str(), long_path(temp + L"\\" + file_name(f)).c_str(), nullptr, nullptr, nullptr, COPY_FILE_FAIL_IF_EXISTS);
        if (!good || !move_to_free_name(temp, folder, stem, L"", &to)) {
            failed();
            remove_folder(temp);
            return false;
        }
        remove_folder(from);
    } else {
        inherit_permissions(to);
    }
    for (std::wstring& f : *files)
        f = to + L"\\" + file_name(f);
    return true;
}

bool reserve_output(const Job& job, uint64_t bytes)
{
    if (!job.output)
        return true;
    if (job.output->refused)
        return false;
    const uint64_t before = job.output->bytes.fetch_add(bytes), after = before + bytes;
    ULARGE_INTEGER left;
    if (job.most_output && after > job.most_output)
        job.output->refused = OutputCount::TooBig;
    // The rest of Windows needs some space too. Small results do not ask.
    else if (before >> 26 != after >> 26 && GetDiskFreeSpaceExW(long_path(job.output_dir).c_str(), &left, nullptr, nullptr) && left.QuadPart < bytes + (256 << 20))
        job.output->refused = OutputCount::DiskFull;
    return !job.output->refused;
}

static const size_t kWriteBuffer = 1 << 18;

bool OutputFile::open(const std::wstring& folder, const std::wstring& stem, const std::wstring& ext, std::wstring* error, bool keep_open, const Job* job)
{
    discard();
    job_ = job;
    folder_ = folder;
    stem_ = stem;
    ext_ = ext;
    used_ = 0;
    at_ = 0;
    failed_ = false;
    if (!make_folder(folder)) {
        *error = last_error_text();
        return false;
    }
    temp_ = join(folder, temp_name());
    if (!keep_open) {
        // Some libraries choose the container by the extension.
        temp_ += L"." + ext;
        return true;
    }
    h_ = CreateFileW(long_path(temp_).c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h_ == INVALID_HANDLE_VALUE) {
        *error = last_error_text();
        temp_.clear();
        return false;
    }
    keep(false);
    buf_.reset(new uint8_t[kWriteBuffer]);
    return true;
}

bool OutputFile::open(const Job& job, std::wstring* error, bool keep_open)
{
    return open(job.output_dir, file_stem(job.input), format_info(job.to).ext, error, keep_open, &job);
}

static bool write_all(HANDLE h, uint64_t at, const uint8_t* p, size_t size)
{
    while (size) {
        OVERLAPPED o{};
        o.Offset = (DWORD)at;
        o.OffsetHigh = (DWORD)(at >> 32);
        DWORD n = 0;
        if (!WriteFile(h, p, (DWORD)(size < (1u << 30) ? size : 1u << 30), &n, &o))
            return false;
        p += n;
        at += n;
        size -= n;
    }
    return true;
}

bool OutputFile::flush()
{
    if (used_ && !failed_) {
        failed_ = !write_all(h_, at_, buf_.get(), used_);
        at_ += used_;
        used_ = 0;
    }
    return !failed_;
}

bool OutputFile::write(const void* data, size_t size)
{
    failed_ = failed_ || (job_ && !reserve_output(*job_, size));
    if (size > kWriteBuffer - used_ && !flush())
        return false;
    if (size >= kWriteBuffer) {
        failed_ = failed_ || !write_all(h_, at_, (const uint8_t*)data, size);
        at_ += size;
        return !failed_;
    }
    memcpy(buf_.get() + used_, data, size);
    used_ += size;
    return !failed_;
}

bool OutputFile::write_at(uint64_t at, const void* data, size_t size)
{
    if (at >= at_ && at + size <= at_ + used_) {
        memcpy(buf_.get() + (at - at_), data, size);
        return !failed_;
    }
    return flush() && write_all(h_, at, (const uint8_t*)data, size);
}

// Until it is complete, Windows deletes the file if the program ends in any way.
bool OutputFile::keep(bool yes)
{
    FILE_DISPOSITION_INFO d{!yes};
    return SetFileInformationByHandle(h_, FileDispositionInfo, &d, sizeof d);
}

bool OutputFile::commit(Result* result)
{
    if (h_ != INVALID_HANDLE_VALUE) {
        const bool ok = flush() && keep(true);
        const DWORD e = GetLastError();
        CloseHandle(h_);
        h_ = INVALID_HANDLE_VALUE;
        if (!ok) {
            result->error = error_text(HRESULT_FROM_WIN32(e));
            discard();
            return false;
        }
    }
    std::wstring to;
    if (!move_to_free_name(temp_, folder_, stem_, ext_, &to)) {
        result->error = last_error_text();
        discard();
        return false;
    }
    temp_.clear();
    result->files.push_back(to);
    result->ok = true;
    return true;
}

void OutputFile::discard()
{
    if (h_ != INVALID_HANDLE_VALUE)
        CloseHandle(h_);
    h_ = INVALID_HANDLE_VALUE;
    if (!temp_.empty())
        DeleteFileW(long_path(temp_).c_str());
    temp_.clear();
}

void copy_internet_mark(const std::wstring& from, const std::vector<std::wstring>& files)
{
    static const wchar_t name[] = L":Zone.Identifier";
    Buffer mark;
    if (!read_start(from + name, &mark, 4096) || !mark.size)
        return;
    // Only the zone. The rest is the address of the download, that can be private.
    const std::string all(reinterpret_cast<const char*>(mark.data.get()), mark.size);
    const size_t at = all.find("ZoneId=");
    if (at == std::string::npos || at + 7 >= all.size() || all[at + 7] < '0' || all[at + 7] > '4')
        return;
    const std::string zone = "[ZoneTransfer]\r\nZoneId=" + all.substr(at + 7, 1) + "\r\n";
    for (const std::wstring& to : files) {
        const HANDLE h = CreateFileW(long_path(to + name).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            write_all(h, 0, reinterpret_cast<const uint8_t*>(zone.data()), zone.size());
            CloseHandle(h);
        }
    }
}

bool save_file(const Job& job, const void* data, size_t size, Result* result)
{
    OutputFile f;
    if (!f.open(job, &result->error))
        return false;
    f.write(data, size);
    return f.commit(result);
}

OutputSet::~OutputSet()
{
    if (!folder_.empty())
        remove_folder(folder_);
}

bool OutputSet::next(const std::wstring& suffix, std::wstring* path, std::wstring* error)
{
    if (folder_.empty()) {
        const std::wstring folder = join(job_.output_dir, temp_name());
        // One that exists is not ours, and could be a link to another place.
        if (!make_folder(job_.output_dir) || !CreateDirectoryW(long_path(folder).c_str(), nullptr)) {
            *error = last_error_text();
            return false;
        }
        folder_ = folder;
    }
    names_.push_back(fit_name(file_stem(job_.input), (suffix.empty() ? L"" : L" - " + suffix) + L"." + format_info(job_.to).ext));
    *path = folder_ + L"\\" + names_.back();
    return true;
}

bool OutputSet::commit(Result* result)
{
    const std::wstring stem = file_stem(job_.input), ext = format_info(job_.to).ext;
    std::wstring to;
    if (names_.size() == 1) {
        if (!move_to_free_name(folder_ + L"\\" + names_[0], job_.output_dir, stem, ext, &to)) {
            result->error = last_error_text();
            return false;
        }
        result->files.push_back(to);
        result->ok = true;
        return true; // the destructor removes the empty folder
    }
    if (names_.empty() || !move_to_free_name(folder_, job_.output_dir, stem, L"", &to)) {
        result->error = names_.empty() ? L"The file has nothing to convert" : last_error_text();
        return false;
    }
    folder_.clear();
    for (const std::wstring& n : names_)
        result->files.push_back(to + L"\\" + n);
    result->ok = true;
    return true;
}
