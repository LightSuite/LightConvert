// LightConvert-tests.exe --fuzz <folder with good files> [seconds] [seed] [media]
// Damages the files in many ways and converts them to everything. The program must never crash,
// hang, or leave something behind when it fails. The same seed does the same again.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <vector>

#include "engines.h"
#include "files.h"
#include "routes.h"
#include "test_util.h"
#include "text.h"
#include "zip.h"

struct Random {
    uint64_t s;
    uint32_t next()
    {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        return (uint32_t)(s >> 16);
    }
    size_t below(size_t n) { return n ? next() % n : 0; }
};

static std::wstring s_input, s_kept;
static uint64_t s_number;
static volatile ULONGLONG s_since;
static char s_what[200];

static void keep(const char* why)
{
    CopyFileW(s_input.c_str(), s_kept.c_str(), FALSE);
    printf("FUZZ_FAILED %s number %llu %s, kept as %s\n", why, (unsigned long long)s_number, s_what, narrow(s_kept).c_str());
    fflush(stdout);
}

static LONG WINAPI on_crash(EXCEPTION_POINTERS* e)
{
    char why[64];
    snprintf(why, sizeof why, "crash %08lX at %p", e->ExceptionRecord->ExceptionCode, (void*)((char*)e->ExceptionRecord->ExceptionAddress - (char*)GetModuleHandleW(nullptr)));
    keep(why);
    TerminateProcess(GetCurrentProcess(), 3);
    return EXCEPTION_EXECUTE_HANDLER;
}

static DWORD WINAPI watch(void*)
{
    for (;; Sleep(500)) {
        const ULONGLONG since = s_since; // once, because the other thread can clear it in between
        if (since && GetTickCount64() - since > 20000) {
            keep("hang");
            TerminateProcess(GetCurrentProcess(), 4);
        }
    }
}

static void damage(std::string& d, Random& r, const std::string& other)
{
    static const char* const words[] = {"4294967295", "-1", "99999999999999999999", "0", "1048577", "&#x110000;", "<", "\"", "]]>", "\\u0000", "[[[[[[[[", "{\"a\":", "\xFF\xFE", "../../", "\0\0\0\0", "%s%n"};
    static const uint32_t numbers[] = {0, 1, 0x7F, 0x80, 0xFF, 0x7FFF, 0xFFFF, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF, 0xFFFFFFFE};
    for (int n = 1 + (int)r.below(8); n--;) {
        const size_t at = r.below(d.size() + 1);
        switch (r.below(8)) {
        case 0:
            if (at < d.size())
                d[at] = (char)(d[at] ^ 1 << r.below(8));
            break;
        case 1:
            if (at < d.size())
                d[at] = (char)r.next();
            break;
        case 2: d.resize(at); break;
        case 3: d.erase(at, r.below(64)); break;
        case 4: d.insert(at, words[r.below(sizeof words / sizeof *words)]); break;
        case 5: {
            const uint32_t v = numbers[r.below(sizeof numbers / sizeof *numbers)];
            const size_t size = (size_t)1 << r.below(3);
            if (at + size <= d.size())
                memcpy(&d[at], &v, size);
            break;
        }
        case 6: { // repeats a part, some times many
            const std::string part = d.substr(at, r.below(200));
            for (size_t k = r.below(r.below(4) ? 3 : 400); k--;)
                d.insert(at, part);
            break;
        }
        default: // a part of another file
            if (!other.empty())
                d.insert(at, other.substr(r.below(other.size()), r.below(400)));
        }
    }
}

// Inside a ZIP the interesting part is what comes out of it.
static bool damage_inside(std::string& d, Random& r, const std::string& other)
{
    ZipReader z;
    if (z.open(d.data(), d.size()) != ZipStatus::Ok || z.entries().empty())
        return false;
    std::string out;
    ZipWriter w([&](const uint8_t* p, size_t n) { out.append((const char*)p, n); return true; },
                [&](uint64_t at, const void* p, size_t n) { memcpy(&out[(size_t)at], p, n); return true; });
    const size_t which = r.below(z.entries().size());
    for (size_t i = 0; i < z.entries().size(); i++) {
        std::string data;
        if (z.extract(z.entries()[i], &data, 64 << 20) != ZipStatus::Ok)
            return false;
        if (i == which && !r.below(12))
            continue; // a part that is missing
        if (i == which || !r.below(6))
            damage(data, r, other);
        w.add(z.entries()[i].name, data, 1);
    }
    w.finish();
    d.swap(out);
    return true;
}

static int count_files(const std::wstring& folder)
{
    WIN32_FIND_DATAW fd;
    const HANDLE h = FindFirstFileW((folder + L"\\*").c_str(), &fd);
    int n = 0;
    if (h == INVALID_HANDLE_VALUE)
        return 0;
    do
        n += lstrcmpW(fd.cFileName, L".") && lstrcmpW(fd.cFileName, L"..");
    while (FindNextFileW(h, &fd));
    FindClose(h);
    return n;
}

int run_fuzz(int argc, char** argv)
{
    const std::wstring folder = argc > 2 ? widen(argv[2]) : L"";
    const int seconds = argc > 3 ? atoi(argv[3]) : 30;
    const uint64_t seed = argc > 4 ? strtoull(argv[4], nullptr, 10) : 1;
    const bool media = argc > 5;
    struct Seed { std::string data; Fmt format; std::wstring ext; std::string name; };
    std::vector<Seed> seeds;
    WIN32_FIND_DATAW fd;
    const HANDLE h = FindFirstFileW((folder + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            const std::wstring path = folder + L"\\" + fd.cFileName;
            Buffer b;
            std::wstring error;
            const Fmt f = detect_file(path);
            const Family family = format_info(f).family;
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || f == Fmt::None || (family == Family::Audio || family == Family::Video) != media || !read_file(path, &b, &error, 4 << 20))
                continue;
            seeds.push_back({std::string((const char*)b.data.get(), b.size), f, format_info(f).ext, narrow(fd.cFileName)});
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    if (seeds.empty()) {
        printf("FUZZ_FAILED no files to start from\n");
        return 1;
    }
    // More memory than this for a small file is a failure too.
    const HANDLE limits = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
    info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_PROCESS_MEMORY;
    info.ProcessMemoryLimit = (SIZE_T)3 << 30;
    SetInformationJobObject(limits, JobObjectExtendedLimitInformation, &info, sizeof info);
    AssignProcessToJobObject(limits, GetCurrentProcess());
    SetUnhandledExceptionFilter(on_crash);
    ULONG stack = 65536; // so it can also tell that the stack ended
    SetThreadStackGuarantee(&stack);
    std::set_terminate([] {
        keep("exception");
        TerminateProcess(GetCurrentProcess(), 5);
    });
    CloseHandle(CreateThread(nullptr, 0, watch, nullptr, 0, nullptr));

    const std::wstring work = test_folder(), out = work + L"\\out";
    make_folder(out);
    const ULONGLONG start = GetTickCount64();
    int done = 0, good = 0;
    for (s_number = seed << 32; GetTickCount64() - start < (ULONGLONG)seconds * 1000; s_number++) {
        Random r{s_number * 0x9E3779B97F4A7C15ull + 1};
        for (int i = 0; i < 4; i++)
            r.next();
        const Seed& s = seeds[r.below(seeds.size())];
        const std::string& other = seeds[r.below(seeds.size())].data;
        std::string data = s.data;
        if (!r.below(3) || !damage_inside(data, r, other))
            damage(data, r, other);
        const std::vector<Fmt> targets = route_targets(s.format);
        if (targets.empty())
            continue;
        Job job;
        job.from = s.format;
        job.to = targets[r.below(targets.size())];
        job.output_dir = out;
        job.input = s_input = work + L"\\input." + s.ext;
        s_kept = folder + L"\\..\\fuzz-" + std::to_wstring(s_number) + L"." + s.ext;
        if (!r.below(4))
            job.options.max_side = 1 + (int)r.below(300);
        snprintf(s_what, sizeof s_what, "from %.80s to %s", s.name.c_str(), narrow(format_info(job.to).ext).c_str());
        if (getenv("FUZZ_TRACE")) {
            printf("%llu %s side %d\n", (unsigned long long)s_number, s_what, job.options.max_side);
            fflush(stdout);
        }
        const HANDLE f = CreateFileW(s_input.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
        DWORD n = 0;
        WriteFile(f, data.data(), (DWORD)data.size(), &n, nullptr);
        CloseHandle(f);
        Buffer seen; // the first time, Windows waits for the antivirus: that is not the time of the conversion
        read_start(s_input, &seen, 1);
        s_since = GetTickCount64();
        const Result result = convert(job);
        s_since = 0;
        if (!HeapValidate(GetProcessHeap(), 0, nullptr)) {
            keep("damaged the memory");
            TerminateProcess(GetCurrentProcess(), 6);
        }
        done++;
        good += result.ok;
        const int left = count_files(out);
        if (result.ok ? left != 1 || result.files.empty() : left != 0 || result.error.empty()) {
            keep(result.ok ? "good without files" : "failed and left files, or without a reason");
            return 1;
        }
        if (left) {
            remove_folder(out);
            make_folder(out);
        }
    }
    printf("FUZZ_OK %d conversions, %d gave a result, from %llu\n", done, good, (unsigned long long)(seed << 32));
    return 0;
}
