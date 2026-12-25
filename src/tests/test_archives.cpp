#include <algorithm>

#include <cstring>
#include <map>

#include "archive_path.h"
#include "engines.h"
#include "files.h"
#include "rar.h"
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

// ---- RAR ----

// Made with RAR 7.11: a.txt, dir/empty, dir/ñ 日.txt that is a copy of the first one, and dir.
static const char kRar[] =
    "Rar!\x1A\x07\x01\x00\x33\x92\xB5\xE5\x0A\x01\x05\x06\x00\x05\x01\x01\x80\x80\x00[\xFF\xAE_\x19\x02\x02\x96\x00\x06\xA3\x00 V,vg"
    "W7b\x85\x80\x03\x00\x05\x61.txt\xC7\x8E\x13\x33\x32\xFC\x32J\x8B\x92\x43\x8D \xFFG\xE4\x95\xE2\xBB\x35\x0F\x1F\x7F\xE6k\xA2\x1D"
    "\x02\x02\x80\x00\x06\x80\x00 V,vg\x00\x00\x00\x00\x80\x00\x00\x09\x64ir/empty\xFA\xDD\x1E$+\x02\x03\x0A\x00\x06#"
    " V,vg\x00\x00\x00\x00\x80\x00\x00\x0E\x64ir/\xC3\xB1 \xE6\x97\xA5.txt\x09\x05\x05\x00\x05\x61.txt\xEDY\xBB"
    "\xC6\x11\x02\x02\x00\x03\x00\x10V,vg\x80\x00\x00\x03\x64ir\x1DwVQ\x03\x05\x04\x00";
// In the format before version 5: dir, a.txt, dir/ñ 日.txt and dir/empty.
static const char kOldRar[] =
    "Rar!\x1A\x07\x00\xCF\x90s\x00\x00\x0D\x00\x00\x00\x00\x00\x00\x00n\xAEt\xE0\x80#\x00\x00\x00\x00\x00\x00\x00\x00\x00\x02\x00\x00\x00\x00"
    "@l\x8AZ\x1D\x30\x03\x00\x10\x00\x00\x00\x64ir*\x86t\x00\x80%\x00\x09\x00\x00\x00\x09\x00\x00\x00\x02(2\xD5\xD1@l\x8AZ\x1D"
    "0\x05\x00 \x00\x00\x00\x61.txthello old\x13\xFAt\x00\x82\x46\x00\x06\x00\x00\x00\x06\x00\x00\x00\x02i\x11\x1F"
    "\xB6@l\x8AZ\x1D\x30&\x00 \x00\x00\x00\x64ir\x5C\xA4 _.txt\x00\x00\xAA\x64\x00i\x00r\x00\x5C\x00\xAA\xF1\x00 \x00"
    "\xE5\x65.\x00\xAAt\x00x\x00t\x00secondM\xB5t\x00\x80)\x00\x00\x00\x00\x00\x00\x00\x00\x00\x02\x00\x00\x00\x00@l\x8A"
    "Z\x1D\x30\x09\x00 \x00\x00\x00\x64ir\x5C\x65mpty\xC4={\x00@\x07\x00";

static bool list_rar(const std::string& s, RarList* out)
{
    return read_rar_list([&s](uint64_t at, void* to, size_t n) { return at <= s.size() && n <= s.size() - at && memcpy(to, s.data() + at, n); }, s.size(), out);
}

// Puts again the sums of the headers, up to the first one that is not whole.
static void sum_headers(std::string& s)
{
    const auto at = [&s](size_t i) { return (size_t)(uint8_t)s[i]; };
    for (size_t i = s[6] ? 8 : 7; i + 8 < s.size();) {
        const size_t from = s[6] ? 4 : 2, n = s[6] ? 5 + at(i + 4) : at(i + 5) | at(i + 6) << 8;
        if (n < 7 || n > s.size() - i)
            return;
        const uint32_t sum = crc32(0, s.data() + i + from, n - from);
        for (size_t k = 0; k < from; k++)
            s[i + k] = (char)(sum >> (8 * k));
        // In these files the size of the data is in only one byte.
        i += n + (s[6] ? at(i + 5) == 2 ? at(i + 7 + (at(i + 6) & 1)) & 127 : 0 : at(i + 2) == 0x74 ? at(i + 7) : 0);
    }
}

TEST_GROUP(rar_container)
{
    const std::string good(kRar, sizeof kRar - 1), old(kOldRar, sizeof kOldRar - 1);
    const std::string special = "dir/\xC3\xB1 \xE6\x97\xA5.txt";
    RarList l;
    CHECK(list_rar(good, &l) && !l.old && !l.solid && !l.plain && l.end && !l.extra && l.files.size() == 4);
    if (l.files.size() == 4) {
        const RarFile &a = l.files[0], &empty = l.files[1], &copy = l.files[2], &dir = l.files[3];
        CHECK(a.name == "a.txt" && a.size == 35 && a.packed == 22 && a.has_crc && a.crc == crc32(0, "hello hello hello hello hello hello", 35) && !a.folder && !a.link && !a.copy && a.time);
        CHECK(empty.name == "dir/empty" && !empty.size && !empty.packed && !empty.folder);
        CHECK(copy.name == special && copy.copy && !copy.link && copy.at == a.at && copy.size == a.size && copy.crc == a.crc);
        CHECK(dir.name == "dir" && dir.folder);
    }
    CHECK(list_rar(old, &l) && l.old && !l.plain && l.end && l.files.size() == 4);
    if (l.files.size() == 4)
        CHECK(l.files[0].name == "dir" && l.files[0].folder && l.files[1].name == "a.txt" && l.files[1].size == 9 && l.files[1].packed == 9 && l.files[2].name == special && l.files[3].name == "dir/empty" && l.files[3].dos.date == 0x5A8A);
    CHECK(list_rar(good + "x", &l) && l.extra && list_rar(old + "x", &l) && l.extra);

    // What tar.exe gets is a RAR too.
    for (const std::string& s : {good, old}) {
        CHECK(list_rar(s, &l));
        const RarFile f = l.files[s == old];
        RarList again;
        CHECK(list_rar(rar_start(l) + rar_file(l, f, 12) + s.substr((size_t)f.at, (size_t)f.packed) + rar_end(l), &again) && again.old == l.old && again.plain && again.end && !again.extra && again.files.size() == 1);
        if (again.files.size() == 1)
            CHECK(again.files[0].name == "12" && again.files[0].size == f.size && again.files[0].packed == f.packed && again.files[0].crc == f.crc && again.files[0].method == f.method);
    }

    // One part of many, and passwords.
    std::string s = good;
    s[16] = 1; // flags of the archive
    sum_headers(s);
    CHECK(!list_rar(s, &l) && l.part);
    s = good;
    s[13] = 4; // kind of header
    sum_headers(s);
    CHECK(!list_rar(s, &l) && l.encrypted);
    s = old;
    s[10] = 1;
    sum_headers(s);
    CHECK(!list_rar(s, &l) && l.part);
    s[10] = (char)0x80;
    sum_headers(s);
    CHECK(!list_rar(s, &l) && l.encrypted);

    for (const std::string& from : {good, old}) {
        for (size_t n = 0; n < from.size(); n++)
            CHECK(!list_rar(from.substr(0, n), &l) || !l.end);
        for (size_t i = 7; i < from.size(); i++)
            for (const int v : {0, 1, 0x7F, 0x80, 0xFF}) {
                s = from;
                s[i] = (char)v;
                sum_headers(s);
                if (list_rar(s, &l))
                    for (const RarFile& f : l.files)
                        CHECK(f.at <= s.size() && f.packed <= s.size() - f.at);
            }
    }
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

    // A RAR, and the same one with something wrong in the data. The list needs no tar.exe.
    const std::string rars[] = {std::string(kRar, sizeof kRar - 1), std::string(kOldRar, sizeof kOldRar - 1)};
    const std::string special = "dir/\xC3\xB1 \xE6\x97\xA5.txt", hello = "hello hello hello hello hello hello";
    const Files inside[] = {{{"a.txt", hello}, {special, hello}, {"dir/", ""}, {"dir/empty", ""}}, {{"a.txt", "hello old"}, {special, "second"}, {"dir/", ""}, {"dir/empty", ""}}};
    for (int i = 0; i < 2; i++) {
        const Result r = run(rars[i], Fmt::Rar, Fmt::Zip);
        if (r.ok)
            CHECK(read_zip(made) == inside[i] && r.notes.empty());
        else
            CHECK_MSG(r.error.find(L"tar.exe") != std::wstring::npos, narrow(r.error)); // an old Windows
        std::string bad = rars[i];
        bad[bad.find(i ? "second" : "\x1F\x7F\xE6k") + 1] ^= 1;
        CHECK(!run(bad, Fmt::Rar, Fmt::Zip).ok && run(rars[i], Fmt::Rar, Fmt::Csv).ok);
    }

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
