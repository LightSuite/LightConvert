#pragma once

#include <cstdint>
#include <string>
#include <vector>

// Every format LightConvert knows. The order is the order of the table in format.cpp.
enum class Fmt : uint8_t {
    None,
    Png, Jpg, Gif, Bmp, Tiff, Ico, Webp, Svg, Avif, Heic, Dds, Dng, Jxl,
    Pdf, Html, Md, Txt, Docx, Epub,
    Xlsx, Csv, Tsv, Json, Ndjson,
    Mp3, Wav, Flac, Ogg, Opus, M4a, Aac, Wma, Aiff,
    Mp4, Mov, Mkv, Avi, Wmv, ThreeGp,
    Zip, Tar, Tgz, SevenZ, Rar,
    Count
};

enum class Family : uint8_t { None, Image, Document, Sheet, Audio, Video, Archive };

// What this computer needs besides plain Windows.
enum class Need : uint8_t { None, Webp, Heif, Hevc, Av1, Jxl, MediaFoundation, Tar };

struct FormatInfo {
    Fmt id;
    Family family;
    bool read;
    bool write;
    Need read_need;          // Need::None works on every supported Windows
    const wchar_t* ext;      // main extension, used for new files
    const wchar_t* aliases;  // all extensions, separated by spaces
    const wchar_t* name;     // shown to the user
};

const FormatInfo& format_info(Fmt f);
const wchar_t* family_name(Family f);

// Text of the need for the user ("Needs HEIF Image Extensions...").
const wchar_t* need_text(Need n);

// "jpg", ".JPG" or "photo.jpg". Knows "archive.tar.gz".
Fmt format_from_name(const std::wstring& name);

// File name without folder and without its extension ("a.tar.gz" gives "a").
std::wstring file_stem(const std::wstring& path);
std::wstring file_name(const std::wstring& path);
std::wstring file_folder(const std::wstring& path); // without the last slash

// Decides by content first and by extension second. head is the start of the file (64 KB is
// plenty) and total its full size. None when it cannot tell.
Fmt detect_format(const uint8_t* head, size_t size, uint64_t total, const std::wstring& name);
