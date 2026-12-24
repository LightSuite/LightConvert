#include "image.h"

#include <algorithm>
#include <atomic>
#include <cstring>

#include "engines.h"
#include "jpeg_info.h"
#include "png_writer.h"

// Missing in the headers of MinGW. Interfaces must not go in an unnamed namespace: GCC would
// believe that nobody implements them and make calls that crash.
static const WICBitmapInterpolationMode kHighQualityCubic = (WICBitmapInterpolationMode)4;

struct IWICBitmapSourceTransform : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE CopyPixels(const WICRect* rect, UINT width, UINT height, WICPixelFormatGUID* format, WICBitmapTransformOptions turn, UINT stride, UINT size, BYTE* out) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetClosestSize(UINT* width, UINT* height) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetClosestPixelFormat(WICPixelFormatGUID* format) = 0;
    virtual HRESULT STDMETHODCALLTYPE DoesSupportTransform(WICBitmapTransformOptions turn, BOOL* yes) = 0;
};
__CRT_UUID_DECL(IWICBitmapSourceTransform, 0x3B16811B, 0x6A43, 0x4EC9, 0xB7, 0x13, 0x3D, 0x5A, 0x0C, 0x13, 0xB9, 0x40)

IWICImagingFactory* wic()
{
    static IWICImagingFactory* factory = [] {
        IWICImagingFactory* f = nullptr;
        CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, __uuidof(IWICImagingFactory), reinterpret_cast<void**>(&f));
        return f;
    }();
    return factory;
}

static bool is_indexed(REFWICPixelFormatGUID f)
{
    return f == GUID_WICPixelFormat1bppIndexed || f == GUID_WICPixelFormat2bppIndexed || f == GUID_WICPixelFormat4bppIndexed || f == GUID_WICPixelFormat8bppIndexed;
}

Com<IWICBitmapSource> to_format(IWICBitmapSource* from, REFWICPixelFormatGUID format)
{
    WICPixelFormatGUID now;
    if (SUCCEEDED(from->GetPixelFormat(&now)) && now == format)
        return Com<IWICBitmapSource>::share(from);
    // Between palettes of different size the colors stay the same.
    Com<IWICPalette> colors;
    if (is_indexed(format) && (FAILED(wic()->CreatePalette(colors.put())) || FAILED(from->CopyPalette(colors.get()))))
        return {};
    Com<IWICFormatConverter> c;
    if (FAILED(wic()->CreateFormatConverter(c.put())) || FAILED(c->Initialize(from, format, WICBitmapDitherTypeNone, colors.get(), 0, WICBitmapPaletteTypeCustom)))
        return {};
    return c.as<IWICBitmapSource>();
}

// Decodes everything now, so later steps can read it in any order.
static Com<IWICBitmapSource> cached(IWICBitmapSource* from)
{
    Com<IWICBitmap> b;
    if (FAILED(wic()->CreateBitmapFromSource(from, WICBitmapCacheOnLoad, b.put())))
        return {};
    return b.as<IWICBitmapSource>();
}

bool read_bitmap(IWICBitmapSource* from, Bitmap* out)
{
    const Com<IWICBitmapSource> s = to_format(from, GUID_WICPixelFormat32bppPBGRA);
    UINT w = 0, h = 0;
    if (!s || FAILED(s->GetSize(&w, &h)) || (uint64_t)w * h > (1u << 29))
        return false;
    out->width = (int)w;
    out->height = (int)h;
    out->pixels.allocate((size_t)w * h * 4);
    // CopyPixels has a limit of 4 GB, so go by strips.
    for (UINT y = 0; y < h; y += 1024) {
        WICRect r{0, (INT)y, (INT)w, (INT)std::min(1024u, h - y)};
        if (FAILED(s->CopyPixels(&r, w * 4, w * 4 * (UINT)r.Height, out->pixels.data.get() + (size_t)y * w * 4)))
            return false;
    }
    return true;
}

Com<IWICBitmapSource> from_bitmap(const Bitmap& b)
{
    Com<IWICBitmap> out;
    if (FAILED(wic()->CreateBitmapFromMemory(b.width, b.height, GUID_WICPixelFormat32bppPBGRA, b.stride(), (UINT)b.pixels.size, b.pixels.data.get(), out.put())))
        return {};
    return out.as<IWICBitmapSource>();
}

// ---- Background behind transparent pixels ----

// WIC asks for rows as it needs them, so the picture is never whole in memory.
class FlattenSource : public IWICBitmapSource {
public:
    FlattenSource(Com<IWICBitmapSource> from, bool black) : from_(std::move(from)), back_(black ? 0 : 255) {}
    virtual ~FlattenSource() = default;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override
    {
        if (id != __uuidof(IUnknown) && id != __uuidof(IWICBitmapSource)) {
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
    HRESULT STDMETHODCALLTYPE GetSize(UINT* w, UINT* h) override { return from_->GetSize(w, h); }
    HRESULT STDMETHODCALLTYPE GetPixelFormat(WICPixelFormatGUID* f) override
    {
        *f = GUID_WICPixelFormat24bppBGR;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetResolution(double* x, double* y) override { return from_->GetResolution(x, y); }
    HRESULT STDMETHODCALLTYPE CopyPalette(IWICPalette*) override { return WINCODEC_ERR_PALETTEUNAVAILABLE; }
    HRESULT STDMETHODCALLTYPE CopyPixels(const WICRect* rect, UINT stride, UINT size, BYTE* out) override
    {
        UINT w = 0, h = 0;
        from_->GetSize(&w, &h);
        const WICRect all{0, 0, (INT)w, (INT)h};
        const WICRect r = rect ? *rect : all;
        if (r.Width <= 0 || r.Height <= 0 || stride < (UINT)r.Width * 3 || size < (uint64_t)stride * (r.Height - 1) + (UINT)r.Width * 3)
            return E_INVALIDARG;
        std::unique_ptr<uint8_t[]> row(new (std::nothrow) uint8_t[(size_t)r.Width * 4 * 16]);
        if (!row)
            return E_OUTOFMEMORY;
        for (INT y = 0; y < r.Height; y += 16) {
            const WICRect part{r.X, r.Y + y, r.Width, std::min(16, r.Height - y)};
            const HRESULT hr = from_->CopyPixels(&part, (UINT)r.Width * 4, (UINT)r.Width * 4 * (UINT)part.Height, row.get());
            if (FAILED(hr))
                return hr;
            for (INT k = 0; k < part.Height; k++) {
                const uint8_t* s = row.get() + (size_t)k * r.Width * 4;
                uint8_t* d = out + (size_t)(y + k) * stride;
                for (INT x = 0; x < r.Width; x++, s += 4, d += 3) {
                    const unsigned rest = (255u - s[3]) * back_ / 255u; // premultiplied
                    d[0] = (uint8_t)(s[0] + rest);
                    d[1] = (uint8_t)(s[1] + rest);
                    d[2] = (uint8_t)(s[2] + rest);
                }
            }
        }
        return S_OK;
    }

private:
    Com<IWICBitmapSource> from_;
    unsigned back_;
    LONG refs_ = 1;
};

Com<IWICBitmapSource> flatten(IWICBitmapSource* from, bool black)
{
    Com<IWICBitmapSource> pre = to_format(from, GUID_WICPixelFormat32bppPBGRA);
    if (!pre)
        return {};
    Com<IWICBitmapSource> out;
    *out.put() = new FlattenSource(std::move(pre), black);
    return out;
}

// ---- Reading ----

// WIC only opens PNG pictures inside an icon when they are 256 pixels wide, but many programs
// write all the sizes as PNG. Gives a stream with the biggest picture if it is a PNG.
static Com<IStream> biggest_png_of_icon(const std::wstring& path)
{
    Buffer f;
    std::wstring ignored;
    if (!read_file(path, &f, &ignored, 64 << 20) || f.size < 22)
        return {};
    const uint8_t* d = f.data.get();
    const size_t count = d[4] | d[5] << 8;
    size_t best_at = 0, best_size = 0;
    int best = -1;
    for (size_t i = 0; i < count && 22 + i * 16 <= f.size; i++) {
        const uint8_t* e = d + 6 + i * 16;
        const int side = e[0] ? e[0] : 256, bits = e[6] | e[7] << 8;
        uint32_t size, at;
        memcpy(&size, e + 8, 4);
        memcpy(&at, e + 12, 4);
        if (at >= f.size || size > f.size - at || size < 8)
            continue;
        if (side * 100 + bits > best) {
            best = side * 100 + bits;
            best_at = at;
            best_size = size;
        }
    }
    if (best < 0 || memcmp(d + best_at, "\x89PNG", 4))
        return {};
    Com<IStream> s;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, s.put())) || FAILED(s->Write(d + best_at, (ULONG)best_size, nullptr)))
        return {};
    LARGE_INTEGER zero{};
    s->Seek(zero, STREAM_SEEK_SET, nullptr);
    return s;
}

// PNG keeps EXIF data in a part of its own.
static bool read_png_exif(const std::wstring& path, JpegInfo* out)
{
    InputFile f;
    uint8_t h[8];
    if (!f.open(path, nullptr))
        return false;
    uint64_t at = 8;
    for (int i = 0; i < 100000 && f.read_at(at, h, 8); i++) {
        const uint32_t n = (uint32_t)h[0] << 24 | h[1] << 16 | h[2] << 8 | h[3];
        if (!memcmp(h + 4, "eXIf", 4)) {
            Buffer exif;
            exif.allocate(std::min(n, 65536u));
            return f.read_at(at + 8, exif.data.get(), exif.size) && read_exif(exif.data.get(), exif.size, out);
        }
        at += 12 + (uint64_t)n;
    }
    return false;
}

bool ImageFile::open(const std::wstring& path, Fmt format, std::wstring* error)
{
    format_ = format;
    decoder_.reset();
    if (format == Fmt::Png) {
        JpegInfo exif;
        png_exif_ = read_png_exif(path, &exif);
        png_turn_ = exif.orientation;
    }
    if (!wic()) {
        *error = L"Windows Imaging Component is not available";
        return false;
    }
    HRESULT hr = E_FAIL;
    if (format == Fmt::Ico) {
        const Com<IStream> png = biggest_png_of_icon(path);
        if (png)
            hr = wic()->CreateDecoderFromStream(png.get(), nullptr, WICDecodeMetadataCacheOnDemand, decoder_.put());
    }
    if (FAILED(hr)) {
        // With a file name, WIC does not let anyone move the file while it reads.
        const HANDLE h = CreateFileW(long_path(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            *error = last_error_text();
            return false;
        }
        file_.reset(h);
        hr = wic()->CreateDecoderFromFileHandle(reinterpret_cast<ULONG_PTR>(h), nullptr, WICDecodeMetadataCacheOnDemand, decoder_.put());
    }
    if (SUCCEEDED(hr))
        hr = decoder_->GetFrameCount(&count_);
    if (SUCCEEDED(hr) && !count_)
        hr = WINCODEC_ERR_FRAMEMISSING;
    if (FAILED(hr)) {
        const Need need = format_info(format).read_need;
        *error = hr == WINCODEC_ERR_COMPONENTNOTFOUND && need != Need::None ? need_text(need) : error_text(hr);
        return false;
    }
    if (format == Fmt::Ico && count_ > 1) {
        // Only the biggest one matters. load() asks for it.
        count_ = 1;
    }
    return true;
}

// The frame to use: the biggest of an icon.
static Com<IWICBitmapFrameDecode> frame_at(IWICBitmapDecoder* d, Fmt format, UINT index, HRESULT* hr)
{
    Com<IWICBitmapFrameDecode> best;
    if (format != Fmt::Ico) {
        *hr = d->GetFrame(index, best.put());
        return best;
    }
    UINT n = 0;
    uint64_t score = 0;
    d->GetFrameCount(&n);
    *hr = WINCODEC_ERR_FRAMEMISSING;
    for (UINT i = 0; i < n; i++) {
        Com<IWICBitmapFrameDecode> f;
        UINT w = 0, h = 0;
        if (FAILED(d->GetFrame(i, f.put())) || FAILED(f->GetSize(&w, &h)))
            continue;
        // Icons list the best colors last for each size.
        if ((uint64_t)w * h >= score) {
            score = (uint64_t)w * h;
            best = f;
            *hr = S_OK;
        }
    }
    return best;
}

static const wchar_t* ifd_path(Fmt f)
{
    return f == Fmt::Jpg ? L"/app1/ifd" : L"/ifd";
}

static Com<IWICMetadataQueryReader> metadata(IWICBitmapFrameDecode* frame)
{
    Com<IWICMetadataQueryReader> r;
    frame->GetMetadataQueryReader(r.put());
    return r;
}

static int orientation(IWICBitmapFrameDecode* frame, Fmt format)
{
    // The HEIF and RAW decoders already turn the picture.
    if (format != Fmt::Jpg && format != Fmt::Tiff && format != Fmt::Webp)
        return 1;
    const Com<IWICMetadataQueryReader> r = metadata(frame);
    if (!r)
        return 1;
    PROPVARIANT v;
    PropVariantInit(&v);
    int o = 1;
    const std::wstring name = std::wstring(ifd_path(format)) + L"/{ushort=274}";
    if (SUCCEEDED(r->GetMetadataByName(name.c_str(), &v)) && v.vt == VT_UI2 && v.uiVal >= 1 && v.uiVal <= 8)
        o = v.uiVal;
    PropVariantClear(&v);
    return o;
}

struct FormatTraits {
    bool alpha = false, gray = false, indexed = false, deep = false, cmyk = false;
};

static FormatTraits traits(REFWICPixelFormatGUID f)
{
    FormatTraits t;
    if (f == GUID_WICPixelFormat8bppGray || f == GUID_WICPixelFormatBlackWhite || f == GUID_WICPixelFormat2bppGray || f == GUID_WICPixelFormat4bppGray || f == GUID_WICPixelFormat16bppGray) {
        t.gray = true;
        t.deep = f == GUID_WICPixelFormat16bppGray;
        return t;
    }
    if (is_indexed(f)) {
        t.indexed = true;
        return t;
    }
    Com<IWICComponentInfo> info;
    if (FAILED(wic()->CreateComponentInfo(f, info.put())))
        return t;
    const Com<IWICPixelFormatInfo2> p = info.as<IWICPixelFormatInfo2>();
    if (!p)
        return t;
    BOOL alpha = FALSE;
    UINT channels = 0, bits = 0;
    p->SupportsTransparency(&alpha);
    p->GetChannelCount(&channels);
    p->GetBitsPerPixel(&bits);
    WICPixelFormatNumericRepresentation kind = WICPixelFormatNumericRepresentationUnspecified;
    p->GetNumericRepresentation(&kind);
    t.alpha = alpha;
    t.deep = channels && bits / channels > 8;
    t.cmyk = f == GUID_WICPixelFormat32bppCMYK || f == GUID_WICPixelFormat64bppCMYK || f == GUID_WICPixelFormat40bppCMYKAlpha || f == GUID_WICPixelFormat80bppCMYKAlpha;
    return t;
}

// The color profile of the picture, or nothing if its colors are already sRGB.
static Com<IWICColorContext> other_profile(IWICBitmapFrameDecode* frame)
{
    UINT n = 0;
    if (FAILED(frame->GetColorContexts(0, nullptr, &n)) || !n || n > 8)
        return {};
    std::vector<Com<IWICColorContext>> all(n);
    std::vector<IWICColorContext*> raw;
    for (auto& c : all) {
        if (FAILED(wic()->CreateColorContext(c.put())))
            return {};
        raw.push_back(c.get());
    }
    if (FAILED(frame->GetColorContexts(n, raw.data(), &n)))
        return {};
    for (auto& c : all) {
        WICColorContextType type = WICColorContextUninitialized;
        c->GetType(&type);
        if (type == WICColorContextProfile) {
            UINT size = 0;
            c->GetProfileBytes(0, nullptr, &size);
            std::string bytes(size, 0);
            if (size < 128 || FAILED(c->GetProfileBytes(size, reinterpret_cast<BYTE*>(&bytes[0]), &size)))
                continue;
            // Names of profiles are ASCII, or UTF-16 with a zero before each letter.
            const bool srgb = bytes.find("sRGB") != std::string::npos || bytes.find(std::string("s\0R\0G\0B", 7)) != std::string::npos;
            return srgb ? Com<IWICColorContext>() : c;
        }
    }
    for (auto& c : all) {
        WICColorContextType type = WICColorContextUninitialized;
        UINT space = 1;
        c->GetType(&type);
        if (type == WICColorContextExifColorSpace && SUCCEEDED(c->GetExifColorSpace(&space)) && space == 2) // Adobe RGB
            return c;
    }
    return {};
}

static Com<IWICBitmapSource> to_srgb(IWICBitmapSource* from, IWICColorContext* profile, REFWICPixelFormatGUID format)
{
    Com<IWICColorContext> srgb;
    Com<IWICColorTransform> t;
    if (FAILED(wic()->CreateColorContext(srgb.put())) || FAILED(srgb->InitializeFromExifColorSpace(1)) || FAILED(wic()->CreateColorTransformer(t.put())) ||
        FAILED(t->Initialize(from, profile, srgb.get(), format)))
        return {};
    return t.as<IWICBitmapSource>();
}

// JPEG can decode at 1/2, 1/4 or 1/8 of its size for much less work.
static Com<IWICBitmapSource> decode_smaller(IWICBitmapFrameDecode* frame, UINT w, UINT h)
{
    const Com<IWICBitmapSourceTransform> t = Com<IWICBitmapFrameDecode>::share(frame).as<IWICBitmapSourceTransform>();
    UINT full_w = 0, full_h = 0, near_w = w, near_h = h;
    if (!t || FAILED(frame->GetSize(&full_w, &full_h)) || FAILED(t->GetClosestSize(&near_w, &near_h)) || near_w >= full_w || near_w < w || near_h < h)
        return {};
    WICPixelFormatGUID f = GUID_WICPixelFormat24bppBGR;
    if (FAILED(t->GetClosestPixelFormat(&f)) || (f != GUID_WICPixelFormat24bppBGR && f != GUID_WICPixelFormat8bppGray && f != GUID_WICPixelFormat32bppBGR))
        return {};
    Com<IWICBitmap> b;
    Com<IWICBitmapLock> lock;
    UINT size = 0, lock_stride = 0;
    BYTE* data = nullptr;
    if (FAILED(wic()->CreateBitmap(near_w, near_h, f, WICBitmapCacheOnLoad, b.put())) || FAILED(b->Lock(nullptr, WICBitmapLockWrite, lock.put())) ||
        FAILED(lock->GetStride(&lock_stride)) || FAILED(lock->GetDataPointer(&size, &data)) ||
        FAILED(t->CopyPixels(nullptr, near_w, near_h, &f, WICBitmapTransformRotate0, lock_stride, size, data)))
        return {};
    lock.reset();
    return b.as<IWICBitmapSource>();
}

bool ImageFile::load(int index, int max_side, bool keep_deep, Picture* out, std::wstring* error)
{
    HRESULT hr = S_OK;
    const Com<IWICBitmapFrameDecode> frame = frame_at(decoder_.get(), format_, (UINT)index, &hr);
    WICPixelFormatGUID format{};
    UINT w = 0, h = 0;
    if (FAILED(hr) || FAILED(hr = frame->GetSize(&w, &h)) || FAILED(hr = frame->GetPixelFormat(&format))) {
        *error = error_text(hr);
        return false;
    }
    if (!w || !h || (uint64_t)w * h > (1u << 29)) {
        *error = L"The image is too big";
        return false;
    }
    const FormatTraits t = traits(format);
    const int turn = format_ == Fmt::Png ? png_turn_ : orientation(frame.get(), format_);
    const Com<IWICColorContext> profile = other_profile(frame.get());
    const bool shrink = max_side > 0 && (int)std::max(w, h) > max_side;

    *out = Picture();
    double dx = 0, dy = 0;
    if (SUCCEEDED(frame->GetResolution(&dx, &dy)) && dx >= 1 && dy >= 1) {
        out->dpi_x = turn > 4 ? dy : dx;
        out->dpi_y = turn > 4 ? dx : dy;
    }

    Com<IWICBitmapSource> s = frame.as<IWICBitmapSource>();
    auto step = [&](Com<IWICBitmapSource> next) {
        if (!next) {
            *error = error_text(WINCODEC_ERR_BADIMAGE);
            return false;
        }
        s = std::move(next);
        return true;
    };

    // Palettes survive only when nothing else changes the pixels.
    bool palette_alpha = false;
    if (t.indexed) {
        Com<IWICPalette> p;
        BOOL a = FALSE;
        if (SUCCEEDED(wic()->CreatePalette(p.put())) && SUCCEEDED(frame->CopyPalette(p.get())))
            p->HasAlpha(&a);
        palette_alpha = a;
    }
    out->alpha = t.alpha || palette_alpha;
    if (t.indexed && keep_deep && !shrink && !profile && turn == 1) {
        out->indexed = true;
        out->pixels = s;
        out->width = (int)w;
        out->height = (int)h;
        return true;
    }
    out->gray = t.gray && !profile;
    out->deep = t.deep && keep_deep && !profile && !t.cmyk;

    const WICPixelFormatGUID& work = out->gray ? (out->deep ? GUID_WICPixelFormat16bppGray : GUID_WICPixelFormat8bppGray) : out->deep ? (out->alpha ? GUID_WICPixelFormat64bppRGBA : GUID_WICPixelFormat48bppRGB)
                                     : out->alpha ? GUID_WICPixelFormat32bppBGRA : GUID_WICPixelFormat24bppBGR;

    if (shrink) {
        const double k = (double)max_side / std::max(w, h);
        const UINT nw = std::max(1u, (UINT)(w * k + 0.5)), nh = std::max(1u, (UINT)(h * k + 0.5));
        if (format_ == Fmt::Jpg && !t.cmyk) {
            Com<IWICBitmapSource> small = decode_smaller(frame.get(), nw, nh);
            if (small)
                s = std::move(small);
        }
        // Colors behind transparent pixels must not leak into the edges.
        if (out->alpha && !step(to_format(s.get(), GUID_WICPixelFormat32bppPBGRA)))
            return false;
        if (!out->alpha && t.indexed && !step(to_format(s.get(), GUID_WICPixelFormat24bppBGR)))
            return false;
        out->deep = out->deep && !out->alpha;
        Com<IWICBitmapScaler> scaler;
        if (FAILED(hr = wic()->CreateBitmapScaler(scaler.put())) || FAILED(hr = scaler->Initialize(s.get(), nw, nh, kHighQualityCubic))) {
            // Some unusual formats cannot be scaled as they are.
            scaler.reset();
            wic()->CreateBitmapScaler(scaler.put());
            if (!step(to_format(s.get(), GUID_WICPixelFormat32bppPBGRA)) || !scaler || FAILED(hr = scaler->Initialize(s.get(), nw, nh, WICBitmapInterpolationModeFant))) {
                *error = error_text(hr);
                return false;
            }
        }
        s = scaler.as<IWICBitmapSource>();
        w = nw;
        h = nh;
    }

    if (profile) {
        // If the profile cannot be used, the colors as they are beat no picture at all.
        Com<IWICBitmapSource> right = to_srgb(s.get(), profile.get(), out->alpha ? GUID_WICPixelFormat32bppBGRA : GUID_WICPixelFormat24bppBGR);
        if (right)
            s = std::move(right);
    }
    if (!step(to_format(s.get(), out->alpha && !out->deep ? GUID_WICPixelFormat32bppBGRA : work)))
        return false;

    if (turn != 1) {
        static const WICBitmapTransformOptions turns[9] = {WICBitmapTransformRotate0, WICBitmapTransformRotate0, WICBitmapTransformFlipHorizontal, WICBitmapTransformRotate180,
                                                           WICBitmapTransformFlipVertical, (WICBitmapTransformOptions)(WICBitmapTransformRotate270 | WICBitmapTransformFlipHorizontal), WICBitmapTransformRotate90,
                                                           (WICBitmapTransformOptions)(WICBitmapTransformRotate90 | WICBitmapTransformFlipHorizontal), WICBitmapTransformRotate270};
        Com<IWICBitmapFlipRotator> r;
        if (!step(cached(s.get())))
            return false;
        if (FAILED(hr = wic()->CreateBitmapFlipRotator(r.put())) || FAILED(hr = r->Initialize(s.get(), turns[turn]))) {
            *error = error_text(hr);
            return false;
        }
        s = r.as<IWICBitmapSource>();
        if (turn > 4)
            std::swap(w, h);
    }
    out->pixels = s;
    out->width = (int)w;
    out->height = (int)h;
    out->lost_depth = t.deep && keep_deep && !out->deep;
    return true;
}

bool ImageFile::size(int index, int* width, int* height) const
{
    HRESULT hr;
    const Com<IWICBitmapFrameDecode> frame = frame_at(decoder_.get(), format_, (UINT)index, &hr);
    UINT w = 0, h = 0;
    if (!frame || FAILED(frame->GetSize(&w, &h)) || !w || !h)
        return false;
    if ((format_ == Fmt::Png ? png_turn_ : orientation(frame.get(), format_)) > 4)
        std::swap(w, h);
    *width = (int)w;
    *height = (int)h;
    return true;
}

// ---- Metadata ----

// Description, maker, model, program, date, author and copyright. Not the orientation: the
// pixels are already turned.
static const int kKeptTags[] = {270, 271, 272, 305, 306, 315, 33432};

static bool has_any(const Com<IWICMetadataQueryReader>& r, const std::vector<std::wstring>& names)
{
    for (const std::wstring& n : names) {
        PROPVARIANT v;
        PropVariantInit(&v);
        const bool found = r && SUCCEEDED(r->GetMetadataByName(n.c_str(), &v));
        PropVariantClear(&v);
        if (found)
            return true;
    }
    return false;
}

bool ImageFile::has_metadata(int index) const
{
    if (format_ == Fmt::Png)
        return png_exif_;
    if (format_ != Fmt::Jpg && format_ != Fmt::Tiff && format_ != Fmt::Heic && format_ != Fmt::Webp)
        return false;
    HRESULT hr;
    const Com<IWICBitmapFrameDecode> frame = frame_at(decoder_.get(), format_, (UINT)index, &hr);
    const std::wstring ifd = ifd_path(format_);
    std::vector<std::wstring> names = {ifd + L"/exif", ifd + L"/gps"};
    if (format_ != Fmt::Tiff) // scanners write their own name in every TIFF
        for (const int tag : kKeptTags)
            names.push_back(ifd + L"/{ushort=" + std::to_wstring(tag) + L"}");
    return frame && has_any(metadata(frame.get()), names);
}

bool ImageFile::has_labels(int index) const
{
    if (format_ != Fmt::Jpg && format_ != Fmt::Tiff)
        return false;
    HRESULT hr;
    const Com<IWICBitmapFrameDecode> frame = frame_at(decoder_.get(), format_, (UINT)index, &hr);
    return frame && has_any(metadata(frame.get()), format_ == Fmt::Jpg ? std::vector<std::wstring>{L"/xmp", L"/app13/irb/8bimiptc/iptc"} : std::vector<std::wstring>{L"/ifd/xmp", L"/ifd/iptc"});
}

void ImageFile::copy_metadata(int index, IWICBitmapFrameEncode* to, Fmt format) const
{
    if ((format != Fmt::Jpg && format != Fmt::Tiff) || format_ == Fmt::Png || !has_metadata(index))
        return;
    HRESULT hr;
    const Com<IWICBitmapFrameDecode> frame = frame_at(decoder_.get(), format_, (UINT)index, &hr);
    const Com<IWICMetadataQueryReader> r = metadata(frame.get());
    Com<IWICMetadataQueryWriter> w;
    if (!r || FAILED(to->GetMetadataQueryWriter(w.put())))
        return;
    const std::wstring a = ifd_path(format_), b = ifd_path(format);
    const auto copy = [&](const std::wstring& name) {
        PROPVARIANT v;
        PropVariantInit(&v);
        if (SUCCEEDED(r->GetMetadataByName((a + name).c_str(), &v)) && v.vt != VT_UNKNOWN)
            w->SetMetadataByName((b + name).c_str(), &v);
        PropVariantClear(&v);
    };
    for (const int tag : kKeptTags)
        copy(L"/{ushort=" + std::to_wstring(tag) + L"}");
    // Everything about the shot and the place, one by one because the groups do not copy whole.
    for (const wchar_t* group : {L"/exif", L"/gps"}) {
        PROPVARIANT v;
        PropVariantInit(&v);
        Com<IEnumString> names;
        if (SUCCEEDED(r->GetMetadataByName((a + group).c_str(), &v)) && v.vt == VT_UNKNOWN) {
            const Com<IWICMetadataQueryReader> inner = Com<IUnknown>::share(v.punkVal).as<IWICMetadataQueryReader>();
            if (inner)
                inner->GetEnumerator(names.put());
        }
        PropVariantClear(&v);
        LPOLESTR name = nullptr;
        while (names && names->Next(1, &name, nullptr) == S_OK) {
            const std::wstring n = name;
            CoTaskMemFree(name);
            // Not the size in pixels, that can change, nor the notes of the maker, that break
            // when they move.
            if (n != L"/{ushort=40962}" && n != L"/{ushort=40963}" && n != L"/{ushort=37500}")
                copy(group + n);
        }
    }
}

// ---- Writing ----

static const GUID& container(Fmt f)
{
    switch (f) {
    case Fmt::Jpg: return GUID_ContainerFormatJpeg;
    case Fmt::Gif: return GUID_ContainerFormatGif;
    case Fmt::Bmp: return GUID_ContainerFormatBmp;
    case Fmt::Tiff: return GUID_ContainerFormatTiff;
    case Fmt::Dds: return GUID_ContainerFormatDds;
    default: return GUID_ContainerFormatPng;
    }
}

static void set_option(IPropertyBag2* bag, const wchar_t* name, VARTYPE type, double value)
{
    PROPBAG2 p{};
    p.pstrName = const_cast<wchar_t*>(name);
    VARIANT v;
    VariantInit(&v);
    v.vt = type;
    if (type == VT_R4)
        v.fltVal = (float)value;
    else
        v.bVal = (BYTE)value;
    bag->Write(1, &p, &v);
}

// 256 colors chosen for the picture.
static Com<IWICBitmapSource> to_palette(IWICBitmapSource* from, bool alpha)
{
    Com<IWICBitmapSource> s = cached(to_format(from, alpha ? GUID_WICPixelFormat32bppBGRA : GUID_WICPixelFormat24bppBGR).get());
    Com<IWICPalette> p;
    Com<IWICFormatConverter> c;
    if (!s || FAILED(wic()->CreatePalette(p.put())) || FAILED(p->InitializeFromBitmap(s.get(), 256, alpha)) || FAILED(wic()->CreateFormatConverter(c.put())) ||
        FAILED(c->Initialize(s.get(), GUID_WICPixelFormat8bppIndexed, WICBitmapDitherTypeErrorDiffusion, p.get(), 50.0, WICBitmapPaletteTypeCustom)))
        return {};
    return c.as<IWICBitmapSource>();
}

// ---- PNG with several threads ----

// A photo of 12 MP takes 0.16 s instead of the 1.1 s of the encoder of WIC, that uses one
// thread, and the file is a little smaller. It adds 6 KB.

struct PngBand {
    const PngInfo& info;
    const uint8_t* rows;
    const uint8_t* above;
    size_t stride;
    int count, each; // rows, and rows of each piece
    std::vector<PngPiece> pieces;
    std::atomic<int> next{0};

    void work()
    {
        for (int i; (i = next++) < (int)pieces.size();) {
            const uint8_t* first = rows + (size_t)i * each * stride;
            pieces[(size_t)i] = png_piece(info, first, i ? first - stride : above, std::min(each, count - i * each));
        }
    }
};

static void CALLBACK png_worker(PTP_CALLBACK_INSTANCE, void* band, PTP_WORK)
{
    static_cast<PngBand*>(band)->work();
}

static HRESULT encode_png(const Picture& p, IStream* to)
{
    static const struct { const GUID& guid; PngInfo::Pixels pixels; int bits; } kinds[] = {
        {GUID_WICPixelFormat24bppBGR, PngInfo::Bgr, 8},       {GUID_WICPixelFormat32bppBGRA, PngInfo::Bgra, 8},     {GUID_WICPixelFormat8bppGray, PngInfo::Gray, 8},
        {GUID_WICPixelFormat48bppRGB, PngInfo::Bgr, 16},      {GUID_WICPixelFormat64bppRGBA, PngInfo::Bgra, 16},    {GUID_WICPixelFormat16bppGray, PngInfo::Gray, 16},
        {GUID_WICPixelFormat8bppIndexed, PngInfo::Indexed, 8}, {GUID_WICPixelFormat4bppIndexed, PngInfo::Indexed, 4}, {GUID_WICPixelFormat2bppIndexed, PngInfo::Indexed, 2},
        {GUID_WICPixelFormat1bppIndexed, PngInfo::Indexed, 1}, {GUID_WICPixelFormatBlackWhite, PngInfo::Gray, 1},
    };
    PngInfo info;
    info.width = p.width;
    info.height = p.height;
    info.dpi_x = p.dpi_x;
    info.dpi_y = p.dpi_y;
    Com<IWICBitmapSource> s = p.pixels;
    WICPixelFormatGUID have{};
    bool known = false;
    for (int again = 0; s && !known && again < 2; again++) {
        if (again)
            s = to_format(s.get(), p.deep ? (p.alpha ? GUID_WICPixelFormat64bppRGBA : GUID_WICPixelFormat48bppRGB) : p.alpha ? GUID_WICPixelFormat32bppBGRA : p.gray ? GUID_WICPixelFormat8bppGray : GUID_WICPixelFormat24bppBGR);
        if (s)
            s->GetPixelFormat(&have);
        for (const auto& k : kinds)
            if (have == k.guid) {
                info.pixels = k.pixels;
                info.bits = k.bits;
                known = true;
            }
    }
    if (!known)
        return WINCODEC_ERR_UNSUPPORTEDPIXELFORMAT;
    HRESULT hr;
    if (info.pixels == PngInfo::Indexed) {
        Com<IWICPalette> pal;
        UINT n = 0;
        if (FAILED(hr = wic()->CreatePalette(pal.put())) || FAILED(hr = s->CopyPalette(pal.get())) || FAILED(hr = pal->GetColorCount(&n)))
            return hr;
        info.palette.resize(n);
        if (!n || n > 256 || FAILED(hr = pal->GetColors(n, info.palette.data(), &n)))
            return WINCODEC_ERR_BADIMAGE;
    }

    const auto write = [&](const std::string& d) { return SUCCEEDED(hr = to->Write(d.data(), (ULONG)d.size(), nullptr)); };
    if (!write(png_start(info)))
        return hr;
    // Pieces of 1 MB: they lose almost nothing against a single one, and the picture never has
    // to be whole in memory.
    const size_t stride = png_stride(info);
    const int each = (int)std::max<size_t>(1, (1 << 20) / stride);
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    const int most = (int)std::min<int64_t>((int64_t)each * si.dwNumberOfProcessors, p.height);
    Buffer rows, above;
    rows.allocate(stride * (size_t)most);
    above.allocate(stride);
    uint32_t adler = 1;
    for (int y = 0; y < p.height; y += most) {
        const WICRect r{0, y, p.width, std::min(most, p.height - y)};
        if (FAILED(hr = s->CopyPixels(&r, (UINT)stride, (UINT)(stride * (size_t)r.Height), rows.data.get())))
            return hr;
        PngBand band{info, rows.data.get(), y ? above.data.get() : nullptr, stride, r.Height, each, std::vector<PngPiece>((size_t)(r.Height + each - 1) / (size_t)each)};
        const PTP_WORK work = band.pieces.size() > 1 ? CreateThreadpoolWork(png_worker, &band, nullptr) : nullptr;
        for (size_t i = 1; work && i < band.pieces.size(); i++)
            SubmitThreadpoolWork(work);
        band.work();
        if (work) {
            WaitForThreadpoolWorkCallbacks(work, TRUE);
            CloseThreadpoolWork(work);
        }
        for (const PngPiece& piece : band.pieces) {
            if (!write(piece.chunk))
                return hr;
            adler = png_join(adler, piece);
        }
        memcpy(above.data.get(), rows.data.get() + stride * (size_t)(r.Height - 1), stride);
    }
    write(png_end(adler));
    return hr;
}

static HRESULT encode(const Picture& p, Fmt format, const Options& o, IStream* to, const ImageFile* meta, int index)
{
    if (format == Fmt::Png)
        return encode_png(p, to);
    Com<IWICBitmapEncoder> enc;
    Com<IWICBitmapFrameEncode> frame;
    Com<IPropertyBag2> bag;
    HRESULT hr = wic()->CreateEncoder(container(format), nullptr, enc.put());
    if (FAILED(hr) || FAILED(hr = enc->Initialize(to, WICBitmapEncoderNoCache)) || FAILED(hr = enc->CreateNewFrame(frame.put(), bag.put())))
        return hr;
    if (format == Fmt::Jpg) {
        set_option(bag.get(), L"ImageQuality", VT_R4, o.quality / 100.0);
        if (o.quality >= 90) // full color resolution
            set_option(bag.get(), L"JpegYCrCbSubsampling", VT_UI1, WICJpegYCrCbSubsampling444);
    } else if (format == Fmt::Tiff) {
        set_option(bag.get(), L"TiffCompressionMethod", VT_UI1, WICTiffCompressionLZW);
    }
    if (FAILED(hr = frame->Initialize(bag.get())) || FAILED(hr = frame->SetSize(p.width, p.height)))
        return hr;
    if (p.dpi_x > 0)
        frame->SetResolution(p.dpi_x, p.dpi_y);

    Com<IWICBitmapSource> s = p.pixels;
    if (format == Fmt::Gif && !p.indexed)
        s = to_palette(s.get(), p.alpha);
    else if ((format == Fmt::Jpg || format == Fmt::Bmp) && p.alpha)
        s = flatten(s.get(), o.black_background);
    else if (p.indexed && format != Fmt::Png && format != Fmt::Tiff && format != Fmt::Gif && format != Fmt::Bmp)
        s = to_format(s.get(), p.alpha ? GUID_WICPixelFormat32bppBGRA : GUID_WICPixelFormat24bppBGR);
    if (!s)
        return E_OUTOFMEMORY;
    if (p.indexed || format == Fmt::Gif) {
        Com<IWICPalette> pal;
        if (SUCCEEDED(wic()->CreatePalette(pal.put())) && SUCCEEDED(s->CopyPalette(pal.get())))
            frame->SetPalette(pal.get());
    }
    WICPixelFormatGUID have{}, want{};
    s->GetPixelFormat(&have);
    want = have;
    if (FAILED(hr = frame->SetPixelFormat(&want)))
        return hr;
    if (want != have) {
        // Gray has no palette to turn into: plain colors instead.
        if (is_indexed(want) && !is_indexed(have) && FAILED(hr = frame->SetPixelFormat(&(want = GUID_WICPixelFormat24bppBGR))))
            return hr;
        s = to_format(s.get(), want);
        if (!s)
            return WINCODEC_ERR_UNSUPPORTEDPIXELFORMAT;
    }
    if (meta && !o.strip_metadata)
        meta->copy_metadata(index, frame.get(), format);
    if (FAILED(hr = frame->WriteSource(s.get(), nullptr)) || FAILED(hr = frame->Commit()))
        return hr;
    return enc->Commit();
}

bool encode_picture(const Picture& p, Fmt format, const Options& o, IStream* to, std::wstring* error, const ImageFile* meta, int index)
{
    if (format == Fmt::Ico) {
        std::string icon;
        if (!encode_icon(p, &icon, error))
            return false;
        const HRESULT hr = to->Write(icon.data(), (ULONG)icon.size(), nullptr);
        if (FAILED(hr))
            *error = error_text(hr);
        return SUCCEEDED(hr);
    }
    const HRESULT hr = encode(p, format, o, to, meta, index);
    if (FAILED(hr))
        *error = error_text(hr);
    return SUCCEEDED(hr);
}

bool encode_picture(const Picture& p, const Job& job, const std::wstring& path, std::wstring* error, const ImageFile* meta, int index)
{
    Com<IWICStream> stream;
    HRESULT hr = wic()->CreateStream(stream.put());
    if (SUCCEEDED(hr))
        hr = stream->InitializeFromFilename(long_path(path).c_str(), GENERIC_WRITE);
    if (FAILED(hr)) {
        *error = error_text(hr);
        return false;
    }
    return encode_picture(p, job.to, job.options, stream.get(), error, meta, index);
}

bool encode_icon(const Picture& p, std::string* out, std::wstring* error)
{
    static const int sizes[] = {16, 24, 32, 48, 64, 128, 256};
    const int side = std::max(p.width, p.height);
    const Com<IWICBitmapSource> whole = cached(to_format(p.pixels.get(), GUID_WICPixelFormat32bppPBGRA).get());
    std::vector<std::string> images;
    std::vector<int> used;
    for (const int size : sizes) {
        if (size > side && !images.empty())
            break;
        // Pictures that are not square go in the middle.
        const int fit = std::min(size, side), w = std::max(1, (int)((int64_t)p.width * fit / side)), h = std::max(1, (int)((int64_t)p.height * fit / side));
        Com<IWICBitmapScaler> scaler;
        std::string px((size_t)size * size * 4, 0);
        HRESULT hr = whole ? wic()->CreateBitmapScaler(scaler.put()) : E_OUTOFMEMORY;
        if (SUCCEEDED(hr))
            hr = scaler->Initialize(whole.get(), w, h, kHighQualityCubic);
        const size_t first = ((size_t)(size - h) / 2 * size + (size - w) / 2) * 4;
        if (SUCCEEDED(hr))
            hr = scaler->CopyPixels(nullptr, size * 4, (UINT)(px.size() - first), reinterpret_cast<BYTE*>(&px[first]));
        if (FAILED(hr)) {
            *error = error_text(hr);
            return false;
        }
        for (size_t i = 0; i < px.size(); i += 4) { // icons are not premultiplied
            const unsigned a = (uint8_t)px[i + 3];
            for (size_t k = 0; k < 3 && a && a < 255; k++)
                px[i + k] = (char)std::min(255u, ((uint8_t)px[i + k] * 255u + a / 2) / a);
        }

        std::string img;
        if (size == 256) {
            // The big one as PNG, or it would take 256 KB.
            Com<IStream> mem;
            Picture q;
            Com<IWICBitmap> b;
            q.width = q.height = size;
            q.alpha = true;
            hr = wic()->CreateBitmapFromMemory(size, size, GUID_WICPixelFormat32bppBGRA, size * 4, (UINT)px.size(), reinterpret_cast<BYTE*>(&px[0]), b.put());
            q.pixels = b.as<IWICBitmapSource>();
            if (SUCCEEDED(hr))
                hr = CreateStreamOnHGlobal(nullptr, TRUE, mem.put());
            if (SUCCEEDED(hr))
                hr = encode(q, Fmt::Png, Options(), mem.get(), nullptr, 0);
            STATSTG st{};
            HGLOBAL g = nullptr;
            if (FAILED(hr) || FAILED(hr = mem->Stat(&st, STATFLAG_NONAME)) || FAILED(hr = GetHGlobalFromStream(mem.get(), &g))) {
                *error = error_text(hr);
                return false;
            }
            img.assign(static_cast<const char*>(GlobalLock(g)), (size_t)st.cbSize.QuadPart);
            GlobalUnlock(g);
        } else {
            // Rows from the bottom up, then a mask that nobody uses.
            BITMAPINFOHEADER bi{};
            bi.biSize = sizeof bi;
            bi.biWidth = size;
            bi.biHeight = size * 2;
            bi.biPlanes = 1;
            bi.biBitCount = 32;
            img.assign(reinterpret_cast<const char*>(&bi), sizeof bi);
            for (int y = size - 1; y >= 0; y--)
                img.append(px, (size_t)y * size * 4, (size_t)size * 4);
            img.append((size_t)((size + 31) / 32 * 4) * size, 0);
        }
        images.push_back(std::move(img));
        used.push_back(size);
    }
    auto w16 = [&](unsigned v) {
        *out += (char)v;
        *out += (char)(v >> 8);
    };
    auto w32 = [&](size_t v) {
        w16((unsigned)(v & 0xFFFF));
        w16((unsigned)(v >> 16));
    };
    out->clear();
    w16(0);
    w16(1);
    w16((unsigned)images.size());
    size_t at = 6 + images.size() * 16;
    for (size_t i = 0; i < images.size(); i++) {
        *out += (char)used[i]; // 256 is written as 0
        *out += (char)used[i];
        w16(0);
        w16(1);
        w16(32);
        w32(images[i].size());
        w32(at);
        at += images[i].size();
    }
    for (const std::string& i : images)
        *out += i;
    return true;
}

// ---- Engine ----

const wchar_t kCutPicture[] = L"The file is incomplete, so part of the picture may be missing";

bool is_cut(const std::wstring& path, Fmt format)
{
    InputFile f;
    if ((format != Fmt::Png && format != Fmt::Jpg) || !f.open(path, nullptr))
        return false;
    if (format == Fmt::Png) {
        uint8_t h[8];
        for (uint64_t at = 8; f.read_at(at, h, 8);) {
            if (!memcmp(h + 4, "IEND", 4))
                return false;
            at += 12 + (uint64_t)((uint32_t)h[0] << 24 | h[1] << 16 | h[2] << 8 | h[3]);
        }
        return true;
    }
    // Most of them end with the mark, so the rest of the file does not have to be read.
    Buffer all;
    all.allocate((size_t)std::min<uint64_t>(f.size(), 4096));
    f.read_at(f.size() - all.size, all.data.get(), all.size);
    for (size_t i = all.size; i-- > 1;)
        if (all.data[i] == 0xD9 && all.data[i - 1] == 0xFF)
            return false;
    std::wstring ignored;
    return read_file(path, &all, &ignored) && !jpeg_end(all.data.get(), all.size);
}

// ---- Memory ----

static SRWLOCK s_memory_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE s_memory_free = CONDITION_VARIABLE_INIT;
static uint64_t s_memory_used = 0;

PixelMemory::PixelMemory(const Job& job, int width, int height) : bytes_((uint64_t)width * height * 8)
{
    static const uint64_t most = [] {
        MEMORYSTATUSEX m;
        m.dwLength = sizeof m;
        return GlobalMemoryStatusEx(&m) ? m.ullTotalPhys / 4 : 1ull << 30;
    }();
    AcquireSRWLockExclusive(&s_memory_lock);
    while (s_memory_used && s_memory_used + bytes_ > most && !job.cancelled())
        SleepConditionVariableSRW(&s_memory_free, &s_memory_lock, 100, 0);
    s_memory_used += bytes_;
    ReleaseSRWLockExclusive(&s_memory_lock);
}

PixelMemory::~PixelMemory()
{
    AcquireSRWLockExclusive(&s_memory_lock);
    s_memory_used -= bytes_;
    ReleaseSRWLockExclusive(&s_memory_lock);
    WakeAllConditionVariable(&s_memory_free);
}

Result engine_image(const Job& job)
{
    Result r;
    ImageFile in;
    if (!in.open(job.input, job.from, &r.error))
        return r;
    const bool pages = job.from == Fmt::Tiff;
    const int count = pages ? in.count() : 1;
    if (in.count() > 1 && !pages)
        r.note(L"Only the first of " + std::to_wstring(in.count()) + L" frames was used");
    if (is_cut(job.input, job.from))
        r.note(kCutPicture);

    OutputSet out(job);
    for (int i = 0; i < count; i++) {
        if (job.cancelled())
            return stopped();
        Picture p;
        std::wstring path;
        const bool keeps = job.to == Fmt::Png || job.to == Fmt::Tiff || (job.to == Fmt::Gif && job.from != Fmt::Tiff);
        // No icon is bigger than 256.
        const int most = job.to == Fmt::Ico ? (job.options.max_side ? std::min(256, job.options.max_side) : 256) : job.options.max_side;
        if (!in.load(i, most, keeps, &p, &r.error))
            return r;
        const PixelMemory memory(job, p.width, p.height);
        if (job.cancelled())
            return stopped();
        if (!out.next(count > 1 ? L"page " + std::to_wstring(i + 1) : L"", &path, &r.error) ||
            !encode_picture(p, job, path, &r.error, &in, i))
            return r;
        if (p.alpha && (job.to == Fmt::Jpg || job.to == Fmt::Bmp))
            r.note(std::wstring(L"Transparent areas are now ") + (job.options.black_background ? L"black" : L"white"));
        if (!job.options.strip_metadata && job.to != Fmt::Jpg && job.to != Fmt::Tiff && in.has_metadata(i))
            r.note(std::wstring(L"The camera data of the photo is not kept in ") + format_info(job.to).name);
        else if (!job.options.strip_metadata && job.from == Fmt::Png && in.has_metadata(i))
            r.note(L"The camera data of the photo is not kept");
        if (!job.options.strip_metadata && in.has_labels(i))
            r.note(L"Titles, tags and ratings that photo programs added are not kept");
        if (job.to == Fmt::Gif && !p.indexed)
            r.note(L"GIF has only 256 colors, and its pixels are either solid or transparent");
        if (p.lost_depth)
            r.note(L"Colors now use 8 bits per channel instead of 16");
        job.report((i + 1.0) / count);
    }
    if (job.to == Fmt::Dds)
        r.note(L"DDS uses texture compression, so fine detail loses some quality");
    out.commit(&r);
    return r;
}
