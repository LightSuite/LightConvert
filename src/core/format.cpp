#include "format.h"

#include <cstring>
#include <cwchar>

#include "text.h"

static const FormatInfo kFormats[] = {
    {Fmt::None, Family::None, false, false, Need::None, L"", L"", L"Unknown file"},

    {Fmt::Png, Family::Image, true, true, Need::None, L"png", L"png", L"PNG image"},
    {Fmt::Jpg, Family::Image, true, true, Need::None, L"jpg", L"jpg jpeg jpe jfif jps pjpeg mpo", L"JPEG photo"},
    {Fmt::Gif, Family::Image, true, true, Need::None, L"gif", L"gif", L"GIF image"},
    {Fmt::Bmp, Family::Image, true, true, Need::None, L"bmp", L"bmp dib rle", L"Windows bitmap"},
    {Fmt::Tiff, Family::Image, true, true, Need::None, L"tiff", L"tiff tif", L"TIFF image"},
    {Fmt::Ico, Family::Image, true, true, Need::None, L"ico", L"ico", L"Windows icon"},
    {Fmt::Webp, Family::Image, true, true, Need::Webp, L"webp", L"webp", L"WebP image"},
    {Fmt::Svg, Family::Image, true, false, Need::None, L"svg", L"svg", L"SVG drawing"},
    {Fmt::Avif, Family::Image, true, false, Need::Av1, L"avif", L"avif", L"AVIF image"},
    {Fmt::Heic, Family::Image, true, false, Need::Hevc, L"heic", L"heic heif hif", L"HEIC photo"},
    {Fmt::Dds, Family::Image, true, true, Need::None, L"dds", L"dds", L"DirectDraw texture"},
    {Fmt::Dng, Family::Image, true, false, Need::None, L"dng", L"dng", L"Digital negative"},
    {Fmt::Jxl, Family::Image, true, false, Need::Jxl, L"jxl", L"jxl", L"JPEG XL image"},

    {Fmt::Pdf, Family::Document, true, true, Need::None, L"pdf", L"pdf", L"PDF document"},
    {Fmt::Html, Family::Document, true, true, Need::None, L"html", L"html htm xhtml", L"Web page"},
    {Fmt::Md, Family::Document, true, true, Need::None, L"md", L"md markdown mdown mkd", L"Markdown"},
    {Fmt::Txt, Family::Document, true, true, Need::None, L"txt", L"txt text log", L"Plain text"},
    {Fmt::Docx, Family::Document, true, true, Need::None, L"docx", L"docx", L"Word document"},
    {Fmt::Epub, Family::Document, true, false, Need::None, L"epub", L"epub", L"Electronic book"},

    {Fmt::Xlsx, Family::Sheet, true, true, Need::None, L"xlsx", L"xlsx", L"Excel workbook"},
    {Fmt::Csv, Family::Sheet, true, true, Need::None, L"csv", L"csv", L"Comma-separated values"},
    {Fmt::Tsv, Family::Sheet, true, true, Need::None, L"tsv", L"tsv tab", L"Tab-separated values"},
    {Fmt::Json, Family::Sheet, true, true, Need::None, L"json", L"json", L"JSON"},
    {Fmt::Ndjson, Family::Sheet, true, true, Need::None, L"ndjson", L"ndjson jsonl", L"JSON Lines"},

    {Fmt::Mp3, Family::Audio, true, true, Need::MediaFoundation, L"mp3", L"mp3", L"MP3 audio"},
    {Fmt::Wav, Family::Audio, true, true, Need::MediaFoundation, L"wav", L"wav wave bwf rf64", L"WAV audio"},
    {Fmt::Flac, Family::Audio, true, true, Need::MediaFoundation, L"flac", L"flac", L"FLAC audio"},
    {Fmt::Ogg, Family::Audio, true, false, Need::MediaFoundation, L"ogg", L"ogg oga", L"Ogg Vorbis audio"},
    {Fmt::Opus, Family::Audio, true, false, Need::MediaFoundation, L"opus", L"opus", L"Opus audio"},
    {Fmt::M4a, Family::Audio, true, true, Need::MediaFoundation, L"m4a", L"m4a m4b m4r", L"MPEG-4 audio"},
    {Fmt::Aac, Family::Audio, true, false, Need::MediaFoundation, L"aac", L"aac adts", L"AAC audio"},
    {Fmt::Wma, Family::Audio, true, true, Need::MediaFoundation, L"wma", L"wma", L"Windows Media audio"},
    {Fmt::Aiff, Family::Audio, true, false, Need::MediaFoundation, L"aiff", L"aiff aif aifc afc", L"AIFF audio"},

    {Fmt::Mp4, Family::Video, true, true, Need::MediaFoundation, L"mp4", L"mp4 m4v f4v ismv", L"MP4 video"},
    {Fmt::Mov, Family::Video, true, false, Need::MediaFoundation, L"mov", L"mov qt", L"QuickTime movie"},
    {Fmt::Mkv, Family::Video, true, false, Need::MediaFoundation, L"mkv", L"mkv webm", L"Matroska video"},
    {Fmt::Avi, Family::Video, true, false, Need::MediaFoundation, L"avi", L"avi divx xvid", L"AVI video"},
    {Fmt::Wmv, Family::Video, true, true, Need::MediaFoundation, L"wmv", L"wmv asf", L"Windows Media video"},
    {Fmt::ThreeGp, Family::Video, true, false, Need::MediaFoundation, L"3gp", L"3gp 3g2 3gpp", L"3GPP video"},

    {Fmt::Zip, Family::Archive, true, true, Need::None, L"zip", L"zip", L"ZIP archive"},
    {Fmt::Tar, Family::Archive, true, true, Need::None, L"tar", L"tar", L"Tar archive"},
    {Fmt::Tgz, Family::Archive, true, true, Need::None, L"tar.gz", L"tar.gz tgz taz", L"Gzipped tar archive"},
    {Fmt::SevenZ, Family::Archive, true, true, Need::Tar, L"7z", L"7z", L"7-Zip archive"},
    {Fmt::Rar, Family::Archive, true, false, Need::Tar, L"rar", L"rar", L"RAR archive"},
};
static_assert(sizeof(kFormats) / sizeof(kFormats[0]) == (size_t)Fmt::Count, "one row per format");

const FormatInfo& format_info(Fmt f)
{
    return kFormats[f < Fmt::Count ? (size_t)f : 0];
}

const wchar_t* family_name(Family f)
{
    static const wchar_t* const names[] = {L"", L"Images", L"Documents", L"Data", L"Audio", L"Video", L"Archives"};
    return names[(size_t)f];
}

const wchar_t* need_text(Need n)
{
    switch (n) {
    case Need::Webp: return L"Needs WebP Image Extensions from Microsoft Store";
    case Need::Heif: return L"Needs HEIF Image Extensions from Microsoft Store";
    case Need::Hevc: return L"Needs a graphics card that decodes HEVC, or HEIF Image Extensions and HEVC Video Extensions from Microsoft Store";
    case Need::Av1: return L"Needs HEIF Image Extensions and AV1 Video Extension from Microsoft Store";
    case Need::Jxl: return L"Needs JPEG XL Image Extension from Microsoft Store";
    case Need::MediaFoundation: return L"Needs the Media Feature Pack. This Windows edition (N) does not include it";
    case Need::Tar: return L"Needs tar.exe, included in Windows 10 and later";
    default: return L"";
    }
}

static std::wstring lower(std::wstring s)
{
    for (wchar_t& c : s)
        if (c >= L'A' && c <= L'Z')
            c += 32;
    return s;
}

static size_t name_start(const std::wstring& path)
{
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? 0 : slash + 1;
}

static bool ends_with(const std::wstring& s, const wchar_t* tail)
{
    const size_t n = wcslen(tail);
    return s.size() >= n && s.compare(s.size() - n, n, tail) == 0;
}

// Length of the extension without its dot.
static size_t ext_length(const std::wstring& name)
{
    const std::wstring low = lower(name);
    if (low.size() >= 7 && ends_with(low, L".tar.gz"))
        return 6;
    const size_t dot = low.rfind(L'.');
    if (dot == std::wstring::npos)
        return 0;
    // "Report v1.2" and "Mr. Smith" have none.
    bool letter = false;
    for (size_t i = dot + 1; i < low.size(); i++) {
        if (low[i] == L' ')
            return 0;
        letter = letter || low[i] < L'0' || low[i] > L'9';
    }
    return letter ? low.size() - dot - 1 : 0;
}

Fmt format_from_name(const std::wstring& name)
{
    std::wstring ext = lower(name.substr(name_start(name)));
    if (ext.find(L'.') != std::wstring::npos && ext != L"tar.gz")
        ext = ext.substr(ext.size() - ext_length(ext));
    if (ext.empty())
        return Fmt::None;
    for (const FormatInfo& f : kFormats) {
        const wchar_t* a = f.aliases;
        while (*a) {
            const wchar_t* end = wcschr(a, L' ');
            const size_t n = end ? (size_t)(end - a) : wcslen(a);
            if (ext.size() == n && ext.compare(0, n, a, n) == 0)
                return f.id;
            a += n + (end ? 1 : 0);
        }
    }
    return Fmt::None;
}

std::wstring file_name(const std::wstring& path)
{
    return path.substr(name_start(path));
}

std::wstring file_folder(const std::wstring& path)
{
    const size_t at = name_start(path);
    return at ? path.substr(0, at - 1) : std::wstring();
}

std::wstring file_stem(const std::wstring& path)
{
    std::wstring name = file_name(path);
    const size_t n = ext_length(name);
    if (n && n + 1 < name.size())
        name.resize(name.size() - n - 1);
    return name;
}

// ---- Detection by content ----

static bool has(const uint8_t* d, size_t size, size_t at, const char* sig, size_t n)
{
    if (at + n > size)
        return false;
    for (size_t i = 0; i < n; i++)
        if (d[at + i] != (uint8_t)sig[i])
            return false;
    return true;
}
#define HAS(at, sig) has(d, size, at, sig, sizeof(sig) - 1)

static bool contains(const uint8_t* d, size_t size, const char* what, size_t n)
{
    for (size_t i = 0; i + n <= size; i++)
        if (d[i] == (uint8_t)what[0] && has(d, size, i, what, n))
            return true;
    return false;
}
#define CONTAINS(what) contains(d, size, what, sizeof(what) - 1)

static Fmt detect_mp4(const uint8_t* d, size_t size, Fmt by_name)
{
    if (HAS(8, "avif") || HAS(8, "avis"))
        return Fmt::Avif;
    if (HAS(8, "heic") || HAS(8, "heix") || HAS(8, "heim") || HAS(8, "heis") || HAS(8, "hevc") || HAS(8, "mif1") || HAS(8, "msf1"))
        return by_name == Fmt::Avif ? Fmt::Avif : Fmt::Heic;
    if (HAS(8, "M4A ") || HAS(8, "M4B "))
        return Fmt::M4a;
    if (HAS(8, "qt  "))
        return Fmt::Mov;
    if (HAS(8, "3g"))
        return Fmt::ThreeGp;
    return by_name == Fmt::M4a || by_name == Fmt::Mov || by_name == Fmt::ThreeGp ? by_name : Fmt::Mp4;
}

// Does the name of some entry start like this?
static bool zip_has(const uint8_t* d, size_t size, const char* start)
{
    for (size_t i = 0; i + 4 <= size; i++)
        if (d[i] == 'P' && (HAS(i, "PK\3\4") ? has(d, size, i + 30, start, strlen(start)) : HAS(i, "PK\1\2") && has(d, size, i + 46, start, strlen(start))))
            return true;
    return false;
}

// Office files are ZIP files. Their first entries tell what they are.
static Fmt detect_zip(const uint8_t* d, size_t size, Fmt by_name)
{
    // The first entry of a book is a file with what it is, and it must not be compressed.
    if (CONTAINS("application/epub+zip") || (by_name == Fmt::Epub && CONTAINS("META-INF/container.xml")))
        return Fmt::Epub;
    if (zip_has(d, size, "word/"))
        return Fmt::Docx;
    if (zip_has(d, size, "xl/"))
        return Fmt::Xlsx;
    if ((by_name == Fmt::Docx || by_name == Fmt::Xlsx) && CONTAINS("[Content_Types].xml"))
        return by_name;
    return Fmt::Zip;
}

static Fmt detect_text(const uint8_t* d, size_t size, bool complete, Fmt by_name)
{
    const Family family = format_info(by_name).family;
    if (by_name == Fmt::Svg || by_name == Fmt::Html || by_name == Fmt::Md || family == Family::Sheet)
        if (by_name != Fmt::Xlsx && by_name != Fmt::Json)
            return by_name;

    const std::string text = decode_text(d, size, Encoding::Auto, nullptr, !complete);
    size_t at = text.find_first_not_of(" \t\r\n");
    if (at == std::string::npos)
        return Fmt::Txt;
    auto starts = [&](const char* s) {
        size_t i = at;
        for (; *s; s++, i++)
            if (i >= text.size() || (text[i] | 32) != (*s | 32))
                return false;
        return true;
    };
    if (starts("<svg"))
        return Fmt::Svg;
    if (starts("<!doctype html") || starts("<html"))
        return Fmt::Html;
    if (starts("<?xml") || starts("<!--")) {
        if (text.find("<svg") != std::string::npos)
            return Fmt::Svg;
        if (text.find("<html") != std::string::npos)
            return Fmt::Html;
    }
    if (text[at] == '{' || text[at] == '[') {
        // One value per line is JSON Lines.
        const size_t eol = text.find('\n', at);
        if (eol != std::string::npos && text[at] == '{') {
            size_t last = eol;
            while (last > at && (text[last - 1] == '\r' || text[last - 1] == ' '))
                last--;
            const size_t next = text.find_first_not_of(" \t\r\n", eol);
            if (last > at + 1 && text[last - 1] == '}' && next != std::string::npos && text[next] == '{')
                return Fmt::Ndjson;
        }
        if (by_name == Fmt::Json || text[at] == '{' || text.find_first_of("\"]", at + 1) != std::string::npos)
            return by_name == Fmt::Txt && text[at] == '[' ? Fmt::Txt : Fmt::Json;
    }
    if (by_name == Fmt::Json)
        return by_name;
    return Fmt::Txt;
}

Fmt detect_format(const uint8_t* d, size_t size, uint64_t total, const std::wstring& name)
{
    const Fmt by_name = format_from_name(name);
    if (!size)
        return by_name == Fmt::None ? Fmt::Txt : by_name;

    if (HAS(0, "\x89PNG\r\n\x1a\n"))
        return Fmt::Png;
    if (HAS(0, "\xFF\xD8\xFF"))
        return Fmt::Jpg;
    if (HAS(0, "GIF87a") || HAS(0, "GIF89a"))
        return Fmt::Gif;
    if (HAS(0, "II*\0") || HAS(0, "MM\0*") || HAS(0, "II+\0") || HAS(0, "MM\0+"))
        return by_name == Fmt::Dng ? Fmt::Dng : Fmt::Tiff;
    if (HAS(0, "RIFF") || HAS(0, "RF64")) {
        if (HAS(8, "WEBP"))
            return Fmt::Webp;
        if (HAS(8, "WAVE"))
            return Fmt::Wav;
        if (HAS(8, "AVI "))
            return Fmt::Avi;
    }
    // Two bytes are not proof: something else can start with them.
    if (HAS(0, "\0\0\0\x0CJXL \r\n\x87\n") || (by_name == Fmt::Jxl && HAS(0, "\xFF\x0A")))
        return Fmt::Jxl;
    if (HAS(0, "DDS \x7C\0\0\0"))
        return Fmt::Dds;
    if (HAS(0, "\0\0\1\0") && size > 6 && d[4] | d[5])
        return Fmt::Ico;
    if (HAS(0, "BM") && size > 14 && d[6] == 0 && d[7] == 0 && d[8] == 0 && d[9] == 0)
        return Fmt::Bmp;
    // The first box says how long it is. In a text those letters would be over 500 MB.
    const uint32_t box = size >= 8 ? (uint32_t)d[0] << 24 | d[1] << 16 | d[2] << 8 | d[3] : 0;
    const bool real_box = box <= 1 || (box >= 8 && box <= total);
    if (HAS(4, "ftyp"))
        return detect_mp4(d, size, by_name);
    if (real_box && (HAS(4, "moov") || HAS(4, "mdat") || HAS(4, "wide") || HAS(4, "free")))
        return by_name == Fmt::Mp4 ? Fmt::Mp4 : Fmt::Mov;
    if (HAS(0, "\x1A\x45\xDF\xA3"))
        return Fmt::Mkv;
    if (HAS(0, "OggS"))
        return contains(d, size < 512 ? size : 512, "OpusHead", 8) ? Fmt::Opus : Fmt::Ogg;
    if (HAS(0, "fLaC"))
        return Fmt::Flac;
    if (HAS(0, "FORM") && (HAS(8, "AIFF") || HAS(8, "AIFC")))
        return Fmt::Aiff;
    if (HAS(0, "\x30\x26\xB2\x75\x8E\x66\xCF\x11"))
        return CONTAINS("\xC0\xEF\x19\xBC\x4D\x5B\xCF\x11\xA8\xFD\x00\x80\x5F\x5C\x44\x2B") ? Fmt::Wmv : Fmt::Wma;
    if (HAS(0, "PK\3\4") || HAS(0, "PK\5\6"))
        return detect_zip(d, size, by_name);
    if (HAS(0, "7z\xBC\xAF\x27\x1C"))
        return Fmt::SevenZ;
    if (HAS(0, "Rar!\x1A\7"))
        return Fmt::Rar;
    if (HAS(0, "\x1F\x8B"))
        return Fmt::Tgz;
    if (HAS(257, "ustar"))
        return Fmt::Tar;
    if (contains(d, size < 1024 ? size : 1024, "%PDF-", 5))
        return Fmt::Pdf;
    if (HAS(0, "ID3") && size > 4 && d[3] < 10)
        return by_name == Fmt::Aac || by_name == Fmt::Flac ? by_name : Fmt::Mp3;
    if (size > 2 && d[0] == 0xFF && (d[1] & 0xF6) == 0xF0)
        return Fmt::Aac;
    // FF FE is also the mark of UTF-16, and no usual MP3 starts like that.
    if (size > 2 && d[0] == 0xFF && (d[1] & 0xE0) == 0xE0 && (d[1] & 0x06) && (d[1] != 0xFE || by_name == Fmt::Mp3) && (d[2] & 0xF0) != 0xF0 && (d[2] & 0x0C) != 0x0C)
        return Fmt::Mp3;
    if (looks_like_text(d, size))
        return detect_text(d, size, size >= total, by_name);
    // Old tar files have no signature, and some MP3 files start with padding.
    return by_name == Fmt::Tar || by_name == Fmt::Mp3 ? by_name : Fmt::None;
}
