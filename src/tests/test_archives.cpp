#include <algorithm>

#include <cstring>
#include <map>

#include "archive_path.h"
#include "engines.h"
#include "files.h"
#include "sevenz.h"
#include "tar.h"
#include "test_util.h"
#include "text.h"
#include "zip.h"

static std::string noise(size_t n, uint32_t seed, uint32_t kinds)
{
    std::string s;
    while (n--) {
        seed = seed * 1664525 + 1013904223;
        s += (char)((seed >> 24) % kinds);
    }
    return s;
}

TEST_GROUP(archive_names)
{
    const auto safe = [](const char* name) {
        bool changed = false;
        const std::string out = safe_entry_name(name, &changed);
        return out + (changed ? "!" : "");
    };
    const char* const cases[][2] = {
        {"a/b.txt", "a/b.txt"}, {"./a//b/", "a/b"}, {"/etc/passwd", "etc/passwd!"}, {"C:\\Windows\\x", "Windows/x!"}, {"c:x", "x!"}, {"\\\\server\\share\\x", "server/share/x!"},
        {"../../x", "x!"}, {"a/../../b", "a/b!"}, {"..", "!"}, {".", ""}, {"", ""}, {"a.txt:ads", "a.txt_ads!"}, {"CON", "_CON!"}, {"x/nul.tar.gz", "x/_nul.tar.gz!"},
        {"com1", "_com1!"}, {"COM\xC2\xB2.x", "_COM\xC2\xB2.x!"}, {"COM10", "COM10"}, {"console", "console"}, {"a.", "a_!"}, {"a. .", "a___!"}, {"a\n\x7F" "b", "a__b!"},
        {"\xE2\x80\xAEgpj.exe", "_gpj.exe!"}, {"\xC3\xB1 \xE6\x97\xA5", "\xC3\xB1 \xE6\x97\xA5"}, {"...", "___!"}, {" a", " a"}, {"a?*|<>\"", "a______!"}};
    for (const auto& c : cases)
        CHECK_MSG(safe(c[0]) == c[1], safe(c[0]));
    CHECK(format_from_name(L"tar.gz") == Fmt::Tgz && format_from_name(L".TAR.GZ") == Fmt::Tgz && format_from_name(L"a.gz") == Fmt::None);
}

TEST_GROUP(deflate_joined)
{
    // Text, noise, only one value, nothing and a big one with many blocks.
    const std::string parts[] = {noise(50000, 1, 9), noise(300000, 2, 256), std::string(100000, 'x'), "", "a", noise(700000, 3, 30)};
    std::string all, joined;
    for (const std::string& p : parts) {
        std::string packed;
        Deflater d([&](const uint8_t* b, size_t n) { packed.append((const char*)b, n); return true; });
        CHECK(d.write(p.data(), p.size()) && d.finish_piece());
        joined += packed;
        all += p;
    }
    joined.append("\3\0", 2); // an empty block, the last one
    std::string out;
    uint64_t used = 0;
    CHECK(inflate(joined.data(), joined.size(), [&](const uint8_t* b, size_t n) { out.append((const char*)b, n); return true; }, all.size(), &used) == InflateStatus::Ok);
    CHECK(out == all && used == joined.size());
}

using Files = std::map<std::string, std::string>; // a folder has no data and its name ends in "/"

static bool read_tar(const std::string& data, size_t step, Files* out, bool* ended = nullptr)
{
    TarReader r;
    std::string* now = nullptr;
    r.on_entry = [&](ArchiveEntry& e) {
        now = &(*out)[e.kind == ArchiveEntry::Folder && e.name.back() != '/' ? e.name + "/" : e.name];
        return true;
    };
    r.on_data = [&](const uint8_t* p, size_t n) { now->append((const char*)p, n); return true; };
    r.on_end = [] { return true; };
    for (size_t at = 0; at < data.size(); at += step)
        if (!r.feed((const uint8_t*)data.data() + at, std::min(step, data.size() - at)))
            return false;
    if (ended)
        *ended = r.ended();
    return !r.damaged() && r.between();
}

TEST_GROUP(tar_round_trip)
{
    const Files files = {{"a.txt", "hello"}, {"empty", ""}, {"dir/", ""}, {std::string(100, 'n'), "1"}, {std::string(120, 'p') + "/" + std::string(90, 'q'), "2"}, {std::string(300, 'z'), "3"},
                         {"\xC3\xB1/\xE6\x97\xA5.bin", noise(5000, 4, 256)}, {"512", std::string(512, 'x')}};
    std::string tar;
    TarWriter w([&](const uint8_t* p, size_t n) { tar.append((const char*)p, n); return true; });
    for (const auto& f : files) {
        ArchiveEntry e;
        const bool folder = f.first.back() == '/';
        e.name = folder ? f.first.substr(0, f.first.size() - 1) : f.first;
        e.kind = folder ? ArchiveEntry::Folder : ArchiveEntry::File;
        e.size = f.second.size();
        e.time = f.first == "a.txt" ? -5 : 1700000000;
        CHECK(w.begin(e) && w.write(f.second.data(), f.second.size()) && w.end());
    }
    CHECK(w.finish() && tar.size() % 10240 == 0);
    for (const size_t step : {(size_t)1, (size_t)511, (size_t)4096, tar.size()}) {
        Files back;
        CHECK(read_tar(tar, step, &back) && back == files);
    }
    ArchiveEntry e;
    e.name = "short";
    e.size = 3;
    CHECK(w.begin(e) && !w.write("1234", 4) && w.write("12", 2) && !w.end());

    // Cut anywhere, it never gives more than what was there, and says that it is not complete.
    for (size_t n = 0; n < tar.size(); n += 73) {
        Files back;
        bool ended = false;
        CHECK(!read_tar(tar.substr(0, n), 4096, &back, &ended) || ended || n % 512 == 0);
    }
    for (size_t i = 0; i < tar.size(); i += 7) {
        std::string bad = tar;
        bad[i] = (char)(bad[i] ^ 0x51);
        Files back;
        read_tar(bad, 4096, &back);
    }
}

TEST_GROUP(tar_big_size)
{
    // Over 8 GB the size goes in a pax header, and other programs write it in base 256.
    std::string tar;
    TarWriter w([&](const uint8_t* p, size_t n) { tar.append((const char*)p, n); return true; });
    ArchiveEntry e;
    e.name = "big";
    e.size = 9ull << 30;
    e.nanos = 250000000;
    CHECK(w.begin(e));
    uint64_t size = 0;
    uint32_t nanos = 0;
    const auto read = [&] {
        TarReader r;
        r.on_entry = [&](ArchiveEntry& x) { size = x.size; nanos = x.nanos; return true; };
        return r.feed((const uint8_t*)tar.data(), tar.size());
    };
    CHECK(read() && size == e.size && nanos == e.nanos);
    tar.erase(0, 1024);
    tar[124] = (char)0x80;
    memcpy(&tar[125], "\0\0\0\0\0\0\2\0\0\0\0", 11);
    uint32_t sum = 0;
    memset(&tar[148], ' ', 8);
    for (int i = 0; i < 512; i++)
        sum += (uint8_t)tar[i];
    snprintf(&tar[148], 8, "%06o", sum);
    CHECK(read() && size == 2ull << 32);
}

TEST_GROUP(sevenz_container)
{
    std::vector<SevenFile> files(3);
    files[0].name = "\xE6\x97\xA5.txt";
    files[0].size = 200;
    files[0].crc = 0x12345678;
    files[1].name = "folder";
    files[1].folder = true;
    files[2].name = "b";
    files[2].size = 100000;
    SevenPacked p;
    p.packed = 70000;
    p.unpacked = 100200;
    p.crc = 0x9ABCDEF0;
    const std::string header = make_7z_header(files, p);
    SevenHeader h;
    CHECK(read_7z_header(header, &h) && !h.compressed && !h.plain_names && h.packed == p.packed && h.unpacked == p.unpacked);
    const auto names = [&h] {
        std::string all;
        for (const SevenFile& f : h.files)
            all += f.name + ";";
        return all;
    };
    CHECK(names() == files[0].name + ";folder;b;");
    for (size_t i = 0; i < 3; i++)
        CHECK(h.files[i].size == files[i].size && h.files[i].folder == files[i].folder && !h.files[i].special && h.files[i].has_crc == !files[i].folder && h.files[i].crc == files[i].crc);
    const std::string numbers = number_7z_names(header, h);
    CHECK(read_7z_header(numbers, &h) && h.plain_names && names() == "0;1;2;");

    p.at = 5;
    const std::string packed = make_7z_packed_header(p);
    CHECK(read_7z_header(packed, &h) && h.compressed && h.packed_at == 5 && h.files[0].has_crc && h.files[0].crc == p.crc);
    CHECK(read_7z_header(single_7z_header(packed, h), &h) && h.packed_at == 0 && h.packed == p.packed && names() == "x;" && h.files[0].size == p.unpacked && h.files[0].crc == p.crc);

    SevenStart s;
    const std::string start = make_7z_start(1234, header);
    CHECK(start.size() == kSevenStart && read_7z_start((const uint8_t*)start.data(), &s) && s.at == 1234 && s.size == header.size() && s.crc == crc32(0, header.data(), header.size()));

    for (const std::string& good : {header, packed}) {
        for (size_t n = 0; n + 1 < good.size(); n++) // the last byte is not needed
            CHECK(!read_7z_header(good.substr(0, n), &h));
        for (size_t i = 0; i < good.size(); i++)
            for (const int v : {0, 1, 0x7F, 0x80, 0xFF}) {
                std::string bad = good;
                bad[i] = (char)v;
                if (read_7z_header(bad, &h) && !h.compressed)
                    CHECK(!number_7z_names(bad, h).empty());
            }
    }
}

static Files read_zip(const std::wstring& path)
{
    Files out;
    Buffer b;
    std::wstring error;
    ZipReader z;
    if (read_file(path, &b, &error) && z.open(b.data.get(), b.size) == ZipStatus::Ok)
        for (const ZipEntry& e : z.entries())
            CHECK(z.extract(e, &out[e.name], 1 << 24) == ZipStatus::Ok);
    return out;
}

TEST_GROUP(archive_engine)
{
    const std::wstring folder = test_folder();
    Files files = {{"a.txt", "hello"}, {"empty", ""}, {"dir/", ""}, {"dir/\xC3\xB1 \xE6\x97\xA5.bin", noise(400000, 5, 200)}, {"text", noise(300000, 6, 12)}};
    for (int i = 0; i < 600; i++)
        files["many/" + std::to_string(i)] = noise((size_t)i, (uint32_t)i, 40);
    OutputFile f;
    Result made;
    std::wstring error;
    CHECK(f.open(folder, L"\x65E5", L"zip", &error));
    ZipWriter w([&](const uint8_t* p, size_t n) { return f.write(p, n); }, [&](uint64_t at, const void* p, size_t n) { return f.write_at(at, p, n); });
    for (const auto& x : files)
        CHECK(w.add(x.first, x.second));
    CHECK(w.finish() && f.commit(&made));

    Job job;
    job.input = folder + L"\\\x65E5.zip";
    job.from = Fmt::Zip;
    std::atomic<bool> stop{false};
    job.cancel = &stop;
    int n = 0;
    const auto to = [&](Fmt format) {
        job.to = format;
        job.output_dir = folder + L"\\" + std::to_wstring(n++);
        const Result r = engine_archive(job);
        CHECK_MSG(r.ok && r.notes.empty() && r.files.size() == 1, narrow(r.error));
        if (r.ok) {
            job.input = r.files[0];
            job.from = format;
        }
    };
    to(Fmt::Tgz);
    to(Fmt::Tar);
    // An old Windows has no tar.exe for 7z, and the rest must work the same.
    job.to = Fmt::SevenZ;
    job.output_dir = folder + L"\\7z";
    const Result seven = engine_archive(job);
    if (seven.ok) {
        job.input = seven.files[0];
        job.from = Fmt::SevenZ;
    } else {
        CHECK_MSG(seven.error == need_text(Need::Tar), narrow(seven.error));
    }
    to(Fmt::Zip);
    CHECK(read_zip(job.input) == files);

    // Stopping in the middle leaves nothing.
    job.progress = [&](double p) { stop = p > 0.3; };
    job.to = Fmt::Tgz;
    job.output_dir = folder + L"\\stop";
    const Result r = engine_archive(job);
    CHECK(!r.ok && r.cancelled);
    WIN32_FIND_DATAW fd;
    const HANDLE h = FindFirstFileW((job.output_dir + L"\\*.*").c_str(), &fd);
    int left = 0;
    do
        left += fd.cFileName[0] != L'.';
    while (FindNextFileW(h, &fd));
    FindClose(h);
    CHECK(left == 0);
}

// ---- Hostile files ----

static std::string make_tar(const std::string& name, const std::string& data, uint32_t nanos = 0)
{
    std::string tar;
    TarWriter w([&](const uint8_t* p, size_t n) { tar.append((const char*)p, n); return true; });
    ArchiveEntry e;
    e.name = name;
    e.size = data.size();
    e.nanos = nanos;
    CHECK(w.begin(e) && w.write(data.data(), data.size()) && w.end() && w.finish());
    return tar;
}

static std::string make_gzip(const std::string& data, const std::string& name = "")
{
    std::string s("\x1F\x8B\x08\0\0\0\0\0\0\xFF", 10);
    if (!name.empty()) {
        s[3] = 8;
        s += name + '\0';
    }
    Deflater d([&](const uint8_t* p, size_t n) { s.append((const char*)p, n); return true; });
    CHECK(d.write(data.data(), data.size()) && d.finish());
    const uint32_t tail[2] = {crc32(0, data.data(), data.size()), (uint32_t)data.size()};
    return s.append((const char*)tail, 8);
}

// LZMA2 can also have data without compressing.
static std::string store_lzma2(const std::string& data)
{
    return std::string("\1") + (char)((data.size() - 1) >> 8) + (char)(data.size() - 1) + data + '\0';
}

// With something between the start and the data, that nothing of the 7z points to.
static std::string make_seven(const std::string& data, uint32_t wrong = 0, const std::string& before = "", bool packed_header = false)
{
    std::vector<SevenFile> files(1);
    files[0].name = "a.txt";
    files[0].size = data.size();
    files[0].crc = crc32(0, data.data(), data.size()) ^ (packed_header ? 0 : wrong);
    const std::string body = store_lzma2(data);
    SevenPacked p;
    p.at = before.size();
    p.packed = body.size();
    p.unpacked = data.size();
    std::string header = make_7z_header(files, p), all = before + body;
    if (packed_header) {
        const std::string packed = store_lzma2(header);
        p.at = all.size();
        p.packed = packed.size();
        p.unpacked = header.size();
        p.crc = crc32(0, header.data(), header.size()) ^ wrong;
        all += packed;
        header = make_7z_packed_header(p);
    }
    return make_7z_start(all.size(), header) + all + header;
}

TEST_GROUP(archive_attacks)
{
    const std::wstring folder = test_folder();
    int n = 0;
    std::wstring made;
    const auto run = [&](const std::string& data, Fmt from, Fmt to) {
        Job job;
        job.output_dir = folder + L"\\" + std::to_wstring(n++);
        job.input = job.output_dir + L".dat";
        job.from = from;
        job.to = to;
        const HANDLE h = CreateFileW(job.input.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
        DWORD wrote;
        CHECK(WriteFile(h, data.data(), (DWORD)data.size(), &wrote, nullptr) && wrote == data.size());
        CloseHandle(h);
        const Result r = engine_archive(job);
        made = r.ok ? r.files[0] : L"";
        return r;
    };

    // Names: too many folders one inside another, and what a terminal would obey.
    std::string deep = "f";
    for (int i = 0; i < 255; i++)
        deep = "a/" + deep;
    CHECK(run(make_tar(deep, "x"), Fmt::Tar, Fmt::Zip).ok && read_zip(made) == Files({{deep, "x"}}));
    std::string back = deep;
    std::replace(back.begin(), back.end(), '/', '\\');
    CHECK(run(make_tar(back, "x"), Fmt::Tar, Fmt::Zip).ok && !run(make_tar("a\\" + back, "x"), Fmt::Tar, Fmt::Zip).ok);
    CHECK(!run(make_tar("a/" + deep, "x"), Fmt::Tar, Fmt::Zip).ok && !run(make_gzip(make_tar("a/" + deep, "x")), Fmt::Tgz, Fmt::Csv).ok);
    CHECK(run(make_tar("\x1B[31m\xC2\x9B\xE2\x80\xAE\xC3\xB1", "x"), Fmt::Tar, Fmt::Csv).ok);
    Buffer list;
    CHECK(read_start(made, &list, 4096) && std::string((const char*)list.data.get(), list.size).find("\\u001B[31m\\u009B\\u202E\xC3\xB1,") != std::string::npos);

    // The end of gzip and tar.
    const std::string gzip = make_gzip("hello");
    const auto notes = [&](const std::string& data, Fmt from) {
        const Result r = run(data, from, Fmt::Zip);
        return r.ok ? (int)r.notes.size() : -1;
    };
    CHECK(notes(gzip, Fmt::Tgz) == 0 && notes(gzip + std::string(5000, 0), Fmt::Tgz) == 0 && notes(gzip + gzip, Fmt::Tgz) == 0);
    CHECK(notes(gzip + std::string(5000, 0) + "x", Fmt::Tgz) == 1 && notes(gzip + "\x1F", Fmt::Tgz) == 1);
    CHECK(notes(make_gzip("hello", std::string(60000, 'n')), Fmt::Tgz) == 0 && notes(make_gzip("hello", std::string(70000, 'n')), Fmt::Tgz) == -1);
    const std::string zeros = std::string(2000, 0) + "x";
    CHECK(notes(make_gzip(zeros), Fmt::Tgz) == 0 && read_zip(made).begin()->second == zeros);
    const std::string tar = make_tar("a.txt", "hello");
    CHECK(notes(tar, Fmt::Tar) == 0 && notes(tar + tar, Fmt::Tar) == 1);

    // A ZIP with two names for a file, and a folder that has data.
    std::string zip;
    ZipWriter w([&](const uint8_t* p, size_t size) { zip.append((const char*)p, size); return true; }, [&](uint64_t at, const void* p, size_t size) { zip.replace((size_t)at, size, (const char*)p, size); return true; });
    CHECK(w.add("a.txt", "hello") && w.finish());
    const size_t index = zip.find("PK\1\2");
    CHECK(notes(zip, Fmt::Zip) == 0);
    std::string bad = zip;
    bad[30] = 'b';
    CHECK(notes(bad, Fmt::Zip) == 1 && read_zip(made) == Files({{"a.txt", "hello"}}));
    bad = zip;
    bad[index + 38] = 0x10;
    CHECK(notes(bad, Fmt::Zip) == 0 && read_zip(made) == Files({{"a.txt", "hello"}}));

    // More groups or streams than files can be.
    SevenHeader h;
    CHECK(!read_7z_header(std::string("\1\4\7\13\xE0\x41\x42\x0F", 8) + std::string(1100000, 0), &h) && h.too_many);
    CHECK(!read_7z_header(std::string("\1\4\7\13\1\0\1\0\14\0\0\10\15\xE0\x41\x42\x0F", 17) + std::string(1100000, 0), &h) && h.too_many);

    // 7z: only if this Windows can.
    const std::string good = "benign contents";
    if (!run(make_seven(good), Fmt::SevenZ, Fmt::Zip).ok)
        return;
    CHECK(read_zip(made) == Files({{"a.txt", good}}));
    CHECK(run(make_seven(good, 0, "", true), Fmt::SevenZ, Fmt::Zip).ok && read_zip(made) == Files({{"a.txt", good}}));
    CHECK(!run(make_seven(good, 1), Fmt::SevenZ, Fmt::Zip).ok && !run(make_seven(good, 1, "", true), Fmt::SevenZ, Fmt::Zip).ok && !run(make_seven(good, 1), Fmt::SevenZ, Fmt::Csv).ok);
    // The start of a 7z is also a good name for a tar, and tar.exe prefers the tar. Never, also
    // when the tar has what the 7z says.
    const std::pair<const char*, std::string> others[] = {{"evil.txt", good}, {"a.txt", good + "!"}, {"a.txt", std::string(good.size(), 'x')}, {"a.txt/", ""}, {"a.txt", good}};
    for (const auto& o : others) {
        const std::string other = make_tar(o.first, o.second, 1); // the date makes the first block a pax header
        std::string both = make_seven(good, 0, other.substr(32));
        memset(&both[148], ' ', 8);
        uint32_t sum = 0;
        for (int i = 0; i < 512; i++)
            sum += (uint8_t)both[i];
        snprintf(&both[148], 8, "%06o", sum);
        CHECK(!run(both, Fmt::SevenZ, Fmt::Zip).ok);
    }
}
