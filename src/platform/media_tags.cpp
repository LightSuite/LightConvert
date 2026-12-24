#include "media_mf.h"
#include <algorithm>
#include <shlwapi.h>

#include <propkey.h>
#include <propsys.h>
#include <propvarutil.h>
#include <shlobj.h>

// The titles go through the same code of Windows that shows them in the Explorer: it knows ID3,
// MP4, ASF and FLAC.
using OpenStore = HRESULT(WINAPI*)(PCWSTR, IBindCtx*, GETPROPERTYSTOREFLAGS, REFIID, void**);

static const struct { const PROPERTYKEY* key; std::string Tags::*to; } kKeys[] = {
    {&PKEY_Title, &Tags::title}, {&PKEY_Music_Artist, &Tags::artist}, {&PKEY_Music_AlbumTitle, &Tags::album}, {&PKEY_Music_AlbumArtist, &Tags::album_artist},
    {&PKEY_Music_Genre, &Tags::genre}, {&PKEY_Media_Year, &Tags::year}, {&PKEY_Music_TrackNumber, &Tags::track}, {&PKEY_Comment, &Tags::comment}};

static const size_t kMaxCover = 16 << 20;

static Com<IPropertyStore> open_store(const std::wstring& path, bool write)
{
    Com<IPropertyStore> s;
    const auto open = system_function_as<OpenStore>(L"shell32.dll", "SHGetPropertyStoreFromParsingName");
    // The Shell only understands whole paths with backslashes.
    wchar_t full[MAX_PATH];
    const DWORD n = GetFullPathNameW(path.c_str(), MAX_PATH, full, nullptr);
    if (open && n && n < MAX_PATH)
        open(full, nullptr, write ? GPS_READWRITE : GPS_DEFAULT, __uuidof(IPropertyStore), s.put_void());
    return s;
}

Tags read_tags(const Job& job, Result* r)
{
    Tags t;
    const Com<IPropertyStore> s = open_store(job.input, false);
    if (!s) {
        if (job.input.size() >= MAX_PATH)
            r->note(L"The title, artist and cover were not read: the path of the file is too long for Windows");
        return t;
    }
    for (const auto& k : kKeys) {
        PROPVARIANT v;
        PropVariantInit(&v);
        if (SUCCEEDED(s->GetValue(*k.key, &v)) && v.vt != VT_EMPTY) {
            if (v.vt == VT_UI4)
                t.*k.to = std::to_string(v.ulVal);
            else if (v.vt == VT_LPWSTR && v.pwszVal)
                t.*k.to = narrow(v.pwszVal);
            else if (v.vt == (VT_VECTOR | VT_LPWSTR))
                for (ULONG i = 0; i < v.calpwstr.cElems; i++)
                    t.*k.to += (i ? "; " : "") + narrow(v.calpwstr.pElems[i]);
        }
        PropVariantClear(&v);
    }
    PROPVARIANT v;
    PropVariantInit(&v);
    if (SUCCEEDED(s->GetValue(PKEY_ThumbnailStream, &v)) && v.vt == VT_STREAM && v.pStream) {
        char piece[16384];
        ULONG n = 0;
        while (SUCCEEDED(v.pStream->Read(piece, sizeof(piece), &n)) && n && t.cover.size() < kMaxCover)
            t.cover.append(piece, n);
        t.cover = picture_only(t.cover);
    }
    PropVariantClear(&v);
    return t;
}

bool overwrite(const std::wstring& path, uint64_t at, const void* data, size_t size)
{
    const HANDLE h = CreateFileW(long_path(path).c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    LARGE_INTEGER to;
    to.QuadPart = (LONGLONG)at;
    DWORD done = 0;
    const bool ok = SetFilePointerEx(h, to, nullptr, FILE_BEGIN) && WriteFile(h, data, (DWORD)size, &done, nullptr) && done == size;
    CloseHandle(h);
    return ok;
}

// Windows ignores the cover of a FLAC without saying it.
static bool add_flac_cover(const std::wstring& path, const std::string& cover)
{
    // In a new file: if the disk is full, the one without a cover is still good.
    const std::wstring with = path + L".cover";
    bool good = false;
    {
        InputFile file;
        std::string piece = flac_picture(cover), all(42, '\0');
        if (piece.empty() || !file.open(path, nullptr) || file.read(&all[0], 42) != 42 || memcmp(all.data(), "fLaC", 4))
            return false;
        // After the first block, that always has 34 bytes.
        piece[0] = (char)((all[4] & 128) | 6);
        all[4] = (char)(all[4] & 127);
        piece = all + piece;
        const HANDLE h = CreateFileW(long_path(with).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE)
            return false;
        uint64_t left = file.size() - 42;
        DWORD done = 0;
        for (;;) {
            good = WriteFile(h, piece.data(), (DWORD)piece.size(), &done, nullptr) && done == piece.size();
            if (!good || !left)
                break;
            piece.resize((size_t)std::min<uint64_t>(left, 1 << 20));
            good = file.read(&piece[0], piece.size()) == piece.size();
            if (!good)
                break;
            left -= piece.size();
        }
        CloseHandle(h);
    }
    good = good && MoveFileExW(long_path(with).c_str(), long_path(path).c_str(), MOVEFILE_REPLACE_EXISTING);
    if (!good)
        DeleteFileW(long_path(with).c_str());
    return good;
}

bool write_tags(const std::wstring& path, Fmt format, const Tags& t)
{
    Com<IPropertyStore> s = open_store(path, true);
    if (!s)
        return false;
    bool good = true;
    for (const auto& k : kKeys) {
        const std::string& text = t.*k.to;
        if (text.empty())
            continue;
        PROPVARIANT v;
        PropVariantInit(&v);
        std::wstring wide = widen(text);
        wchar_t* one = &wide[0];
        if (k.key == &PKEY_Media_Year || k.key == &PKEY_Music_TrackNumber) {
            v.vt = VT_UI4;
            v.ulVal = (ULONG)_wtoi(one); // "3/12" and "2020-05-01" give their first number
            if (!v.ulVal)
                continue;
        } else if (k.key == &PKEY_Music_Artist || k.key == &PKEY_Music_Genre) {
            v.vt = VT_VECTOR | VT_LPWSTR;
            v.calpwstr.cElems = 1;
            v.calpwstr.pElems = &one;
        } else {
            v.vt = VT_LPWSTR;
            v.pwszVal = one;
        }
        good = SUCCEEDED(s->SetValue(*k.key, v)) && good; // it copies the value
    }
    if (!t.cover.empty() && format != Fmt::Flac) {
        PROPVARIANT v;
        PropVariantInit(&v);
        v.vt = VT_STREAM;
        v.pStream = SHCreateMemStream((const BYTE*)t.cover.data(), (UINT)t.cover.size());
        good = v.pStream && SUCCEEDED(s->SetValue(PKEY_ThumbnailStream, v)) && good;
        PropVariantClear(&v);
    }
    good = SUCCEEDED(s->Commit()) && good;
    if (!t.cover.empty() && format == Fmt::Flac) {
        s.reset(); // it has the file open
        good = add_flac_cover(path, t.cover) && good;
    }
    return good;
}
