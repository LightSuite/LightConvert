#pragma once

#include <atomic>

#include <wincodec.h>

#include "files.h"
#include "job.h"

// Pixels in memory: 32 bits, blue first. premultiplied for drawing.
struct Bitmap {
    int width = 0;
    int height = 0;
    Buffer pixels;

    int stride() const { return width * 4; }
};

// One for the whole program. Usable from any thread with ComThread.
IWICImagingFactory* wic();

// A picture ready to use: turned as its EXIF data says and with sRGB colors.
struct Picture {
    Com<IWICBitmapSource> pixels;
    int width = 0;
    int height = 0;
    bool alpha = false;
    bool gray = false;
    bool indexed = false;  // up to 256 colors, still with its palette
    bool deep = false;     // more than 8 bits per channel
    bool flat = false;     // few colors in long runs, as a page of text: WebP keeps it without loss
    bool lost_depth = false; // it had more, and keeping them was possible without the changes
    double dpi_x = 0, dpi_y = 0; // 0 when the file does not say
};

class HeicPhoto;

// The whole file: usually one picture, several in TIFF and GIF.
class ImageFile {
public:
    // With a job, a long decode stops when the job does.
    bool open(const std::wstring& path, Fmt format, std::wstring* error, const Job* job = nullptr);
    int count() const { return (int)count_; }
    void add_notes(Result* r) const; // what was lost when loading

    // Size after turning it, without decoding.
    bool size(int index, int* width, int* height) const;
    uint64_t memory(int index, int max_side) const; // bytes that it can need with this size

    // max_side 0 keeps the size. It never makes a picture bigger. keep_deep allows more than
    // 8 bits per channel and palettes in the result.
    bool load(int index, int max_side, bool keep_deep, Picture* out, std::wstring* error);

    // Camera, date, author and place from the picture to a JPEG or TIFF.
    void copy_metadata(int index, IWICBitmapFrameEncode* to, Fmt format) const;
    bool has_metadata(int index) const;
    bool has_labels(int index) const; // XMP or IPTC, that photo programs add and nobody copies

private:
    const Job* job_ = nullptr;
    Com<IWICBitmapDecoder> decoder_;
    Fmt format_ = Fmt::None;
    const HeicPhoto* heic_ = nullptr; // the decoder, when it is ours
    Fmt tags_ = Fmt::None;   // where the data of the camera is, as if it was one of these
    int turn_ = 0;           // when WIC does not know it, for PNG and HEIC
    bool png_exif_ = false;
    bool lace_ = false;      // interlaced PNG
    UINT count_ = 0;
};

// Decoders do not complain about a file that is missing its end or has damaged pixels: they leave
// that part blank. This reads PNG, JPEG and GIF files while the picture converts.
class DamageCheck {
public:
    DamageCheck(const std::wstring& path, Fmt format);
    ~DamageCheck(); // stops it
    DamageCheck(const DamageCheck&) = delete;
    DamageCheck& operator=(const DamageCheck&) = delete;
    bool damaged(const Job& job); // waits for the answer

private:
    static void CALLBACK run(PTP_CALLBACK_INSTANCE, void* self, PTP_WORK);
    std::wstring path_;
    Fmt format_;
    std::atomic<bool> stop_{false}, damaged_{false};
    HANDLE done_ = nullptr;
    PTP_WORK work_ = nullptr;
};
extern const wchar_t kCutPicture[];

// Images in a file, or from one: the longest scans of books have some 2000 pages.
static const int kMostPages = 10000;
bool too_many_pages(int count, std::wstring* error);

// The same pixels, but asking for them fails when the job stops. The job must outlive it.
Com<IWICBitmapSource> stoppable(IWICBitmapSource* from, const Job& job);

// Waits until there is memory for a picture of this size. Together, the big ones use at most
// a quarter of the memory of the computer; one alone always goes on. The video encoders have
// another quarter, because one can take minutes.
class PixelMemory {
public:
    PixelMemory(const Job& job, int width, int height) : PixelMemory(job, (uint64_t)width * height * 8) {}
    PixelMemory(const Job& job, uint64_t bytes, bool encoder = false);
    ~PixelMemory();
    PixelMemory(const PixelMemory&) = delete;
    PixelMemory& operator=(const PixelMemory&) = delete;

private:
    const uint64_t bytes_;
    const bool encoder_;
};

// What every stream made here has in common. One that is read does not need more than Read, Seek
// and Stat.
class StreamBase : public IStream {
public:
    virtual ~StreamBase() = default;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override
    {
        if (id != __uuidof(IUnknown) && id != __uuidof(ISequentialStream) && id != __uuidof(IStream)) {
            *out = nullptr;
            return E_NOINTERFACE;
        }
        *out = this;
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&refs_); }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const LONG n = InterlockedDecrement(&refs_);
        if (!n)
            delete this;
        return (ULONG)n;
    }
    HRESULT STDMETHODCALLTYPE Write(const void*, ULONG, ULONG*) override { return STG_E_ACCESSDENIED; }
    HRESULT STDMETHODCALLTYPE SetSize(ULARGE_INTEGER) override { return STG_E_ACCESSDENIED; }
    HRESULT STDMETHODCALLTYPE CopyTo(IStream*, ULARGE_INTEGER, ULARGE_INTEGER*, ULARGE_INTEGER*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Commit(DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE Revert() override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE LockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE UnlockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Clone(IStream**) override { return E_NOTIMPL; }

private:
    LONG refs_ = 1;
};

// Same picture in another pixel format.
Com<IWICBitmapSource> to_format(IWICBitmapSource* from, REFWICPixelFormatGUID format);

// Puts a color behind the transparent pixels. The result has 24 bits.
Com<IWICBitmapSource> flatten(IWICBitmapSource* from, bool black);

// Pixels to memory, premultiplied.
bool read_bitmap(IWICBitmapSource* from, Bitmap* out);
Com<IWICBitmapSource> from_bitmap(const Bitmap& b); // copies

// Writes one picture. The options say quality and background.
bool encode_picture(const Picture& p, Fmt format, const Options& o, IStream* to, std::wstring* error, const ImageFile* metadata_from = nullptr, int index = 0);
// This one also counts what it writes for the limit of the job, and stops with it.
bool encode_picture(const Picture& p, const Job& job, const std::wstring& path, std::wstring* error, const ImageFile* metadata_from = nullptr, int index = 0);

// Icon with every usual size up to the size of the picture.
bool encode_icon(const Picture& p, std::string* out, std::wstring* error);

// ---- PDF ----

class PdfWriter;
struct JpegInfo;

// Both give the number of an image object, to use as "/Im0 5 0 R". 0 when it fails.
// A JPEG goes in without losing quality, and without what a PDF would hide: camera, place,
// thumbnails and whatever is after its end.
int add_jpeg(PdfWriter& pdf, const uint8_t* data, size_t size, const JpegInfo& info, bool* whole = nullptr);
// photo stores it as JPEG with the quality of the options; the rest is stored without loss.
int add_picture(PdfWriter& pdf, const Picture& p, const Job& job, bool photo, std::wstring* error);

// Size on paper in points: the one the file says, but never bigger than A4.
void picture_points(int width, int height, double dpi_x, double dpi_y, double* w, double* h);
