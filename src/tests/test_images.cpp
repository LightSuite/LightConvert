#include <algorithm>
#include <atomic>
#include <cstring>
#include <new>

#include "deflate.h"
#include "engines.h"
#include "files.h"
#include "image.h"
#include "jpeg_info.h"
#include "routes.h"
#include "test_util.h"
#include "webp.h"

// ---- Memory that runs out ----

// While it is armed, asking for a block of these sizes fails, as when there is no memory left.
static std::atomic<size_t> fail_from{0}, fail_to{0};
static std::atomic<DWORD> fail_not_here{0}; // the thread where it works

void* operator new(size_t size)
{
    void* p = nullptr;
    if (size < fail_from || size >= fail_to || GetCurrentThreadId() == fail_not_here)
        p = malloc(size ? size : 1);
    if (!p)
        throw std::bad_alloc();
    return p;
}
void operator delete(void* p) noexcept { free(p); }
void operator delete(void* p, size_t) noexcept { free(p); }

struct NoMemory {
    NoMemory(size_t from, size_t to, DWORD not_here = 0)
    {
        fail_not_here = not_here;
        fail_to = to;
        fail_from = from;
    }
    ~NoMemory() { fail_to = 0; }
};

// ---- Helpers ----

static bool put(const std::wstring& path, const std::string& data)
{
    const HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    DWORD n = 0;
    const bool ok = h != INVALID_HANDLE_VALUE && WriteFile(h, data.data(), (DWORD)data.size(), &n, nullptr) && n == data.size();
    CloseHandle(h);
    return ok;
}

static std::string get(const std::wstring& path)
{
    Buffer b;
    std::wstring error;
    return read_file(path, &b, &error) ? std::string((const char*)b.data.get(), b.size) : "";
}

static std::string be32(uint32_t v) { return {(char)(v >> 24), (char)(v >> 16), (char)(v >> 8), (char)v}; }
static std::string le32(uint32_t v) { return {(char)v, (char)(v >> 8), (char)(v >> 16), (char)(v >> 24)}; }

static std::string chunk(const std::string& name, const std::string& data)
{
    const std::string s = name + data;
    return be32((uint32_t)data.size()) + s + be32(crc32(0, s.data(), s.size()));
}

// kind: 0 gray, 2 colors. Black, or with noise that does not compress.
static std::string png(uint32_t w, uint32_t h, int bits, int kind, bool noise, const std::string& extra = "", bool lace = false, bool whole = true)
{
    std::string z("\x78\x01", 2), row(((size_t)w * bits * (kind == 2 ? 3 : 1) + 7) / 8 + 1, '\0');
    uint32_t sum = 1, seed = 1;
    Deflater d([&](const uint8_t* p, size_t n) { return z.append((const char*)p, n), true; }, 1);
    for (uint32_t y = 0; y < (whole ? h : 1); y++) {
        for (size_t i = 1; noise && i < row.size(); i++)
            row[i] = (char)((seed = seed * 1103515245 + 12345) >> 16);
        d.write(row.data(), row.size());
        sum = adler32(sum, row.data(), row.size());
    }
    d.finish();
    const std::string head = be32(w) + be32(h) + std::string{(char)bits, (char)kind, 0, 0, (char)lace};
    return "\x89PNG\r\n\x1A\n" + chunk("IHDR", head) + extra + chunk("IDAT", z + be32(sum)) + chunk("IEND", "");
}

static Result run(const std::wstring& input, Fmt from, Fmt to, uint64_t most = 0, const std::atomic<bool>* cancel = nullptr, int quality = 90)
{
    Job job;
    job.options.quality = quality;
    job.input = input;
    job.from = from;
    job.to = to;
    job.output_dir = input + L"-out";
    job.most_output = most;
    job.cancel = cancel;
    return convert(job);
}

static bool noted(const Result& r, const wchar_t* text)
{
    return std::any_of(r.notes.begin(), r.notes.end(), [&](const std::wstring& n) { return n == text; });
}

// Milliseconds between Stop and the end, or -1 when it ended before.
static int stop_time(const std::wstring& input, Fmt from, Fmt to, int after, int quality = 90)
{
    struct Stop {
        std::atomic<bool> stop{false};
        int after;
        ULONGLONG at = 0;
    } s;
    s.after = after;
    const HANDLE h = CreateThread(nullptr, 0, [](void* p) -> DWORD {
        Stop& s = *static_cast<Stop*>(p);
        Sleep((DWORD)s.after);
        s.at = GetTickCount64();
        s.stop = true;
        return 0;
    }, &s, 0, nullptr);
    const Result r = run(input, from, to, 0, &s.stop, quality);
    const ULONGLONG end = GetTickCount64();
    WaitForSingleObject(h, INFINITE);
    CloseHandle(h);
    return r.ok ? -1 : (int)(end - s.at);
}

// ---- Tests ----

TEST_GROUP(png_without_memory)
{
    const std::wstring file = test_folder() + L"\\a.png";
    CHECK(put(file, png(1500, 1500, 8, 2, true)));
    for (const DWORD here : {(DWORD)0, GetCurrentThreadId()}) { // in all the threads, and only in the others
        const NoMemory none(300000, 4 << 20, here);
        const Result r = run(file, Fmt::Png, Fmt::Png);
        CHECK_MSG(!r.ok && !r.error.empty() && r.files.empty(), std::to_string(here));
    }
    CHECK(run(file, Fmt::Png, Fmt::Png).ok);
}

TEST_GROUP(svg_without_memory)
{
    // The outline of the letters grows inside of a call from DirectWrite.
    const std::wstring file = test_folder() + L"\\a.svg";
    CHECK(put(file, "<svg xmlns='http://www.w3.org/2000/svg'><text>" + std::string(490, '@') + "</text></svg>"));
    {
        const NoMemory none(65536, 1 << 30);
        CHECK(!run(file, Fmt::Svg, Fmt::Png).ok);
    }
    CHECK(run(file, Fmt::Svg, Fmt::Png).ok);
}

TEST_GROUP(slow_svg)
{
    // A line that crosses itself everywhere, 2000 times: it keeps Direct2D busy for half a minute.
    std::string line = "M0 0", copies;
    for (int i = 0; i < 5000; i++)
        line += "L" + std::to_string(i * 919 % 1000) + " " + std::to_string(i % 2 * 1000);
    for (int i = 0; i < 2000; i++)
        copies += "<use href='#p'/>";
    const std::wstring file = test_folder() + L"\\a.svg";
    CHECK(put(file, "<svg xmlns='http://www.w3.org/2000/svg' width='1000' height='1000'><defs><path id='p' d='" + line + "'/></defs>" + copies + "</svg>"));
    const int ms = stop_time(file, Fmt::Svg, Fmt::Png, 300);
    CHECK_MSG(ms >= 0 && ms < 500, std::to_string(ms));

    // Drawn by the other process, a picture is the same.
    const std::string shape = "<path fill='red' d='M10 10L90 10L90 60Z'/>", twice = "<g id='a'/><g id='a'/><use href='#a'/>";
    CHECK(put(file, "<svg xmlns='http://www.w3.org/2000/svg' width='100' height='80'>" + shape + "</svg>"));
    const Result here = run(file, Fmt::Svg, Fmt::Png);
    CHECK(put(file + L"2", "<svg xmlns='http://www.w3.org/2000/svg' width='100' height='80'>" + shape + twice + "</svg>"));
    const Result there = run(file + L"2", Fmt::Svg, Fmt::Png);
    CHECK(here.ok && there.ok && get(here.files[0]) == get(there.files[0]));
}

TEST_GROUP(picture_limits)
{
    const std::wstring dir = test_folder();
    const std::wstring small = dir + L"\\small.png", noise = dir + L"\\noise.png", svg = dir + L"\\a.svg";
    CHECK(put(small, png(4000, 4000, 1, 0, false)) && put(noise, png(1000, 1000, 8, 2, true)));
    CHECK(put(svg, "<svg xmlns='http://www.w3.org/2000/svg' width='900' height='900'><circle cx='450' cy='450' r='400'/></svg>"));
    const struct { std::wstring file; Fmt from, to; uint64_t most; } cases[] = {
        {small, Fmt::Png, Fmt::Bmp, 1 << 20}, {noise, Fmt::Png, Fmt::Tiff, 1 << 20}, {noise, Fmt::Png, Fmt::Png, 1 << 20}, {noise, Fmt::Png, Fmt::Pdf, 1 << 20}, {svg, Fmt::Svg, Fmt::Png, 1000}, {svg, Fmt::Svg, Fmt::Pdf, 1000},
    };
    for (const auto& c : cases) {
        const Result r = run(c.file, c.from, c.to, c.most);
        CHECK_MSG(!r.ok && r.too_big && r.files.empty(), narrow(file_name(c.file)) + " " + narrow(format_info(c.to).ext) + " " + narrow(r.error));
        CHECK(run(c.file, c.from, c.to, 100 << 20).ok);
    }

    // Too wide, and too big to stop in the middle of it.
    const std::wstring wide = dir + L"\\wide.bmp", lace = dir + L"\\lace.png";
    CHECK(put(wide, "BM" + le32(62 + 250000) + le32(0) + le32(62) + le32(40) + le32(2000000) + le32(1) + std::string("\1\0\1\0", 4) + std::string(24, '\0') + le32(0) + le32(0xFFFFFF) + std::string(250000, '\0')));
    CHECK(put(lace, png(10001, 10000, 8, 2, false, "", true, false)));
    CHECK(run(wide, Fmt::Bmp, Fmt::Png).error.find(L"1000000 pixels") != std::wstring::npos);
    CHECK(run(lace, Fmt::Png, Fmt::Jpg).error.find(L"interlaced") != std::wstring::npos);
    std::wstring error;
    CHECK(!too_many_pages(kMostPages, &error) && error.empty() && too_many_pages(kMostPages + 1, &error) && !error.empty());

    // A file of 70 KB with 529 megapixels. The BMP has its last row first.
    const std::wstring huge = dir + L"\\huge.png";
    CHECK(put(huge, png(23000, 23000, 1, 0, false)));
    for (const Fmt to : {Fmt::Jpg, Fmt::Gif, Fmt::Bmp}) {
        const int ms = stop_time(huge, Fmt::Png, to, to == Fmt::Bmp ? 20 : 100);
        CHECK_MSG(ms >= 0 && ms < 300, std::to_string(ms));
    }
}

TEST_GROUP(png_of_many_parts)
{
    std::string parts;
    for (int i = 0; i < 100000; i++)
        parts += std::string("\0\0\0\0tEXt\x37\x1D\x57\x2A", 12);
    const std::wstring file = test_folder() + L"\\a.png";
    CHECK(put(file, png(16, 16, 8, 2, false, parts)));
    IO_COUNTERS before{}, after{};
    GetProcessIoCounters(GetCurrentProcess(), &before);
    CHECK(run(file, Fmt::Png, Fmt::Bmp).ok);
    GetProcessIoCounters(GetCurrentProcess(), &after);
    CHECK_MSG(after.ReadOperationCount - before.ReadOperationCount < 1000, std::to_string(after.ReadOperationCount - before.ReadOperationCount));
}

TEST_GROUP(damaged_pictures)
{
    const std::wstring dir = test_folder(), file = dir + L"\\a.png";
    const std::string whole = png(400, 400, 8, 2, true);
    CHECK(put(file, whole));
    const Result gif = run(file, Fmt::Png, Fmt::Gif), jpg = run(file, Fmt::Png, Fmt::Jpg);
    CHECK(gif.ok && jpg.ok && !noted(gif, kCutPicture) && !noted(jpg, kCutPicture));
    const std::string g = gif.ok ? get(gif.files[0]) : "", j = jpg.ok ? get(jpg.files[0]) : "";
    const auto damaged = [&](const std::string& data, Fmt format) {
        const std::wstring path = dir + L"\\b." + format_info(format).ext;
        const Result r = put(path, data) ? run(path, format, Fmt::Bmp) : Result();
        CHECK_MSG(r.ok, narrow(r.error));
        return noted(r, kCutPicture);
    };
    std::string changed = whole;
    changed[whole.size() - 200] ^= 1;
    CHECK(!damaged(whole, Fmt::Png) && damaged(changed, Fmt::Png));
    CHECK(!damaged(g, Fmt::Gif) && damaged(g.substr(0, g.size() / 2), Fmt::Gif));
    CHECK(!damaged(j, Fmt::Jpg) && damaged(j.substr(0, j.size() / 2), Fmt::Jpg));
    // The end is there, but not the middle.
    CHECK(damaged(j.substr(0, j.size() / 2) + j.substr(j.size() / 2 + 3000), Fmt::Jpg));
    const auto bad = [](const std::string& s) { return jpeg_damaged(reinterpret_cast<const uint8_t*>(s.data()), s.size()); };
    CHECK(!bad(j) && bad(j.substr(0, j.size() - 2)));
}

TEST_GROUP(errors_of_pictures)
{
    // What Windows says of damaged pictures, with its extensions installed: no codes for the person.
    for (const unsigned long hr : {0x80004003ul, 0x80004005ul, 0x8007000Eul, 0x88982F51ul, 0x88982F60ul, 0xC00D36BEul, 0xC00D36CBul}) {
        const std::wstring text = error_text((HRESULT)hr);
        CHECK_MSG(text.find(L"damaged") != std::wstring::npos && text.find(L"0x") == std::wstring::npos, narrow(text));
    }
    const std::wstring dir = test_folder(), file = dir + L"\\a.png", photo = dir + L"\\b.webp";
    CHECK(put(file, png(64, 48, 8, 2, true)));
    const Result r = run(file, Fmt::Png, Fmt::Webp);
    const std::string w = r.ok ? get(r.files[0]) : "";
    CHECK(w.size() > 60 && put(photo, w.substr(0, 40)));
    const Result cut = run(photo, Fmt::Webp, Fmt::Png);
    CHECK_MSG(!cut.ok && cut.files.empty() && (cut.error == L"The file is damaged or incomplete" || cut.error == need_text(Need::Webp)), narrow(cut.error));
}

TEST_GROUP(empty_files)
{
    const std::wstring dir = test_folder();
    for (int i = 1; i < (int)Fmt::Count; i++) {
        const FormatInfo& f = format_info((Fmt)i);
        const std::wstring path = dir + L"\\a." + f.ext;
        CHECK(put(path, "") && detect_file(path) == f.id);
        const bool text = f.id == Fmt::Txt || f.id == Fmt::Md || f.id == Fmt::Html || (f.family == Family::Sheet && f.id != Fmt::Xlsx);
        const Result r = run(path, f.id, route_targets(f.id)[0]);
        CHECK_MSG(text || (!r.ok && r.files.empty() && r.error.find(L"is empty") != std::wstring::npos), narrow(path) + " " + narrow(r.error));
    }
}

// 320 x 200 pixels without loss. Windows needs an extension to read it, that not every computer has.
static const char kJxl[] =
    "\377\012\070\006\176\202\110\010\004\001\000\370\000\113\070\101\365\102\355\174\360\375\203\163\022\012\012\106\000\136\120\143"
    "\167\143\320\136\040\010\000\100\162\173\112\172\137\247\133\252\037\131\062\170\247\370\021\060\014\203\030\342\253\026\174\142"
    "\070\267\355\100\343\156\367\044\306\150\000";

TEST_GROUP(jpeg_xl)
{
    const std::wstring file = test_folder() + L"\\a.jxl";
    CHECK(put(file, std::string(kJxl, sizeof(kJxl) - 1)) && detect_file(file) == Fmt::Jxl);
    const Result r = run(file, Fmt::Jxl, Fmt::Bmp);
    const std::string bmp = r.ok ? get(r.files[0]) : "";
    CHECK_MSG(r.ok ? bmp.size() > 320 * 200 * 3 && bmp.substr(18, 8) == std::string("\x40\1\0\0\xC8\0\0\0", 8) : r.error == need_text(Need::Jxl), narrow(r.error));
    CHECK(put(file, std::string(kJxl, 60)));
    const Result cut = run(file, Fmt::Jxl, Fmt::Bmp);
    CHECK_MSG(!cut.ok && cut.files.empty() && (!r.ok || cut.error.find(L"damaged") != std::wstring::npos), narrow(cut.error));
}

TEST_GROUP(photo_in_pdf)
{
    const std::wstring dir = test_folder(), file = dir + L"\\a.png", photo = dir + L"\\photo.jpg";
    CHECK(put(file, png(64, 48, 8, 2, true)));
    const Result r = run(file, Fmt::Png, Fmt::Jpg);
    const std::string j = r.ok ? get(r.files[0]) : "", exif = std::string("Exif\0\0MM\0*\0\0\0\x08\0\x02\x01\x0F\0\x02\0\0\0\x12\0\0\0\x26\x01\x12\0\x03\0\0\0\x01\0\x06\0\0\0\0\0\0", 44) + "camera of a person";
    CHECK(put(photo, j.substr(0, 2) + "\xFF\xE1" + std::string{0, (char)(exif.size() + 2)} + exif + j.substr(2) + "video after it"));
    const Result p = run(photo, Fmt::Jpg, Fmt::Pdf);
    const std::string pdf = p.ok ? get(p.files[0]) : "";
    CHECK(p.ok && pdf.find("Exif") == std::string::npos && pdf.find("camera of") == std::string::npos && pdf.find("video after") == std::string::npos);
    CHECK(noted(p, L"The camera data of the photo is not kept in PDF"));
    CHECK(pdf.find(j.substr(j.size() / 2)) != std::string::npos); // the same pixels, not compressed again
    const Result plain = run(r.files[0], Fmt::Jpg, Fmt::Pdf);
    CHECK(plain.ok && plain.notes.empty());
}

TEST_GROUP(plain_dds)
{
    const std::wstring dir = test_folder();
    const auto dds = [](uint32_t kind, uint32_t code, uint32_t bits, uint32_t r, uint32_t g, uint32_t b, uint32_t a, const std::string& data) {
        return "DDS " + le32(124) + le32(0x100F) + le32(2) + le32(3) + le32(0) + std::string(52, '\0') + le32(32) + le32(kind) + le32(code) + le32(bits) + le32(r) + le32(g) + le32(b) + le32(a) + le32(0x1000) + std::string(16, '\0') + data;
    };
    std::string rgb, rgba;
    for (int i = 0; i < 6; i++) { // 3 x 2
        rgb += {(char)(i * 9), (char)(i * 20), (char)(i * 40)};
        rgba += {(char)(i * 40), (char)(i * 20), (char)(i * 9), (char)(i * 50)};
    }
    const auto pixels = [&](const std::string& data, bool alpha) {
        ImageFile f;
        Picture p;
        std::wstring error;
        uint8_t out[24] = {};
        CHECK(put(dir + L"\\a.dds", data));
        const bool ok = f.open(dir + L"\\a.dds", Fmt::Dds, &error) && f.load(0, 0, false, &p, &error) && p.width == 3 && p.height == 2 && p.alpha == alpha && SUCCEEDED(p.pixels->CopyPixels(nullptr, alpha ? 12 : 9, alpha ? 24 : 18, out));
        CHECK_MSG(ok, narrow(error) + " " + std::to_string(p.width) + " " + std::to_string(p.height) + " " + std::to_string(p.alpha));
        return std::string((char*)out, alpha ? 24 : 18);
    };
    CHECK(pixels(dds(0x40, 0, 24, 0xFF0000, 0xFF00, 0xFF, 0, rgb), false) == rgb);
    std::string bgra = rgba;
    for (size_t i = 0; i < bgra.size(); i += 4)
        std::swap(bgra[i], bgra[i + 2]);
    CHECK(pixels(dds(0x41, 0, 32, 0xFF, 0xFF00, 0xFF0000, 0xFF000000, rgba), true) == bgra);

    const auto error = [&](const std::string& data) { return put(dir + L"\\b.dds", data) ? run(dir + L"\\b.dds", Fmt::Dds, Fmt::Png).error : L""; };
    const std::wstring gray = error(dds(0x20000, 0, 8, 0xFF, 0, 0, 0, "123456")), cut = error(dds(0x40, 0, 24, 0xFF0000, 0xFF00, 0xFF, 0, "123")), bc7 = error(dds(4, 0x30315844, 0, 0, 0, 0, 0, le32(98) + std::string(100, '\0')));
    CHECK(gray.find(L"This kind of DDS is not supported") == 0 && bc7 == gray && cut.find(L"damaged") != std::wstring::npos);
}

// Circles of soft colors. With alpha, one side fades and a corner is empty.
static Picture painted(int w, int h, bool alpha)
{
    std::vector<uint8_t> px((size_t)w * h * 4);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            uint8_t* p = &px[((size_t)y * w + x) * 4];
            const int d = (x - w / 2) * (x - w / 2) + (y - h / 2) * (y - h / 2);
            p[0] = (uint8_t)(d / 40 % 200);
            p[1] = (uint8_t)(x * 255 / w);
            p[2] = (uint8_t)(255 - y * 255 / h);
            p[3] = !alpha ? 255 : x + y < w / 4 ? 0 : (uint8_t)(255 - x * 200 / w);
        }
    Picture p;
    p.width = w;
    p.height = h;
    p.alpha = alpha;
    wic()->CreateBitmapFromMemory((UINT)w, (UINT)h, GUID_WICPixelFormat32bppBGRA, (UINT)w * 4, (UINT)px.size(), px.data(), reinterpret_cast<IWICBitmap**>(p.pixels.put()));
    return p;
}

TEST_GROUP(webp_pictures)
{
    const std::wstring dir = test_folder();
    std::wstring error;
    int n = 0;
    for (const bool alpha : {false, true})
        for (const int w : {1, 2, 17, 301})
            for (const int quality : {30, 90, 100}) {
                const int h = w == 301 ? 200 : w + 1;
                const Picture p = painted(w, h, alpha);
                const std::wstring file = dir + L"\\" + std::to_wstring(n++) + L".webp";
                Job job;
                job.output_dir = dir;
                job.to = Fmt::Webp;
                job.options.quality = quality;
                CHECK_MSG(encode_picture(p, job, file, &error), narrow(error));
                const std::string data = get(file);
                CHECK(data.size() > 20 && data.compare(0, 4, "RIFF") == 0 && data.compare(8, 7, "WEBPVP8") == 0 && data.compare(4, 4, le32((uint32_t)data.size() - 8)) == 0);
                CHECK(detect_format((const uint8_t*)data.data(), data.size(), data.size(), L"a") == Fmt::Webp);
                ImageFile in;
                Picture q;
                if (!in.open(file, Fmt::Webp, &error)) // this Windows does not have the extension
                    continue;
                CHECK_MSG(in.load(0, 0, false, &q, &error) && q.width == w && q.height == h, narrow(error));
                std::vector<uint8_t> a((size_t)w * h * 4), b(a.size());
                const Com<IWICBitmapSource> s = q.pixels ? to_format(q.pixels.get(), GUID_WICPixelFormat32bppBGRA) : Com<IWICBitmapSource>();
                CHECK(s && SUCCEEDED(s->CopyPixels(nullptr, (UINT)w * 4, (UINT)b.size(), b.data())) && SUCCEEDED(p.pixels->CopyPixels(nullptr, (UINT)w * 4, (UINT)a.size(), a.data())));
                double sum = 0;
                bool same_alpha = true;
                for (size_t i = 0; i < a.size(); i += 4) {
                    same_alpha = same_alpha && a[i + 3] == b[i + 3];
                    for (int c = 0; c < 3 && a[i + 3]; c++) // the color of what is empty does not matter
                        sum += (a[i + c] - b[i + c]) * (a[i + c] - b[i + c]);
                }
                // The whole libwebp gives 61 with quality 90: this picture has lines of one pixel.
                const double error2 = sum / (double)(a.size() / 4 * 3);
                CHECK_MSG(same_alpha && (quality == 100 ? sum == 0 : w < 301 || error2 < (quality == 90 ? 65 : 115)), std::to_string(w) + " " + std::to_string(quality) + " " + std::to_string(error2));
            }

    const std::wstring wide = dir + L"\\wide.png";
    CHECK(put(wide, png(16384, 2, 8, 0, false)));
    Result r = run(wide, Fmt::Png, Fmt::Webp);
    CHECK_MSG(!r.ok && r.error.find(L"16383") != std::wstring::npos && r.files.empty(), narrow(r.error));
    CHECK(put(wide, png(16383, 2, 8, 0, false)));
    r = run(wide, Fmt::Png, Fmt::Webp);
    CHECK_MSG(r.ok && r.files.size() == 1, narrow(r.error));

    const std::wstring noise = dir + L"\\noise.png";
    CHECK(put(noise, png(5000, 5000, 8, 2, true)));
    r = run(noise, Fmt::Png, Fmt::Webp, 1 << 20);
    CHECK(!r.ok && r.too_big && r.files.empty());
    for (const int quality : {90, 100}) {
        const int stopped = stop_time(noise, Fmt::Png, Fmt::Webp, 700, quality);
        CHECK_MSG(stopped >= 0 && stopped < 500, std::to_string(quality) + " " + std::to_string(stopped));
    }
}
