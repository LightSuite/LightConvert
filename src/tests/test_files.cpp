#include "engines.h"
#include "files.h"
#include "queue.h"
#include "test_util.h"

// What must never fail: the files of the user stay as they are, and nothing is left behind.

static bool put(const std::wstring& path, const std::string& text)
{
    const HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr);
    DWORD n = 0;
    const bool good = h != INVALID_HANDLE_VALUE && WriteFile(h, text.data(), (DWORD)text.size(), &n, nullptr);
    CloseHandle(h);
    return good;
}

static std::string get(const std::wstring& path)
{
    Buffer b;
    std::wstring error;
    return read_start(path, &b, 1000) ? std::string((const char*)b.data.get(), b.size) : "(none)";
}

static int count(const std::wstring& folder)
{
    WIN32_FIND_DATAW fd;
    const HANDLE h = FindFirstFileW((folder + L"\\*").c_str(), &fd);
    int n = 0;
    if (h == INVALID_HANDLE_VALUE)
        return -1;
    do
        n += lstrcmpW(fd.cFileName, L".") && lstrcmpW(fd.cFileName, L"..");
    while (FindNextFileW(h, &fd));
    FindClose(h);
    return n;
}

TEST_GROUP(output_file)
{
    const std::wstring dir = test_folder();
    std::wstring error;
    CHECK(put(dir + L"\\a.png", "original"));
    Result r;
    {
        OutputFile f;
        CHECK(f.open(dir, L"a", L"png", &error) && f.write("one", 3) && f.write_at(1, "N", 1) && f.commit(&r));
    }
    CHECK(r.ok && r.files.size() == 1 && r.files[0] != dir + L"\\a.png" && get(r.files[0]) == "oNe");
    CHECK(get(dir + L"\\a.png") == "original" && count(dir) == 2);
    {
        OutputFile f; // not committed
        CHECK(f.open(dir, L"b", L"png", &error) && f.write("lost", 4) && count(dir) == 3);
    }
    CHECK(count(dir) == 2);
}

TEST_GROUP(output_set)
{
    const std::wstring dir = test_folder();
    Job job;
    job.input = dir + L"\\book.pdf";
    job.output_dir = dir;
    job.to = Fmt::Png;
    std::wstring path, error;
    for (int pages = 1; pages <= 2; pages++) {
        Result r;
        OutputSet set(job);
        for (int i = 1; i <= pages; i++)
            CHECK(set.next(L"page " + std::to_wstring(i), &path, &error) && put(path, "page"));
        CHECK(set.commit(&r) && r.ok && (int)r.files.size() == pages);
        for (const std::wstring& f : r.files)
            CHECK(get(f) == "page");
    }
    CHECK(count(dir) == 2 && get(dir + L"\\book.png") == "page" && count(dir + L"\\book") == 2);
    {
        OutputSet set(job); // not committed
        CHECK(set.next(L"page 1", &path, &error) && put(path, "page"));
    }
    CHECK(count(dir) == 2);
}

TEST_GROUP(internet_mark)
{
    const std::wstring dir = test_folder(), mark = L":Zone.Identifier";
    Job job;
    job.input = dir + L"\\a.csv";
    job.output_dir = dir;
    job.from = Fmt::Csv;
    job.to = Fmt::Json;
    CHECK(put(job.input, "a,b\n1,2\n"));
    Result r = convert(job);
    CHECK(r.ok && r.files.size() == 1 && !file_exists(r.files[0] + mark));
    CHECK(put(job.input + mark, "[ZoneTransfer]\r\nZoneId=3\r\nHostUrl=https://example.com/private\r\n"));
    r = convert(job);
    CHECK(r.ok && r.files.size() == 1 && get(r.files[0] + mark) == "[ZoneTransfer]\r\nZoneId=3\r\n");
}

TEST_GROUP(lanes)
{
    CHECK(lane_limit(Lane::Image, 6) == 6 && lane_limit(Lane::Audio, 24) == 24);
    CHECK(lane_limit(Lane::Video, 2) == 1 && lane_limit(Lane::Video, 8) == 2 && lane_limit(Lane::Video, 64) == 4);
    CHECK(lane_of(Fmt::Gif, Fmt::Mp4) == Lane::Video && lane_of(Fmt::Mp4, Fmt::Mp3) == Lane::Audio && lane_of(Fmt::Zip, Fmt::Csv) == Lane::Archive && lane_of(Fmt::Docx, Fmt::Pdf) == Lane::Data);
}

TEST_GROUP(output_limit)
{
    const std::wstring dir = test_folder();
    Job job;
    job.input = dir + L"\\a.csv";
    job.output_dir = dir;
    job.from = Fmt::Csv;
    job.to = Fmt::Json;
    std::string rows, row;
    for (int i = 0; i < 20; i++) {
        rows += (i ? "," : "") + std::string(50, (char)('a' + i));
        row += i ? ",1" : "\n1";
    }
    for (int i = 0; i < 4000; i++)
        rows += row;
    CHECK(put(job.input, rows));
    Result r = convert(job); // the name repeats in each row
    CHECK(r.ok && !r.too_big && file_size(r.files[0]) > 4000000);
    job.most_output = 1 << 20;
    r = convert(job);
    CHECK(!r.ok && r.too_big && r.files.empty() && r.error == L"The result is bigger than 1 MB" && count(dir) == 2);

    // Several files count together.
    OutputCount output;
    job.output = &output;
    OutputFile a, b;
    std::wstring error;
    CHECK(a.open(job, &error) && b.open(job, &error));
    const std::string half(1 << 19, 'x');
    CHECK(a.write(half.data(), half.size()) && b.write(half.data(), half.size()) && !a.write("x", 1) && !b.write("x", 1));
    CHECK(!a.commit(&r) && !b.commit(&r) && output.refused == OutputCount::TooBig);
}

TEST_GROUP(clean_texts)
{
    const std::wstring dir = test_folder();
    Job job;
    job.input = dir + L"\\a.json";
    job.output_dir = dir;
    job.from = Fmt::Json;
    job.to = Fmt::Csv;
    CHECK(put(job.input, "{\"\\u001b[31m\\n\\u202e" + std::string(5000, 'k') + "\":[{\"a\":1}],\"c\":[{\"b\":1}],\"d\":5}"));
    const Result r = convert(job);
    bool good = true;
    for (const std::wstring& n : r.notes)
        for (const wchar_t c : n)
            good = good && c >= 32 && c != 0x202E && n.size() <= 501;
    CHECK(good && r.error.find(L'\n') == std::wstring::npos);
}

TEST_GROUP(place_results)
{
    const std::wstring dir = test_folder(), from = dir + L"\\temp", to = dir + L"\\new\\folder";
    std::wstring error;
    CHECK(make_folder(from));
    for (int i = 0; i < 2; i++) {
        CHECK(put(from + L"\\x.tar.gz", "data"));
        std::vector<std::wstring> files = {from + L"\\x.tar.gz"};
        CHECK(place_result(&files, to, L"photos", &error));
        CHECK(files[0] == to + (i ? L"\\photos (1).tar.gz" : L"\\photos.tar.gz") && get(files[0]) == "data" && count(from) == 0);
    }
    for (int i = 0; i < 2; i++) {
        CHECK(make_folder(from + L"\\set") && put(from + L"\\set\\1.png", "1") && put(from + L"\\set\\2.png", "2"));
        std::vector<std::wstring> files = {from + L"\\set\\1.png", from + L"\\set\\2.png"};
        CHECK(place_result(&files, to, L"pages", &error));
        CHECK(get(files[0]) == "1" && get(files[1]) == "2" && count(from) == 0 && file_folder(files[0]) == file_folder(files[1]));
    }
    CHECK(count(to) == 4);
    std::vector<std::wstring> none = {from + L"\\nothing.png"};
    CHECK(!place_result(&none, to, L"z", &error) && !error.empty() && count(to) == 4);
}
