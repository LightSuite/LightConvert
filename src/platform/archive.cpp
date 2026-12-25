#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <map>

#include <shlwapi.h>

#include "archive_path.h"
#include "engines.h"
#include "files.h"
#include "rar.h"
#include "sevenz.h"
#include "table_io.h"
#include "tar.h"
#include "text.h"
#include "zip.h"

// Archives go from one format to another entry by entry, as a stream: nothing is extracted to
// the disk. A source reads and gives entries to the Flow, which checks them and gives them to a
// target. ZIP, tar and gzip are our own code. For 7z only the compression is of someone else:
// tar.exe of Windows, that never sees the names of what we write.

static const size_t kPiece = 16 << 20; // what is kept in memory to compress on another thread
static const wchar_t kExtra[] = L"There is more data after the end of the archive, and it was not read";

// ---- Dates ----

static int64_t from_filetime(const FILETIME& f)
{
    return (int64_t)(((uint64_t)f.dwHighDateTime << 32 | f.dwLowDateTime) / 10000000) - 11644473600;
}

static FILETIME to_filetime(int64_t t, uint32_t nanos = 0)
{
    t = std::min(std::max(t, (int64_t)-11644473600), (int64_t)253402300799); // years 1601 to 9999
    const uint64_t v = (uint64_t)(t + 11644473600) * 10000000 + nanos / 100;
    return {(DWORD)v, (DWORD)(v >> 32)};
}

// ZIP has the local time of whoever made it. The best guess is that it was here.
static int64_t from_zip_time(const ZipTime& z)
{
    FILETIME f;
    SYSTEMTIME local, utc;
    if (!DosDateTimeToFileTime(z.date, z.time, &f) || !FileTimeToSystemTime(&f, &local) || !TzSpecificLocalTimeToSystemTimeEx(nullptr, &local, &utc) || !SystemTimeToFileTime(&utc, &f))
        return 315532800; // 1980, the first year of ZIP
    return from_filetime(f);
}

static SYSTEMTIME to_local(int64_t t)
{
    SYSTEMTIME utc = {}, local = {};
    const FILETIME f = to_filetime(t);
    if (FileTimeToSystemTime(&f, &utc) && !SystemTimeToTzSpecificLocalTimeEx(nullptr, &utc, &local))
        local = utc;
    return local;
}

static ZipTime to_zip_time(int64_t t)
{
    const SYSTEMTIME s = to_local(t);
    ZipTime z;
    z.date = 0x21; // 1980-01-01
    if (s.wYear > 2107)
        z.date = 0xFF9F;
    else if (s.wYear >= 1980) {
        z.date = (uint16_t)((s.wYear - 1980) << 9 | s.wMonth << 5 | s.wDay);
        z.time = (uint16_t)(s.wHour << 11 | s.wMinute << 5 | s.wSecond / 2);
    }
    return z;
}

// ---- Compression on several threads ----

namespace {

struct ZipItem {
    std::string name;
    ZipTime time;
    size_t size = 0, packed = 0;
    uint32_t crc = 0;
    uint16_t method = 0;
};

struct Piece {
    std::string data, out;
    std::vector<ZipItem> items; // only for ZIP: what is in data
    uint8_t dictionary = 0;     // only for 7z
    bool ok = false, done = false;
};

// Compresses pieces with the threads of Windows and stores them in order. The limits keep the
// memory bounded: when they are reached, add() waits for the first piece.
class Pool {
public:
    using Step = std::function<bool(Piece&)>;
    Pool(size_t most, size_t most_bytes, Step work, Step store) : most_(most), most_bytes_(most_bytes), work_(std::move(work)), store_(std::move(store))
    {
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        most_ = std::min<size_t>(most_, si.dwNumberOfProcessors);
        tp_ = CreateThreadpoolWork(run, this, nullptr);
    }
    ~Pool()
    {
        AcquireSRWLockExclusive(&lock_);
        todo_.clear();
        ReleaseSRWLockExclusive(&lock_);
        if (tp_) {
            WaitForThreadpoolWorkCallbacks(tp_, TRUE);
            CloseThreadpoolWork(tp_);
        }
    }
    // Takes the piece and leaves a new one in its place.
    bool add(std::unique_ptr<Piece>& piece)
    {
        const size_t size = piece->data.size();
        while (!line_.empty() && (line_.size() >= most_ || bytes_ + size > most_bytes_))
            if (!store_first())
                return false;
        bytes_ += size;
        line_.push_back(std::move(piece));
        piece.reset(new Piece);
        AcquireSRWLockExclusive(&lock_);
        todo_.push_back(line_.back().get());
        ReleaseSRWLockExclusive(&lock_);
        if (tp_)
            SubmitThreadpoolWork(tp_);
        else
            step();
        return true;
    }
    bool finish()
    {
        while (!line_.empty())
            if (!store_first())
                return false;
        return true;
    }

private:
    bool store_first()
    {
        const std::unique_ptr<Piece> p = std::move(line_.front());
        AcquireSRWLockExclusive(&lock_);
        while (!p->done)
            SleepConditionVariableSRW(&changed_, &lock_, INFINITE, 0);
        ReleaseSRWLockExclusive(&lock_);
        line_.erase(line_.begin());
        bytes_ -= p->data.size();
        return p->ok && store_(*p);
    }
    void step()
    {
        AcquireSRWLockExclusive(&lock_);
        Piece* p = todo_.empty() ? nullptr : todo_.front();
        if (p)
            todo_.erase(todo_.begin());
        ReleaseSRWLockExclusive(&lock_);
        if (!p)
            return;
        bool ok = false;
        try {
            ok = work_(*p);
        } catch (const std::exception&) { // no memory
        }
        AcquireSRWLockExclusive(&lock_);
        p->ok = ok;
        p->done = true;
        WakeAllConditionVariable(&changed_);
        ReleaseSRWLockExclusive(&lock_);
    }
    static void CALLBACK run(PTP_CALLBACK_INSTANCE, void* self, PTP_WORK)
    {
        // The window must answer even with every core busy.
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        static_cast<Pool*>(self)->step();
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
    }

    size_t most_, most_bytes_, bytes_ = 0;
    Step work_, store_;
    PTP_WORK tp_ = nullptr;
    SRWLOCK lock_ = SRWLOCK_INIT;
    CONDITION_VARIABLE changed_ = CONDITION_VARIABLE_INIT;
    std::vector<std::unique_ptr<Piece>> line_; // only the thread of the conversion uses it
    std::vector<Piece*> todo_;
};

struct Handle {
    HANDLE h = nullptr;
    Handle() = default;
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() { close(); }
    void close()
    {
        if (h && h != INVALID_HANDLE_VALUE)
            CloseHandle(h);
        h = nullptr;
    }
};

// ---- tar.exe ----

// Every tar.exe of a conversion is in one job object, so all of them die with it: when the user
// stops, when something fails and when this program ends.
class TarTool {
public:
    struct Run {
        Handle process, to, from;
        bool write(const void* data, size_t size)
        {
            DWORD n = 0;
            for (const uint8_t* p = (const uint8_t*)data; size; p += n, size -= n)
                if (!WriteFile(to.h, p, (DWORD)std::min<size_t>(size, 1 << 20), &n, nullptr))
                    return false;
            return true;
        }
        size_t read(void* data, size_t size)
        {
            DWORD n = 0;
            return ReadFile(from.h, data, (DWORD)size, &n, nullptr) ? n : 0;
        }
        bool finish()
        {
            to.close();
            DWORD code = 1;
            WaitForSingleObject(process.h, INFINITE);
            return GetExitCodeProcess(process.h, &code) && code == 0;
        }
    };

    explicit TarTool(const Job& job) : job_(job)
    {
        wchar_t b[MAX_PATH] = L"";
        GetSystemDirectoryW(b, MAX_PATH);
        folder_ = b;
        group_.h = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit = {};
        limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION | JOB_OBJECT_LIMIT_PROCESS_MEMORY;
        limit.ProcessMemoryLimit = (SIZE_T)3 << 30; // a hostile file can ask for a huge dictionary
        limited_ = SetInformationJobObject(group_.h, JobObjectExtendedLimitInformation, &limit, sizeof limit);
        quit_.h = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        watcher_.h = CreateThread(nullptr, 0, watch, this, 0, nullptr);
    }
    ~TarTool()
    {
        SetEvent(quit_.h);
        WaitForSingleObject(watcher_.h, INFINITE);
        stop();
    }
    void stop() { TerminateJobObject(group_.h, 1); }

    // Without input it reads what is written to run->to. The arguments are always ours, never
    // a name or anything else from a file. Only the long work has low priority: when other programs
    // keep every core busy, that can make a file of some bytes wait for half a minute.
    bool start(const wchar_t* arguments, HANDLE input, uint64_t size, Run* run)
    {
        if (!limited_)
            return false;
        const std::wstring exe = folder_ + L"\\tar.exe";
        std::wstring line = L"\"" + exe + L"\" " + arguments;
        SECURITY_ATTRIBUTES inherit = {sizeof inherit, nullptr, TRUE};
        Handle in, out, null;
        null.h = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING, 0, nullptr);
        if (!CreatePipe(&run->from.h, &out.h, nullptr, 1 << 20) || (!input && !CreatePipe(&in.h, &run->to.h, nullptr, 1 << 20)))
            return false;
        HANDLE handles[3] = {input ? input : in.h, out.h, null.h};
        SetHandleInformation(handles[0], HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
        SetHandleInformation(handles[1], HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);

        STARTUPINFOEXW si = {};
        si.StartupInfo.cb = sizeof si;
        si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        si.StartupInfo.hStdInput = handles[0];
        si.StartupInfo.hStdOutput = handles[1];
        si.StartupInfo.hStdError = handles[2];
        SIZE_T room = 0;
        InitializeProcThreadAttributeList(nullptr, 2, 0, &room);
        const std::unique_ptr<uint8_t[]> list(new uint8_t[room]);
        si.lpAttributeList = (LPPROC_THREAD_ATTRIBUTE_LIST)list.get();
        if (!InitializeProcThreadAttributeList(si.lpAttributeList, 2, 0, &room))
            return false;
        PROCESS_INFORMATION pi = {};
        // Only these handles, and in the job from the first moment.
        const DWORD priority = size > 4 << 20 ? BELOW_NORMAL_PRIORITY_CLASS : NORMAL_PRIORITY_CLASS;
        const bool ok = UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles, sizeof handles, nullptr, nullptr) &&
                        UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, &group_.h, sizeof group_.h, nullptr, nullptr) && !job_.cancelled() &&
                        CreateProcessW(exe.c_str(), &line[0], nullptr, nullptr, TRUE,
                                       CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT | priority, &environment()[0], folder_.c_str(), &si.StartupInfo, &pi);
        DeleteProcThreadAttributeList(si.lpAttributeList);
        if (!ok)
            return false;
        CloseHandle(pi.hThread);
        run->process.h = pi.hProcess;
        return true;
    }

    // LZMA needs six seconds for 16 MB of photos or video to win nothing, so look at some samples.
    static bool shrinks(const std::string& data)
    {
        const size_t sample = 16384, step = (data.size() - sample) / 15;
        size_t packed = 0;
        for (size_t i = 0; i < 16; i++) {
            Deflater d([&packed](const uint8_t*, size_t n) {
                packed += n;
                return true;
            }, 1);
            d.write(data.data() + i * step, sample);
            d.finish();
        }
        return packed < 16 * sample / 100 * 98;
    }
    static void store_lzma2(Piece& p)
    {
        for (size_t at = 0; at < p.data.size(); at += 65536) {
            const size_t n = std::min<size_t>(65536, p.data.size() - at);
            const char head[3] = {(char)(at ? 2 : 1), (char)((n - 1) >> 8), (char)(n - 1)}; // 1 also clears the dictionary
            p.out.append(head, 3);
            p.out.append(p.data, at, n);
        }
        p.out += '\0';
    }

    // Compresses the piece as LZMA2. These streams can go one after the other as only one.
    bool lzma2(Piece& p)
    {
        if (p.data.size() >= 1 << 18 && !shrinks(p.data)) {
            store_lzma2(p);
            return true;
        }
        Run run;
        if (!start(L"--format 7zip --options 7zip:compression=lzma2,7zip:compression-level=3 -cf - @-", nullptr, p.data.size(), &run))
            return false;
        TarWriter tar([&run](const uint8_t* d, size_t n) { return run.write(d, n); });
        ArchiveEntry e;
        e.name = "x";
        e.size = p.data.size();
        // It answers only after reading everything, because the start of a 7z has its size.
        if (!tar.begin(e) || !tar.write(p.data.data(), p.data.size()) || !tar.end() || !tar.finish())
            return false;
        run.to.close();
        std::string raw;
        char b[65536];
        while (const size_t n = run.read(b, sizeof b))
            raw.append(b, n);
        SevenStart s;
        SevenHeader h;
        if (!run.finish() || raw.size() < kSevenStart || !read_7z_start((const uint8_t*)raw.data(), &s) || s.at > raw.size() - kSevenStart || s.size > raw.size() - kSevenStart - s.at)
            return false;
        const std::string header = raw.substr(kSevenStart + (size_t)s.at, (size_t)s.size);
        const std::string coder("\7\13\1\0\1\x21\x21\1", 8);
        if (!read_7z_header(header, &h) || h.compressed || h.unpacked != p.data.size() || h.packed < 2 || h.packed_at > s.at || h.packed > s.at - h.packed_at)
            return false;
        const size_t at = header.find(coder, h.cut[1]);
        raw.resize(kSevenStart + (size_t)(h.packed_at + h.packed));
        raw.erase(0, kSevenStart + (size_t)h.packed_at);
        const uint8_t first = (uint8_t)raw[0];
        if (at == std::string::npos || at + 8 >= header.size() || raw.back() || (first != 1 && first < 0xE0)) // it must start by itself and have an end
            return false;
        p.dictionary = (uint8_t)header[at + 8];
        p.out = std::move(raw);
        return true;
    }

    // Old versions of Windows have a tar.exe that does not know LZMA, or none.
    bool works()
    {
        Piece p;
        p.data = "test";
        return lzma2(p);
    }

private:
    // Nothing of our environment changes what it does.
    static std::wstring environment()
    {
        wchar_t windows[MAX_PATH] = L"", temp[MAX_PATH + 1] = L"";
        GetSystemWindowsDirectoryW(windows, MAX_PATH);
        GetTempPathW(MAX_PATH + 1, temp);
        std::wstring e = std::wstring(L"SystemRoot=") + windows;
        e += L'\0';
        e += std::wstring(L"TEMP=") + temp;
        e += L'\0';
        e += std::wstring(L"TMP=") + temp;
        e.append(2, L'\0');
        return e;
    }
    static DWORD WINAPI watch(void* self)
    {
        TarTool* t = static_cast<TarTool*>(self);
        while (WaitForSingleObject(t->quit_.h, 50) == WAIT_TIMEOUT)
            if (t->job_.cancelled())
                t->stop();
        return 0;
    }

    const Job& job_;
    std::wstring folder_;
    bool limited_ = false;
    Handle group_, quit_, watcher_;
};

// ---- Targets ----

// Gets entries that are already safe. Folders come without a slash at the end.
struct Target {
    virtual ~Target() = default;
    virtual bool begin(const ArchiveEntry& e) = 0;
    virtual bool write(const uint8_t* data, size_t size) = 0;
    virtual bool end() = 0;
    virtual bool finish() = 0;
};

// What goes after the last piece of a stream made of several.
const char kDeflateEnd[2] = {3, 0};

bool deflate_piece(const Job& job, const char* data, size_t size, std::string& out, bool more = false)
{
    Deflater d([&out](const uint8_t* p, size_t n) {
        out.append((const char*)p, n);
        return true;
    });
    for (size_t at = 0; at < size; at += 1 << 18)
        if (job.cancelled() || !d.write(data + at, std::min<size_t>(size - at, 1 << 18)))
            return false;
    return more ? d.finish_piece() : d.finish();
}

class ZipTarget : public Target {
public:
    ZipTarget(const Job& job, ByteSink out, ZipWriter::Patch patch)
        : zip_(std::move(out), std::move(patch)),
          pool_(16, 4 * kPiece, [&job](Piece& p) { return pack(job, p); }, [this](Piece& p) { return store(p); })
    {
    }
    bool begin(const ArchiveEntry& e) override
    {
        ZipItem item;
        item.name = e.kind == ArchiveEntry::Folder ? e.name + "/" : e.name;
        item.time = to_zip_time(e.time);
        big_ = e.size > 8 * kPiece;
        parts_ = !big_ && e.size > kPiece;
        if ((big_ || parts_) && (!submit() || !pool_.finish()))
            return false;
        if (big_) {
            zip_.set_time(item.time);
            return zip_.begin(item.name, 5, e.size > 0xF0000000);
        }
        (parts_ ? whole_ : piece_->items.emplace_back()) = std::move(item);
        return true;
    }
    bool write(const uint8_t* data, size_t size) override
    {
        if (big_)
            return zip_.write(data, size);
        piece_->data.append((const char*)data, size);
        if (parts_) {
            whole_.size += size;
            whole_.crc = crc32(whole_.crc, data, size);
            return piece_->data.size() < 1 << 20 || pool_.add(piece_);
        }
        piece_->items.back().size += size;
        return true;
    }
    bool end() override
    {
        if (big_)
            return zip_.end();
        if (parts_) {
            const bool ok = pool_.add(piece_) && pool_.finish();
            packed_.append(kDeflateEnd, sizeof kDeflateEnd);
            zip_.set_time(whole_.time);
            const bool stored = ok && zip_.add_packed(whole_.name, packed_, 8, whole_.size, whole_.crc);
            std::string().swap(packed_);
            return stored;
        }
        // Small files go together, or giving them to another thread costs more than compressing.
        return (piece_->data.size() < 1 << 18 && piece_->items.size() < 256) || submit();
    }
    bool finish() override { return submit() && pool_.finish() && zip_.finish(); }

private:
    bool submit() { return piece_->items.empty() || pool_.add(piece_); }
    static bool pack(const Job& job, Piece& p)
    {
        if (p.items.empty())
            return deflate_piece(job, p.data.data(), p.data.size(), p.out, true);
        const char* data = p.data.data();
        for (ZipItem& i : p.items) {
            const size_t before = p.out.size();
            i.crc = crc32(0, data, i.size);
            i.method = 8;
            if (i.size && !deflate_piece(job, data, i.size, p.out))
                return false;
            i.packed = p.out.size() - before;
            if (i.packed >= i.size) { // photos, videos...
                p.out.resize(before);
                p.out.append(data, i.size);
                i.packed = i.size;
                i.method = 0;
            }
            data += i.size;
        }
        return true;
    }
    bool store(Piece& p)
    {
        if (p.items.empty())
            packed_ += p.out;
        size_t at = 0;
        for (const ZipItem& i : p.items) {
            zip_.set_time(i.time);
            if (!zip_.add_packed(i.name, p.out.substr(at, i.packed), i.method, i.size, i.crc))
                return false;
            at += i.packed;
        }
        return true;
    }

    ZipWriter zip_;
    std::unique_ptr<Piece> piece_{new Piece};
    // Small entries go several in a piece. The ones up to 128 MB go in parts that join in
    // memory, because the writer takes compressed data only as a whole. The rest, one thread.
    bool big_ = false, parts_ = false;
    ZipItem whole_;
    std::string packed_;
    Pool pool_; // the last one, so it ends before what it uses
};

class TarTarget : public Target {
public:
    TarTarget(const Job& job, ByteSink out, bool gzip) : out_(std::move(out)), tar_(gzip ? ByteSink([this](const uint8_t* d, size_t n) { return cut(d, n); }) : out_)
    {
        // The pieces join in only one gzip member. A file with several is valid too, but some
        // programs only read the first one.
        if (gzip)
            pool_.reset(new Pool(16, 4 * kPiece, [&job](Piece& p) { return deflate_piece(job, p.data.data(), p.data.size(), p.out, true); }, [this](Piece& p) { return put(p.out.data(), p.out.size()); }));
    }
    bool begin(const ArchiveEntry& e) override { return tar_.begin(e); }
    bool write(const uint8_t* data, size_t size) override { return tar_.write(data, size); }
    bool end() override { return tar_.end(); }
    bool finish() override
    {
        if (!tar_.finish())
            return false;
        if (!pool_)
            return true;
        const uint32_t tail[2] = {crc_, size_};
        return submit() && pool_->finish() && put(kDeflateEnd, sizeof kDeflateEnd) && put(tail, sizeof tail);
    }

private:
    static const size_t kBlock = 1 << 20;
    bool put(const void* data, size_t size) { return out_((const uint8_t*)data, size); }
    bool submit() { return piece_->data.empty() || pool_->add(piece_); }
    bool cut(const uint8_t* data, size_t size)
    {
        if (!started_ && !put("\x1F\x8B\x08\0\0\0\0\0\0\xFF", 10))
            return false;
        started_ = true;
        crc_ = crc32(crc_, data, size);
        size_ += (uint32_t)size;
        while (size) {
            if (piece_->data.empty())
                piece_->data.reserve(kBlock);
            const size_t n = std::min(size, kBlock - piece_->data.size());
            piece_->data.append((const char*)data, n);
            data += n;
            size -= n;
            if (piece_->data.size() == kBlock && !submit())
                return false;
        }
        return true;
    }

    ByteSink out_;
    TarWriter tar_;
    bool started_ = false;
    uint32_t crc_ = 0, size_ = 0;
    std::unique_ptr<Piece> piece_{new Piece};
    std::unique_ptr<Pool> pool_;
};

class SevenTarget : public Target {
public:
    // Each one takes 16 MB here and 32 MB in its tar.exe.
    SevenTarget(TarTool& tool, ByteSink out, ZipWriter::Patch patch)
        : tool_(tool), out_(std::move(out)), patch_(std::move(patch)),
          pool_(6, 6 * kPiece, [&tool](Piece& p) { return tool.lzma2(p); }, [this](Piece& p) { return store(p); })
    {
        const uint8_t start[kSevenStart] = {};
        good_ = out_(start, sizeof start);
    }
    bool begin(const ArchiveEntry& e) override
    {
        SevenFile f;
        f.name = e.name;
        f.size = e.size;
        f.folder = e.kind == ArchiveEntry::Folder;
        const FILETIME t = to_filetime(e.time, e.nanos);
        f.time = (uint64_t)t.dwHighDateTime << 32 | t.dwLowDateTime;
        // 7-Zip puts the Unix permissions in the high half.
        f.attributes = 0x8000 | (f.folder ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_ARCHIVE) | ((f.folder ? 0040000u : 0100000u) | e.mode) << 16;
        files_.push_back(std::move(f));
        return good_;
    }
    bool write(const uint8_t* data, size_t size) override
    {
        files_.back().crc = crc32(files_.back().crc, data, size);
        while (size) {
            const size_t n = std::min(size, kPiece - piece_->data.size());
            piece_->data.append((const char*)data, n);
            data += n;
            size -= n;
            if (piece_->data.size() == kPiece && !submit())
                return false;
        }
        return true;
    }
    bool end() override { return true; }
    bool finish() override
    {
        if (!submit() || !pool_.finish())
            return false;
        if (all_.packed && !put("", 1)) // the end of the LZMA2 data
            return false;
        std::string header = make_7z_header(files_, all_);
        if (header.size() > 4096) {
            Piece p;
            p.data = std::move(header);
            if (!tool_.lzma2(p))
                return false;
            SevenPacked h;
            h.at = all_.packed;
            h.packed = p.out.size();
            h.unpacked = p.data.size();
            h.dictionary = p.dictionary;
            h.crc = crc32(0, p.data.data(), p.data.size());
            if (!put(p.out.data(), p.out.size()))
                return false;
            header = make_7z_packed_header(h);
        }
        const std::string start = make_7z_start(all_.packed, header);
        return out_((const uint8_t*)header.data(), header.size()) && patch_(0, start.data(), start.size());
    }

private:
    bool put(const char* data, size_t size)
    {
        all_.packed += size;
        return out_((const uint8_t*)data, size);
    }
    bool submit() { return piece_->data.empty() || pool_.add(piece_); }
    bool store(Piece& p)
    {
        all_.unpacked += p.data.size();
        all_.dictionary = std::max(all_.dictionary, p.dictionary);
        return put(p.out.data(), p.out.size() - 1); // without its end
    }

    TarTool& tool_;
    ByteSink out_;
    ZipWriter::Patch patch_;
    std::vector<SevenFile> files_;
    SevenPacked all_;
    std::unique_ptr<Piece> piece_{new Piece};
    bool good_;
    Pool pool_;
};

// ---- What every entry goes through ----

class Flow {
public:
    Flow(const Job& job, uint64_t input_size) : job_(job), input_size_(input_size) {}

    Target* target = nullptr;
    Table* list = nullptr; // when it is only a list
    bool packed_known = false;
    std::wstring error;
    uint64_t room = UINT64_MAX; // what the output can take from the disk
    uint64_t written = 0;
    bool extra = false; // something came after the end of the data

    bool fail(const wchar_t* text)
    {
        if (error.empty())
            error = text;
        return false;
    }
    bool fail(const std::wstring& text) { return fail(text.c_str()); }
    bool damaged() { return fail(L"The file is damaged or incomplete"); }
    bool too_many() { return fail(L"The file has more than 1,000,000 files inside, so it was not opened"); }

    // A small file can be made to give terabytes.
    bool expands(uint64_t to)
    {
        if (to > 8ull << 30 && to / 200 > input_size_)
            return fail(L"The file expands to more than 200 times its size, so it was not converted. Files like this are made to fill the disk");
        return true;
    }
    bool begin(ArchiveEntry& e)
    {
        skip_ = true;
        if (++count_ > kMostEntries)
            return too_many();
        if (job_.cancelled())
            return false;
        // The names of a small file can expand to gigabytes.
        memory_ += e.name.size();
        if (memory_ > 512 << 20 || std::count_if(e.name.begin(), e.name.end(), [](char c) { return c == '/' || c == '\\'; }) > 255)
            return fail(L"The names inside are too long or have too many folders one inside another, so the file was not converted");
        if (list) {
            add_row(e);
            return true;
        }
        if (e.kind == ArchiveEntry::Link || e.kind == ArchiveEntry::Other) {
            (e.kind == ArchiveEntry::Link ? links_ : others_)++;
            return true;
        }
        const bool folder = e.kind == ArchiveEntry::Folder;
        std::string name = safe_entry_name(e.name, &renamed_);
        if (name.empty()) {
            if (folder)
                return true; // "./"
            name = "unnamed";
            renamed_ = true;
        }
        if (name.size() > 32000)
            return damaged();
        e.name = free_name(name, folder);
        if (e.name.empty())
            return true; // a folder that is already there
        programs_ = programs_ || (!folder && e.mode & 0111);
        skip_ = false;
        return target->begin(e);
    }
    bool data(const uint8_t* p, size_t n) { return !job_.cancelled() && (skip_ || target->write(p, n)); }
    bool end() { return skip_ || target->end(); }

    void notes(Result* r) const
    {
        if (links_)
            r->note(L"Links skipped: " + number(links_) + L". They can point outside the archive");
        if (others_)
            r->note(L"Special files skipped (devices, sparse files and the like): " + number(others_));
        if (renamed_)
            r->note(L"Some names were not safe or not valid in Windows, so they were changed");
        if (repeated_)
            r->note(L"Some names were repeated, so a number was added to keep all the files");
        if (programs_ && job_.to == Fmt::Zip && job_.from != Fmt::Zip)
            r->note(L"Unix permissions and owners were not kept");
    }

private:
    // Something that a terminal obeys, that breaks the line or that reverses the text.
    static std::string visible(const std::string& name)
    {
        std::string out;
        for (const char *p = name.data(), *end = p + name.size(); p < end;) {
            const uint32_t c = next_utf8(p, end);
            if (c < 32 || (c >= 127 && c < 160) || (c >= 0x202A && c <= 0x202E) || (c >= 0x2066 && c <= 0x2069)) {
                char s[16];
                snprintf(s, sizeof s, "\\u%04X", c);
                out += s;
            } else {
                append_utf8(out, c);
            }
        }
        return out;
    }
    static std::wstring number(size_t n) { return std::to_wstring(n); }

    // Windows does not tell "A.txt" from "a.txt".
    static std::string fold(const std::string& s)
    {
        std::string out = s;
        for (char& c : out) {
            if (c & 0x80) {
                std::wstring w = widen(s);
                CharLowerBuffW(&w[0], (DWORD)w.size());
                return narrow(w);
            }
            c = c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
        }
        return out;
    }

    struct Name {
        uint32_t id = 0;
        bool folder = false;
        bool written = false;
        uint32_t next = 1; // number to try for the next file with this name
    };

    // Finds a name that is free inside a folder, and adds it to the path. Each name is kept only
    // once, with the number of its folder: with whole paths, a small file could fill the memory.
    Name& place(uint32_t parent, std::string part, bool folder, std::string& path)
    {
        const auto key = [&](const std::string& name) { return std::string((const char*)&parent, sizeof parent) + fold(name); };
        const auto add = [&](const std::string& name) -> Name* {
            const auto at = names_.emplace(key(name), Name());
            Name& n = at.first->second;
            if (at.second) {
                n.id = (uint32_t)names_.size();
                n.folder = folder;
                memory_ += name.size() + 150;
            }
            return at.second || (folder && n.folder) ? &n : nullptr;
        };
        Name* n = add(part);
        if (!n) {
            repeated_ = true;
            Name& first = names_[key(part)];
            const size_t dot = folder ? std::string::npos : part.rfind('.');
            const size_t cut = dot && dot != std::string::npos ? dot : part.size();
            std::string other;
            for (; !n; first.next++) {
                other = part.substr(0, cut) + " (" + std::to_string(first.next) + ")" + part.substr(cut);
                n = add(other);
            }
            // The folder stays the same for everything that goes inside.
            first.next -= folder;
            part = other;
        }
        path += (path.empty() ? "" : "/") + part;
        return *n;
    }
    std::string free_name(const std::string& name, bool folder)
    {
        const size_t slash = name.rfind('/');
        const std::string parent = slash == std::string::npos ? std::string() : name.substr(0, slash);
        if (parent != parent_) {
            parent_ = parent;
            placed_.clear();
            parent_id_ = 0;
            for (size_t at = 0; at < parent.size();) {
                const size_t end = std::min(parent.find('/', at), parent.size());
                parent_id_ = place(parent_id_, parent.substr(at, end - at), true, placed_).id;
                at = end + 1;
            }
        }
        std::string out = placed_;
        Name& n = place(parent_id_, name.substr(slash + 1), folder, out);
        // A folder that only had files until now has not been written.
        if (folder && n.written)
            out.clear();
        n.written = true;
        return out;
    }

    void add_row(const ArchiveEntry& e)
    {
        Sheet& s = list->sheets[0];
        const auto text = [&](CellType type, const std::string& t) { s.cells.push_back(list->make(type, t)); };
        s.row_start.push_back(s.cells.size());
        const SYSTEMTIME t = to_local(e.time);
        char date[48];
        snprintf(date, sizeof date, "%04u-%02u-%02uT%02u:%02u:%02u", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
        const bool file = e.kind == ArchiveEntry::File;
        // Only some formats end the name of a folder with a slash.
        text(CellType::Text, visible(e.name.size() > 1 && e.name.back() == '/' ? e.name.substr(0, e.name.size() - 1) : e.name));
        text(file ? CellType::Number : CellType::Empty, file ? std::to_string(e.size) : "");
        if (packed_known)
            text(file ? CellType::Number : CellType::Empty, file ? std::to_string(e.packed) : "");
        text(CellType::DateTime, date);
        text(CellType::Text, file ? "file" : e.kind == ArchiveEntry::Folder ? "folder" : e.kind == ArchiveEntry::Link ? "link" : "other");
    }

    const Job& job_;
    uint64_t input_size_;
    size_t count_ = 0, links_ = 0, others_ = 0, memory_ = 0;
    bool skip_ = false, renamed_ = false, repeated_ = false, programs_ = false;
    std::map<std::string, Name> names_;
    std::string parent_, placed_; // the last folder
    uint32_t parent_id_ = 0;
};

} // namespace

// ---- Sources ----

static bool read_zip(const Job& job, const InputFile& in, Flow& flow, Result* result)
{
    ZipReader zip;
    const ZipStatus opened = zip.open([&](uint64_t at, void* to, size_t n) { return !job.cancelled() && in.read_at(at, to, n); }, in.size());
    if (opened != ZipStatus::Ok)
        return flow.fail(zip_error(opened));
    const std::vector<ZipEntry>& entries = zip.entries();
    if (entries.size() > kMostEntries)
        return flow.too_many();

    uint64_t total = 0, done = 0;
    if (!flow.list) {
        // Entries that share their data are the way to make a file that expands without limit.
        std::vector<const ZipEntry*> places;
        for (const ZipEntry& e : entries) {
            if (e.encrypted && !e.link)
                return flow.fail(zip_error(ZipStatus::Encrypted));
            places.push_back(&e);
            total = e.size > UINT64_MAX - total ? UINT64_MAX : total + e.size;
        }
        qsort(places.data(), places.size(), sizeof places[0], [](const void* a, const void* b) {
            const uint64_t x = (*(const ZipEntry* const*)a)->offset, y = (*(const ZipEntry* const*)b)->offset;
            return x < y ? -1 : x > y;
        });
        for (size_t i = 1; i < places.size(); i++)
            if (places[i]->offset < places[i - 1]->offset + 30 + places[i - 1]->packed)
                return flow.fail(L"Some files inside share the same data, which is a trick to fill the disk. The file was not converted");
        if (!flow.expands(total))
            return false;
        if (job.to == Fmt::Tar && total > flow.room) {
            wchar_t need[32], have[32];
            StrFormatByteSizeW((LONGLONG)std::min<uint64_t>(total, INT64_MAX), need, 32);
            StrFormatByteSizeW((LONGLONG)flow.room, have, 32);
            return flow.fail(std::wstring(L"The files inside need ") + need + L" and there is room for " + have + L". Free some space or choose another folder");
        }
    }
    for (const ZipEntry& z : entries) {
        if (!zip.agrees(z))
            result->note(L"The ZIP says two different names for some files. The ones of its index were used, but other programs can show the others");
        ArchiveEntry e;
        e.name = z.name;
        e.size = z.size;
        e.packed = z.packed;
        e.time = from_zip_time(z.time);
        e.kind = z.link ? ArchiveEntry::Link : z.folder ? ArchiveEntry::Folder : ArchiveEntry::File;
        if (z.folder)
            e.mode = 0755;
        if (!flow.begin(e))
            return false;
        if (flow.list || e.kind != ArchiveEntry::File)
            continue;
        const ZipStatus s = zip.extract(
            z,
            [&](const uint8_t* d, size_t n) {
                done += n;
                job.report((double)done / (double)total);
                return flow.data(d, n);
            },
            z.size);
        if (s != ZipStatus::Ok)
            return s == ZipStatus::Stopped ? false : flow.fail(zip_error(s));
        if (!flow.end())
            return false;
    }
    return true;
}

// The reader of tar files, already connected to the flow.
static void connect(TarReader& tar, Flow& flow)
{
    tar.on_entry = [&flow](ArchiveEntry& e) { return flow.begin(e); };
    tar.on_data = [&flow](const uint8_t* d, size_t n) { return flow.data(d, n); };
    tar.on_end = [&flow] { return flow.end(); };
}

static bool finish_tar(const TarReader& tar, Flow& flow, Result* result)
{
    if (tar.damaged() || !tar.between())
        return flow.damaged();
    if (!tar.ended())
        result->note(L"The archive has no end mark. If it was cut, some files are missing");
    if (tar.extra)
        result->note(kExtra);
    if (tar.lost_attributes && !flow.list)
        result->note(L"Extended attributes were not kept");
    return true;
}

static bool read_tar(const Job& job, InputFile& in, Flow& flow, Result* result)
{
    TarReader tar;
    connect(tar, flow);
    const std::unique_ptr<uint8_t[]> buf(new uint8_t[1 << 18]);
    uint64_t done = 0;
    while (const size_t n = in.read(buf.get(), 1 << 18)) {
        if (!tar.feed(buf.get(), n))
            return tar.damaged() && flow.damaged();
        done += n;
        job.report((double)done / (double)in.size());
    }
    if (done != in.size())
        return flow.fail(last_error_text());
    return finish_tar(tar, flow, result);
}

// Gives what every member of a gzip file has inside.
static bool gunzip(const Job& job, const InputFile& in, Flow& flow, uint64_t limit, const ByteSink& out, uint32_t* time = nullptr)
{
    uint64_t at = 0;
    for (bool first = true;; first = false) {
        uint8_t h[512];
        if (job.cancelled())
            return false;
        if (!in.read_at(at, h, 10) || h[0] != 0x1F || h[1] != 0x8B) {
            if (first)
                return flow.damaged();
            // Only zeros can come after, to fill a tape.
            for (size_t n; !flow.extra && !job.cancelled() && (n = (size_t)std::min<uint64_t>(sizeof h, in.size() - std::min(at, in.size()))) != 0 && in.read_at(at, h, n); at += n)
                flow.extra = std::count(h, h + n, 0) != (ptrdiff_t)n;
            return true;
        }
        if (h[2] != 8 || h[3] & 0xE0)
            return flow.damaged();
        if (first && time)
            memcpy(time, h + 4, 4);
        at += 10;
        const uint8_t flags = h[3];
        if (flags & 4) {
            if (!in.read_at(at, h, 2))
                return flow.damaged();
            at += 2 + (h[0] | h[1] << 8);
        }
        for (const int text : {8, 16}) // name and comment, that end with a zero
            for (int blocks = 0; flags & text; blocks++) {
                const size_t n = (size_t)std::min<uint64_t>(sizeof h, in.size() - std::min(at, in.size()));
                if (!n || blocks == 128 || !in.read_at(at, h, n)) // 64 KB is already too long
                    return flow.damaged();
                const uint8_t* end = (const uint8_t*)memchr(h, 0, n);
                at += end ? end - h + 1 : n;
                if (end)
                    break;
            }
        at += flags & 2 ? 2 : 0;

        uint64_t used = 0, from = at;
        uint32_t crc = 0, tail[2], size = 0;
        const InflateStatus s = inflate(
            [&](uint8_t* to, size_t n) -> size_t {
                n = (size_t)std::min<uint64_t>(n, at < in.size() ? in.size() - at : 0);
                if (!n || job.cancelled() || !in.read_at(at, to, n))
                    return 0;
                at += n;
                job.report((double)at / (double)in.size());
                return n;
            },
            [&](const uint8_t* d, size_t n) {
                crc = crc32(crc, d, n);
                size += (uint32_t)n;
                limit -= std::min<uint64_t>(limit, n);
                return !job.cancelled() && out(d, n);
            },
            limit, &used);
        if (s == InflateStatus::Stopped)
            return false;
        at = from + used;
        if (s != InflateStatus::Ok || !in.read_at(at, tail, 8) || tail[0] != crc || tail[1] != size)
            return flow.damaged();
        at += 8;
    }
}

static bool read_tgz(const Job& job, const InputFile& in, Flow& flow, Result* result)
{
    uint8_t start[512];
    size_t got = 0;
    uint32_t time = 0;
    Flow quiet(job, in.size()); // stopping after the start is not an error
    gunzip(job, in, quiet, UINT64_MAX, [&](const uint8_t* d, size_t n) {
        n = std::min(n, sizeof start - got);
        memcpy(start + got, d, n);
        got += n;
        return got < sizeof start;
    }, &time);
    if (!quiet.error.empty())
        return flow.fail(quiet.error);

    uint64_t total = 0;
    // An empty tar is only zeros, but so is the start of many other files.
    if ((got == sizeof start && start[0] && is_tar_header(start)) || format_from_name(job.input) == Fmt::Tgz) {
        TarReader tar;
        connect(tar, flow);
        if (!gunzip(job, in, flow, UINT64_MAX, [&](const uint8_t* d, size_t n) {
                total += n;
                return flow.expands(total) && tar.feed(d, n);
            }))
            return tar.damaged() && flow.damaged();
        return finish_tar(tar, flow, result);
    }

    // Only one compressed file. Its size goes before its data, so it must be counted first.
    const auto count = [&](const uint8_t*, size_t n) {
        total += n;
        return flow.expands(total);
    };
    if (!gunzip(job, in, flow, UINT64_MAX, count))
        return false;
    ArchiveEntry e;
    e.name = narrow(file_stem(job.input));
    e.size = total;
    e.time = time;
    return flow.begin(e) && (flow.list || gunzip(job, in, flow, total, [&](const uint8_t* d, size_t n) { return flow.data(d, n); })) && flow.end();
}

namespace {

// A small 7z or RAR made by us for tar.exe, because its input must be a file. Windows deletes it when
// the last program that uses it closes it, whatever happens.
struct SevenTemp {
    OutputFile name;
    Handle file;
    std::unique_ptr<uint8_t[]> buf;

    bool make(const Job& job, const InputFile& in, uint64_t at, uint64_t size, const std::string& header, Flow& flow)
    {
        const std::string start = make_7z_start(size, header);
        return open(job, flow) && write(start.data(), start.size(), flow) && copy(job, in, at, size, flow) && write(header.data(), header.size(), flow) && rewind();
    }
    bool open(const Job& job, Flow& flow)
    {
        std::wstring error;
        if (!name.open(job.output_dir, L"x", L"tmp", &error, false))
            return flow.fail(error);
        file.h = CreateFileW(long_path(name.temp_path()).c_str(), GENERIC_READ | GENERIC_WRITE | DELETE, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, CREATE_NEW,
                             FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
        return file.h != INVALID_HANDLE_VALUE || flow.fail(last_error_text());
    }
    bool copy(const Job& job, const InputFile& in, uint64_t at, uint64_t size, Flow& flow)
    {
        if (!buf)
            buf.reset(new uint8_t[1 << 20]);
        while (size) {
            const size_t n = (size_t)std::min<uint64_t>(size, 1 << 20);
            if (job.cancelled())
                return false;
            if (!in.read_at(at, buf.get(), n))
                return flow.damaged();
            if (!write(buf.get(), n, flow))
                return false;
            at += n;
            size -= n;
        }
        return true;
    }
    bool rewind()
    {
        const LARGE_INTEGER zero = {};
        return SetFilePointerEx(file.h, zero, nullptr, FILE_BEGIN);
    }
    bool write(const void* data, size_t size, Flow& flow)
    {
        DWORD n = 0;
        return WriteFile(file.h, data, (DWORD)size, &n, nullptr) || flow.fail(last_error_text());
    }
};

} // namespace

// Runs tar.exe over a 7z file and reads the tar that it writes. It decides by itself what the
// file is, so a 7z that is also a tar or an ISO gives something else, and it fills what it could
// not read with zeros without saying it. So nothing is good until it is what the header says.
// The names are numbers when the file has them in the place of the real ones. It leaves out hard
// links, that go to skipped.
static bool read_with_tar(const Job& job, TarTool& tool, HANDLE file, const SevenHeader& h, bool numbers, TarReader& tar, size_t* skipped)
{
    // The header of a 7z that is also a tar can say whatever the tar has inside.
    uint8_t first[512];
    DWORD got = 0;
    const LARGE_INTEGER zero = {};
    if (!ReadFile(file, first, sizeof first, &got, nullptr) || !SetFilePointerEx(file, zero, nullptr, FILE_BEGIN) || (got == sizeof first && is_tar_header(first)))
        return false;
    size_t given = 0;
    uint64_t done = 0;
    uint32_t crc = 0;
    const auto entry = std::move(tar.on_entry);
    const auto data = std::move(tar.on_data);
    const auto end = std::move(tar.on_end);
    tar.on_entry = [&](ArchiveEntry& e) {
        const auto bare = [](const std::string& s) { return s.substr(0, s.size() - (!s.empty() && s.back() == '/')); };
        const auto same_name = [&] { return bare(e.name) == (numbers ? std::to_string(given) : bare(h.files[given].name)); };
        for (; given < h.files.size() && h.files[given].no_kind && !same_name(); given++)
            ++*skipped;
        if (given == h.files.size())
            return false;
        const SevenFile& f = h.files[given];
        // Links come without data.
        const bool good = e.kind == ArchiveEntry::Link || e.kind == ArchiveEntry::Other ? f.special : (e.kind == ArchiveEntry::Folder) == f.folder && e.size == f.size;
        if (!good || !same_name())
            return false;
        given++;
        crc = 0;
        e.name = f.name;
        return entry(e);
    };
    tar.on_data = [&](const uint8_t* d, size_t n) { // never more than the size that was checked
        crc = crc32(crc, d, n);
        done += n;
        job.report((double)done / (double)h.unpacked);
        return data(d, n);
    };
    tar.on_end = [&] { return (!h.files[given - 1].has_crc || h.files[given - 1].crc == crc) && end(); };

    TarTool::Run run;
    if (!tool.start(L"-P -cf - @-", file, h.unpacked, &run))
        return false;
    const std::unique_ptr<uint8_t[]> buf(new uint8_t[1 << 18]);
    while (const size_t n = run.read(buf.get(), 1 << 18))
        if (!tar.feed(buf.get(), n))
            return false;
    for (; given < h.files.size() && h.files[given].no_kind; given++)
        ++*skipped;
    return run.finish() && tar.ended() && !tar.extra && given == h.files.size();
}

static bool read_7z(const Job& job, const InputFile& in, Flow& flow, TarTool& tool, Result* result)
{
    uint8_t first[kSevenStart];
    SevenStart start;
    if (!in.read_at(0, first, sizeof first) || !read_7z_start(first, &start) || start.at > in.size() - kSevenStart || start.size > in.size() - kSevenStart - start.at)
        return flow.damaged();
    if (start.size > 256 << 20)
        return flow.too_many();
    if (!start.size) // an empty file has no header
        return true;
    std::string header((size_t)start.size, 0);
    if (!in.read_at(kSevenStart + start.at, &header[0], header.size()) || crc32(0, header.data(), header.size()) != start.crc)
        return flow.damaged();

    // What tar.exe could not do can be the file or tar.exe.
    const auto blame = [&] { return !flow.error.empty() || job.cancelled() ? false : flow.fail(tool.works() ? L"The file is damaged, or it uses a compression that Windows does not know" : need_text(Need::Tar)); };

    SevenHeader h;
    size_t skipped = 0;
    for (int depth = 0;; depth++) {
        if (!read_7z_header(header, &h))
            return h.too_many ? flow.too_many() : flow.damaged();
        if (h.encrypted)
            return flow.fail(zip_error(ZipStatus::Encrypted));
        const uint64_t all = in.size() - kSevenStart;
        if (h.packed_at > all || h.packed > all - h.packed_at || depth > 4)
            return flow.damaged();
        if (!h.compressed)
            break;
        // The names of many files do not compress so much.
        if (h.unpacked > 256 << 20 || (h.unpacked > 16 << 20 && h.unpacked / 1000 > h.packed))
            return flow.too_many();
        SevenTemp temp;
        if (!temp.make(job, in, kSevenStart + h.packed_at, h.packed, single_7z_header(header, h), flow))
            return false;
        std::string next;
        next.reserve((size_t)h.unpacked);
        TarReader tar;
        tar.on_entry = [](ArchiveEntry&) { return true; };
        tar.on_data = [&next](const uint8_t* d, size_t n) {
            next.append((const char*)d, n);
            return true;
        };
        tar.on_end = [] { return true; };
        if (!read_with_tar(job, tool, temp.file.h, h, false, tar, &skipped))
            return blame();
        header = std::move(next);
    }
    if (h.files.empty())
        return true;
    if (!flow.expands(h.unpacked))
        return false;

    // tar.exe crashes with names that the code page of this Windows does not have. Then it gets
    // a copy, still compressed, with numbers in the place of the names.
    SevenTemp temp;
    Handle direct;
    if (h.plain_names) {
        direct.h = CreateFileW(long_path(job.input).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (direct.h == INVALID_HANDLE_VALUE)
            return flow.fail(last_error_text());
    } else if (!temp.make(job, in, kSevenStart, h.packed_at + h.packed, number_7z_names(header, h), flow)) {
        return false;
    }
    TarReader tar;
    connect(tar, flow);
    if (!read_with_tar(job, tool, h.plain_names ? direct.h : temp.file.h, h, !h.plain_names, tar, &skipped))
        return blame();
    if (skipped)
        result->note(L"Hard links skipped, because Windows cannot read them: " + std::to_wstring(skipped));
    for (const SevenFile& f : h.files)
        if (f.size && !f.has_crc)
            result->note(L"The 7Z has no checksums, so it is not possible to know if it is damaged");
    return finish_tar(tar, flow, result);
}

static uint64_t add_sizes(uint64_t a, uint64_t b) { return a > UINT64_MAX - b ? UINT64_MAX : a + b; }

static bool read_rar(const Job& job, const InputFile& in, Flow& flow, TarTool* tool, Result* result)
{
    RarList l;
    if (!read_rar_list([&in](uint64_t at, void* to, size_t n) { return in.read_at(at, to, n); }, in.size(), &l)) {
        if (l.too_many)
            return flow.too_many();
        if (l.encrypted)
            return flow.fail(zip_error(ZipStatus::Encrypted));
        if (l.part)
            return flow.fail(L"This is one part of a RAR that is in several files. Extract it with the program that made it");
        return l.unknown ? flow.fail(L"This kind of RAR cannot be read") : flow.damaged();
    }
    if (!l.end)
        result->note(L"The archive has no end mark. If it was cut, some files are missing");
    flow.extra = l.extra;

    size_t next = 0, copies = 0;
    const auto put = [&](ArchiveEntry& e) {
        const RarFile& f = l.files[next++];
        e = ArchiveEntry();
        e.name = f.name;
        e.size = f.size;
        e.packed = f.copy ? 0 : f.packed;
        e.time = l.old ? from_zip_time(f.dos) : f.time;
        e.nanos = f.nanos;
        e.mode = f.mode;
        e.kind = f.link ? ArchiveEntry::Link : f.folder ? ArchiveEntry::Folder : ArchiveEntry::File;
        return flow.begin(e);
    };
    // The ones without data, up to the number that is given.
    const auto put_empty = [&](size_t end) {
        ArchiveEntry e;
        while (next < end) {
            if (l.files[next].link && l.files[next].copy && !flow.list) {
                copies++;
                next++;
            } else if (!put(e) || !flow.end()) {
                return false;
            }
        }
        return true;
    };
    if (flow.list)
        return put_empty(l.files.size());

    // tar.exe gets the file as it is, or a copy, still compressed, with only the files that have
    // data and with numbers for names. It crashes with the names that the code page of this
    // Windows does not have.
    SevenHeader h;
    std::vector<size_t> sent;
    uint64_t packed = 0;
    for (size_t i = 0; i < l.files.size(); i++) {
        const RarFile& f = l.files[i];
        if (!l.plain && (f.folder || !f.packed)) {
            if (f.size && !f.link) // they are not the size of nothing
                return flow.damaged();
            continue;
        }
        SevenFile s;
        s.name = f.name;
        s.size = f.folder ? 0 : f.size;
        s.crc = f.crc;
        s.has_crc = f.has_crc && !f.folder;
        s.folder = f.folder;
        h.files.push_back(s);
        h.unpacked = add_sizes(h.unpacked, s.size);
        packed = add_sizes(packed, f.packed);
        sent.push_back(i);
        if (f.size && !f.has_crc && f.hash.empty())
            result->note(L"The RAR has no checksums, so it is not possible to know if it is damaged");
    }
    // Many copies of the same data also fill the disk.
    if (!flow.expands(std::max(h.unpacked, packed)))
        return false;
    if (!sent.empty()) {
        SevenTemp temp;
        Handle direct;
        if (l.plain) {
            direct.h = CreateFileW(long_path(job.input).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
            if (direct.h == INVALID_HANDLE_VALUE)
                return flow.fail(last_error_text());
        } else {
            const auto write = [&](const std::string& s) { return temp.write(s.data(), s.size(), flow); };
            if (!temp.open(job, flow) || !write(rar_start(l)))
                return false;
            for (size_t i = 0; i < sent.size(); i++) {
                const RarFile& f = l.files[sent[i]];
                if (!write(rar_file(l, f, i)) || !temp.copy(job, in, f.at, f.packed, flow))
                    return false;
            }
            if (!write(rar_end(l)) || !temp.rewind())
                return false;
        }
        TarReader tar;
        connect(tar, flow);
        size_t skipped = 0, given = 0;
        tar.on_entry = [&](ArchiveEntry& e) { return put_empty(sent[given++]) && put(e); };
        if (!read_with_tar(job, *tool, l.plain ? direct.h : temp.file.h, h, !l.plain, tar, &skipped))
            return !flow.error.empty() || job.cancelled() ? false : flow.fail(L"The file is damaged, or it uses a compression that the tar.exe of this Windows does not know");
    }
    if (!put_empty(l.files.size()))
        return false;
    if (copies)
        result->note(L"Files skipped, because the RAR only says that they are a copy of another one: " + std::to_wstring(copies));
    return true;
}

// ---- Engine ----

Result engine_archive(const Job& job)
{
    Result r;
    InputFile in;
    if (!in.open(job.input, &r.error))
        return r;
    Flow flow(job, in.size());
    const bool list = format_info(job.to).family != Family::Archive;
    Table table;
    OutputFile out;
    std::unique_ptr<TarTool> tool;
    std::unique_ptr<Target> target;
    if (job.from == Fmt::SevenZ || job.to == Fmt::SevenZ || (job.from == Fmt::Rar && !list)) {
        tool.reset(new TarTool(job));
        if (job.to == Fmt::SevenZ && !tool->works())
            return fail(need_text(Need::Tar));
    }
    if (list) {
        table.sheets.emplace_back();
        Sheet& s = table.sheets[0];
        s.name = "Files";
        s.header = true;
        s.row_start.push_back(0);
        flow.packed_known = job.from == Fmt::Zip || job.from == Fmt::Rar;
        for (const char* title : {"Name", "Size", "Packed", "Date", "Kind"})
            if (flow.packed_known || strcmp(title, "Packed"))
                s.cells.push_back(table.make(CellType::Text, title));
        flow.list = &table;
    } else {
        if (!out.open(job, &r.error))
            return r;
        // Leaves something for the other programs.
        ULARGE_INTEGER free;
        if (GetDiskFreeSpaceExW(long_path(job.output_dir + L"\\").c_str(), &free, nullptr, nullptr))
            flow.room = free.QuadPart - std::min<uint64_t>(free.QuadPart / 10, 1 << 30);
        const ByteSink sink = [&](const uint8_t* d, size_t n) {
            flow.written += n;
            if (flow.written > flow.room)
                return flow.fail(error_text(HRESULT_FROM_WIN32(ERROR_DISK_FULL)));
            return out.write(d, n) || flow.fail(last_error_text());
        };
        const ZipWriter::Patch patch = [&](uint64_t at, const void* d, size_t n) { return out.write_at(at, d, n) || flow.fail(last_error_text()); };
        if (job.to == Fmt::Zip)
            target.reset(new ZipTarget(job, sink, patch));
        else if (job.to == Fmt::SevenZ)
            target.reset(new SevenTarget(*tool, sink, patch));
        else
            target.reset(new TarTarget(job, sink, job.to == Fmt::Tgz));
        flow.target = target.get();
    }

    bool ok = false;
    switch (job.from) {
    case Fmt::Zip: ok = read_zip(job, in, flow, &r); break;
    case Fmt::Tar: ok = read_tar(job, in, flow, &r); break;
    case Fmt::Tgz: ok = read_tgz(job, in, flow, &r); break;
    case Fmt::Rar: ok = read_rar(job, in, flow, tool.get(), &r); break;
    default: ok = read_7z(job, in, flow, *tool, &r); break;
    }
    if (flow.extra)
        r.note(kExtra);
    ok = ok && (list || target->finish());
    if (job.cancelled())
        ok = false;
    if (!ok) {
        if (tool)
            tool->stop();
        r.error = flow.error;
        return job.cancelled() ? stopped() : r;
    }
    if (list) {
        save_table(job, table, &r);
        return r;
    }
    flow.notes(&r);
    out.commit(&r);
    return r;
}
