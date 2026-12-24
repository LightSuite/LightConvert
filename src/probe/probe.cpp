// Capability probe: prints as JSON what this Windows can really read and write.
// A registered codec is not proof, so every codec is also exercised with real data.
//
//   probe.exe <work-dir> [samples-dir]

#include <windows.h>
#include <winspool.h>

#include <d2d1_3.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <roapi.h>
#include <shcore.h>
#include <shlwapi.h>
#include <wincodec.h>
#include <winstring.h>

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

// Windows.Data.Pdf, declared by hand because MinGW has no header for it. These interfaces need
// external linkage: inside an anonymous namespace GCC sees that nothing implements them and
// turns every call into a jump to nowhere.
struct AsyncOp : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE put_Completed(void*) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Completed(void**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetResults(void**) = 0;
};
struct AsyncInfo : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_Id(UINT32*) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Status(int*) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_ErrorCode(HRESULT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE Cancel() = 0;
    virtual HRESULT STDMETHODCALLTYPE Close() = 0;
};
struct PdfDocument : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE GetPage(UINT32, IInspectable**) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_PageCount(UINT32*) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_IsPasswordProtected(boolean*) = 0;
};
struct PdfDocumentStatics : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE LoadFromFileAsync(IInspectable*, AsyncOp**) = 0;
    virtual HRESULT STDMETHODCALLTYPE LoadFromFileWithPasswordAsync(IInspectable*, HSTRING, AsyncOp**) = 0;
    virtual HRESULT STDMETHODCALLTYPE LoadFromStreamAsync(IInspectable*, AsyncOp**) = 0;
    virtual HRESULT STDMETHODCALLTYPE LoadFromStreamWithPasswordAsync(IInspectable*, HSTRING, AsyncOp**) = 0;
};
struct PdfRenderParams {
    D2D_RECT_F source;
    UINT32 width, height;
    D2D1_COLOR_F background;
    BOOLEAN ignore_high_contrast;
};
struct PdfRendererNative : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE RenderPageToSurface(IUnknown*, IDXGISurface*, POINT, PdfRenderParams*) = 0;
    virtual HRESULT STDMETHODCALLTYPE RenderPageToDeviceContext(IUnknown*, ID2D1DeviceContext*, PdfRenderParams*) = 0;
};

namespace {

// ---- Small helpers ----

template <class T> struct Com {
    T* p = nullptr;
    Com() = default;
    Com(const Com& o) : p(o.p) { if (p) p->AddRef(); }
    Com& operator=(const Com&) = delete;
    ~Com() { if (p) p->Release(); }
    T* operator->() const { return p; }
    T** put() { if (p) { p->Release(); p = nullptr; } return &p; }
    void** put_void() { return reinterpret_cast<void**>(put()); }
    explicit operator bool() const { return p != nullptr; }
};

std::string utf8(const std::wstring& w)
{
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

std::string quote(const std::string& s)
{
    std::string o = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') { o += '\\'; o += c; }
        else if ((unsigned char)c < 0x20) { char b[8]; snprintf(b, sizeof b, "\\u%04x", c); o += b; }
        else o += c;
    }
    return o + "\"";
}
std::string quote(const std::wstring& w) { return quote(utf8(w)); }

std::string hex(HRESULT hr)
{
    char b[16];
    snprintf(b, sizeof b, "0x%08lX", (unsigned long)hr);
    return b;
}

struct Clock {
    LARGE_INTEGER f, a;
    Clock() { QueryPerformanceFrequency(&f); QueryPerformanceCounter(&a); }
    double ms() const { LARGE_INTEGER b; QueryPerformanceCounter(&b); return (b.QuadPart - a.QuadPart) * 1000.0 / f.QuadPart; }
};

std::string result(HRESULT hr, double ms, const std::string& extra = "")
{
    char b[64];
    snprintf(b, sizeof b, ", \"ms\": %.1f", ms);
    return std::string("{\"ok\": ") + (SUCCEEDED(hr) ? "true" : "false, \"error\": \"" + hex(hr) + "\"") + b +
           (extra.empty() ? "" : ", " + extra) + "}";
}

std::string file_name(const std::wstring& path) { return utf8(path.substr(path.find_last_of(L"\\/") + 1)); }

long long file_size(const std::wstring& path)
{
    WIN32_FILE_ATTRIBUTE_DATA d{};
    return GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &d) ? ((long long)d.nFileSizeHigh << 32 | d.nFileSizeLow) : -1;
}

// ---- WIC ----

IWICImagingFactory* g_wic = nullptr;

void wic_list(WICComponentType type, const char* key)
{
    printf("  \"%s\": [", key);
    Com<IEnumUnknown> e;
    g_wic->CreateComponentEnumerator(type, WICComponentEnumerateDefault, e.put());
    Com<IUnknown> u;
    ULONG got = 0;
    bool first = true;
    while (e && e->Next(1, u.put(), &got) == S_OK) {
        Com<IWICBitmapCodecInfo> info;
        if (FAILED(u->QueryInterface(__uuidof(IWICBitmapCodecInfo), info.put_void()))) continue;
        WCHAR name[256] = L"", ext[512] = L"", ver[64] = L"";
        UINT n = 0;
        info->GetFriendlyName(256, name, &n);
        info->GetFileExtensions(512, ext, &n);
        info->GetVersion(64, ver, &n);
        printf("%s\n    {\"name\": %s, \"ext\": %s, \"version\": %s}", first ? "" : ",", quote(name).c_str(), quote(ext).c_str(), quote(ver).c_str());
        first = false;
    }
    printf("\n  ],\n");
}

HRESULT wic_decode(const std::wstring& path, std::string* extra)
{
    Com<IWICBitmapDecoder> dec;
    HRESULT hr = g_wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, dec.put());
    if (FAILED(hr)) return hr;
    Com<IWICBitmapFrameDecode> frame;
    if (FAILED(hr = dec->GetFrame(0, frame.put()))) return hr;
    UINT w = 0, h = 0;
    frame->GetSize(&w, &h);
    Com<IWICFormatConverter> conv;
    g_wic->CreateFormatConverter(conv.put());
    if (FAILED(hr = conv->Initialize(frame.p, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom))) return hr;
    std::vector<BYTE> px((size_t)w * h * 4);
    hr = conv->CopyPixels(nullptr, w * 4, (UINT)px.size(), px.data());
    *extra = "\"size\": \"" + std::to_string(w) + "x" + std::to_string(h) + "\"";
    return hr;
}

HRESULT wic_encode(const std::wstring& path, REFGUID container, std::string* extra)
{
    const UINT w = 640, h = 480;
    std::vector<BYTE> px(w * h * 3);
    for (UINT i = 0; i < w * h; i++) { px[i * 3] = (BYTE)i; px[i * 3 + 1] = (BYTE)(i / w); px[i * 3 + 2] = 128; }
    Com<IWICStream> stream;
    g_wic->CreateStream(stream.put());
    HRESULT hr = stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE);
    if (FAILED(hr)) return hr;
    Com<IWICBitmapEncoder> enc;
    if (FAILED(hr = g_wic->CreateEncoder(container, nullptr, enc.put()))) return hr;
    if (FAILED(hr = enc->Initialize(stream.p, WICBitmapEncoderNoCache))) return hr;
    Com<IWICBitmapFrameEncode> frame;
    if (FAILED(hr = enc->CreateNewFrame(frame.put(), nullptr))) return hr;
    if (FAILED(hr = frame->Initialize(nullptr))) return hr;
    frame->SetSize(w, h);
    Com<IWICBitmap> bmp;
    g_wic->CreateBitmapFromMemory(w, h, GUID_WICPixelFormat24bppBGR, w * 3, (UINT)px.size(), px.data(), bmp.put());
    WICPixelFormatGUID fmt = GUID_WICPixelFormat24bppBGR;
    if (FAILED(hr = frame->SetPixelFormat(&fmt))) return hr;
    Com<IWICFormatConverter> conv;
    g_wic->CreateFormatConverter(conv.put());
    if (FAILED(hr = conv->Initialize(bmp.p, fmt, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeMedianCut))) return hr;
    if (FAILED(hr = frame->WriteSource(conv.p, nullptr))) return hr;
    if (FAILED(hr = frame->Commit())) return hr;
    if (FAILED(hr = enc->Commit())) return hr;
    enc.put(); frame.put(); stream.put();
    hr = wic_decode(path, extra);
    *extra += ", \"bytes\": " + std::to_string(file_size(path));
    return hr;
}

// ---- Media Foundation ----

std::string subtype_name(const GUID& g)
{
    struct { const GUID* id; const char* name; } known[] = {
        {&MFAudioFormat_AAC, "AAC"}, {&MFAudioFormat_MP3, "MP3"}, {&MFAudioFormat_PCM, "PCM"}, {&MFAudioFormat_Float, "Float"},
        {&MFAudioFormat_FLAC, "FLAC"}, {&MFAudioFormat_ALAC, "ALAC"}, {&MFAudioFormat_Opus, "Opus"}, {&MFAudioFormat_WMAudioV8, "WMA"},
        {&MFAudioFormat_WMAudioV9, "WMAPro"}, {&MFAudioFormat_WMAudio_Lossless, "WMALossless"}, {&MFAudioFormat_AMR_NB, "AMR-NB"},
        {&MFAudioFormat_Dolby_AC3, "AC3"}, {&MFAudioFormat_Dolby_DDPlus, "EAC3"},
        {&MFVideoFormat_H264, "H264"}, {&MFVideoFormat_HEVC, "HEVC"}, {&MFVideoFormat_VP80, "VP8"}, {&MFVideoFormat_VP90, "VP9"},
        {&MFVideoFormat_AV1, "AV1"}, {&MFVideoFormat_WMV3, "WMV9"}, {&MFVideoFormat_WVC1, "VC1"}, {&MFVideoFormat_MPEG2, "MPEG2"},
        {&MFVideoFormat_NV12, "NV12"}, {&MFVideoFormat_RGB32, "RGB32"}, {&MFVideoFormat_MJPG, "MJPG"}, {&MFVideoFormat_MP4V, "MP4V"}};
    for (auto& k : known)
        if (*k.id == g) return k.name;
    WCHAR b[64];
    StringFromGUID2(g, b, 64);
    return utf8(b).substr(1, 8);
}

void mft_list(REFGUID category, bool outputs, const char* key)
{
    printf("  \"%s\": [", key);
    IMFActivate** list = nullptr;
    UINT32 n = 0;
    MFTEnumEx(category, MFT_ENUM_FLAG_ALL, nullptr, nullptr, &list, &n);
    for (UINT32 i = 0; i < n; i++) {
        WCHAR name[256] = L"";
        list[i]->GetString(MFT_FRIENDLY_NAME_Attribute, name, 256, nullptr);
        UINT32 flags = 0;
        list[i]->GetUINT32(MF_TRANSFORM_FLAGS_Attribute, &flags);
        std::string types;
        UINT8* blob = nullptr;
        UINT32 bytes = 0;
        if (SUCCEEDED(list[i]->GetAllocatedBlob(outputs ? MFT_OUTPUT_TYPES_Attributes : MFT_INPUT_TYPES_Attributes, &blob, &bytes))) {
            auto* info = (MFT_REGISTER_TYPE_INFO*)blob;
            for (UINT32 k = 0; k < bytes / sizeof(*info); k++) types += (k ? " " : "") + subtype_name(info[k].guidSubtype);
            CoTaskMemFree(blob);
        }
        printf("%s\n    {\"name\": %s, \"types\": %s, \"hardware\": %s}", i ? "," : "", quote(name).c_str(), quote(types).c_str(),
               flags & MFT_ENUM_FLAG_HARDWARE ? "true" : "false");
        list[i]->Release();
    }
    CoTaskMemFree(list);
    printf("\n  ],\n");
}

// Writes two seconds of a tone. Bitrate 0 keeps the first type offered.
HRESULT mf_write_audio(const std::wstring& path, REFGUID container, REFGUID subtype)
{
    const UINT32 rate = 44100, ch = 2;
    HRESULT hr;
    Com<IMFMediaType> out;
    if (subtype == MFAudioFormat_PCM) {
        MFCreateMediaType(out.put());
        out->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        out->SetGUID(MF_MT_SUBTYPE, subtype);
        out->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
        out->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, rate);
        out->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, ch);
        out->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, ch * 2);
        out->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, rate * ch * 2);
    } else {
        Com<IMFCollection> types;
        if (FAILED(hr = MFTranscodeGetAudioOutputAvailableTypes(subtype, MFT_ENUM_FLAG_ALL, nullptr, types.put()))) return hr;
        DWORD n = 0;
        types->GetElementCount(&n);
        for (DWORD i = 0; i < n && !out; i++) {
            Com<IUnknown> u;
            types->GetElement(i, u.put());
            Com<IMFMediaType> t;
            if (FAILED(u->QueryInterface(__uuidof(IMFMediaType), t.put_void()))) continue;
            if (MFGetAttributeUINT32(t.p, MF_MT_AUDIO_SAMPLES_PER_SECOND, 0) == rate && MFGetAttributeUINT32(t.p, MF_MT_AUDIO_NUM_CHANNELS, 0) == ch &&
                MFGetAttributeUINT32(t.p, MF_MT_AUDIO_BITS_PER_SAMPLE, 16) == 16) {
                *out.put() = t.p;
                t.p->AddRef();
            }
        }
        if (!out) return MF_E_INVALIDMEDIATYPE;
    }
    Com<IMFAttributes> attr;
    MFCreateAttributes(attr.put(), 1);
    attr->SetGUID(MF_TRANSCODE_CONTAINERTYPE, container);
    Com<IMFSinkWriter> writer;
    if (FAILED(hr = MFCreateSinkWriterFromURL(path.c_str(), nullptr, attr.p, writer.put()))) return hr;
    DWORD stream = 0;
    if (FAILED(hr = writer->AddStream(out.p, &stream))) return hr;
    Com<IMFMediaType> in;
    MFCreateMediaType(in.put());
    in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    in->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
    in->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    in->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, rate);
    in->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, ch);
    in->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, ch * 2);
    in->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, rate * ch * 2);
    if (FAILED(hr = writer->SetInputMediaType(stream, in.p, nullptr))) return hr;
    if (FAILED(hr = writer->BeginWriting())) return hr;
    const UINT32 chunk = 4410;
    for (UINT32 k = 0; k < 20; k++) {
        Com<IMFMediaBuffer> buf;
        MFCreateMemoryBuffer(chunk * ch * 2, buf.put());
        BYTE* d = nullptr;
        buf->Lock(&d, nullptr, nullptr);
        for (UINT32 i = 0; i < chunk; i++)
            for (UINT32 c = 0; c < ch; c++) ((short*)d)[i * ch + c] = (short)(9000 * std::sin((k * chunk + i) * 0.0627));
        buf->Unlock();
        buf->SetCurrentLength(chunk * ch * 2);
        Com<IMFSample> s;
        MFCreateSample(s.put());
        s->AddBuffer(buf.p);
        s->SetSampleTime(k * 1000000LL);
        s->SetSampleDuration(1000000LL);
        if (FAILED(hr = writer->WriteSample(stream, s.p))) return hr;
    }
    return writer->Finalize();
}

HRESULT mf_write_video(const std::wstring& path, REFGUID container, REFGUID subtype, bool hardware)
{
    const UINT32 w = 1280, h = 720, fps = 30, frames = 60;
    HRESULT hr;
    Com<IMFAttributes> attr;
    MFCreateAttributes(attr.put(), 2);
    attr->SetGUID(MF_TRANSCODE_CONTAINERTYPE, container);
    attr->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, hardware);
    Com<IMFSinkWriter> writer;
    if (FAILED(hr = MFCreateSinkWriterFromURL(path.c_str(), nullptr, attr.p, writer.put()))) return hr;
    Com<IMFMediaType> out, in;
    for (auto* t : {&out, &in}) {
        MFCreateMediaType(t->put());
        (*t)->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        (*t)->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        MFSetAttributeSize(t->p, MF_MT_FRAME_SIZE, w, h);
        MFSetAttributeRatio(t->p, MF_MT_FRAME_RATE, fps, 1);
        MFSetAttributeRatio(t->p, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    }
    out->SetGUID(MF_MT_SUBTYPE, subtype);
    out->SetUINT32(MF_MT_AVG_BITRATE, 4000000);
    in->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    DWORD stream = 0;
    if (FAILED(hr = writer->AddStream(out.p, &stream))) return hr;
    if (FAILED(hr = writer->SetInputMediaType(stream, in.p, nullptr))) return hr;
    if (FAILED(hr = writer->BeginWriting())) return hr;
    const UINT32 bytes = w * h * 3 / 2;
    for (UINT32 k = 0; k < frames; k++) {
        Com<IMFMediaBuffer> buf;
        MFCreateMemoryBuffer(bytes, buf.put());
        BYTE* d = nullptr;
        buf->Lock(&d, nullptr, nullptr);
        for (UINT32 y = 0; y < h; y++) memset(d + y * w, 16 + (y + k * 4) % 220, w);
        memset(d + w * h, 128, w * h / 2);
        buf->Unlock();
        buf->SetCurrentLength(bytes);
        Com<IMFSample> s;
        MFCreateSample(s.put());
        s->AddBuffer(buf.p);
        s->SetSampleTime(k * 10000000LL / fps);
        s->SetSampleDuration(10000000LL / fps);
        if (FAILED(hr = writer->WriteSample(stream, s.p))) return hr;
    }
    return writer->Finalize();
}

// Opens the file and decodes the start of every stream.
HRESULT mf_read(const std::wstring& path, std::string* extra)
{
    Com<IMFSourceReader> r;
    HRESULT hr = MFCreateSourceReaderFromURL(path.c_str(), nullptr, r.put());
    if (FAILED(hr)) return hr;
    PROPVARIANT v;
    PropVariantInit(&v);
    r->GetPresentationAttribute((DWORD)MF_SOURCE_READER_MEDIASOURCE, MF_PD_DURATION, &v);
    *extra = "\"duration_ms\": " + std::to_string(v.vt == VT_UI8 ? v.uhVal.QuadPart / 10000 : 0) + ", \"streams\": \"";
    HRESULT worst = S_OK;
    for (DWORD i = 0; i < 8; i++) {
        Com<IMFMediaType> native;
        if (FAILED(r->GetNativeMediaType(i, 0, native.put()))) break;
        GUID major{}, sub{};
        native->GetGUID(MF_MT_MAJOR_TYPE, &major);
        native->GetGUID(MF_MT_SUBTYPE, &sub);
        const bool audio = major == MFMediaType_Audio;
        if (!audio && major != MFMediaType_Video) continue;
        // A reader that already delivered samples rejects a new selection, so open it again.
        if (FAILED(hr = MFCreateSourceReaderFromURL(path.c_str(), nullptr, r.put()))) return hr;
        r->SetStreamSelection((DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
        r->SetStreamSelection(i, TRUE);
        Com<IMFMediaType> want;
        MFCreateMediaType(want.put());
        want->SetGUID(MF_MT_MAJOR_TYPE, major);
        want->SetGUID(MF_MT_SUBTYPE, audio ? MFAudioFormat_PCM : MFVideoFormat_NV12);
        hr = r->SetCurrentMediaType(i, nullptr, want.p);
        int got = 0;
        for (int k = 0; k < 10 && SUCCEEDED(hr); k++) {
            DWORD flags = 0;
            Com<IMFSample> s;
            hr = r->ReadSample(i, 0, nullptr, &flags, nullptr, s.put());
            if (s) got++;
            if (flags & (MF_SOURCE_READERF_ENDOFSTREAM | MF_SOURCE_READERF_ERROR)) break;
        }
        if (SUCCEEDED(hr) && !got) hr = MF_E_END_OF_STREAM;
        *extra += (i ? " " : "") + subtype_name(sub) + (SUCCEEDED(hr) ? "=ok" : "=" + hex(hr));
        if (FAILED(hr)) worst = hr;
    }
    *extra += "\"";
    return worst;
}

// ---- Windows.Data.Pdf ----

const IID kIidAsyncInfo = {0x00000036, 0, 0, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};
const IID kIidPdfStatics = {0x433a0b5f, 0xc007, 0x4788, {0x90, 0xf2, 0x08, 0x14, 0x3d, 0x92, 0x25, 0x99}};
const IID kIidRandomAccessStream = {0x905a0fe1, 0xbc53, 0x11df, {0x8c, 0x49, 0x00, 0x1e, 0x4f, 0xc6, 0x86, 0xda}};

HRESULT wait_async(AsyncOp* op)
{
    Com<AsyncInfo> info;
    HRESULT hr = op->QueryInterface(kIidAsyncInfo, info.put_void());
    int status = 0;
    while (SUCCEEDED(hr) && SUCCEEDED(hr = info->get_Status(&status)) && status == 0) Sleep(1);
    if (SUCCEEDED(hr) && status != 1) info->get_ErrorCode(&hr);
    return hr;
}

struct Gpu {
    Com<ID3D11Device> d3d;
    Com<IDXGIDevice> dxgi;
    Com<ID2D1Factory1> factory;
    Com<ID2D1Device> device;
    Com<ID2D1DeviceContext> dc;
    HRESULT init(D3D_DRIVER_TYPE type)
    {
        HRESULT hr = D3D11CreateDevice(nullptr, type, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, d3d.put(), nullptr, nullptr);
        if (FAILED(hr)) return hr;
        d3d->QueryInterface(__uuidof(IDXGIDevice), dxgi.put_void());
        if (FAILED(hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), nullptr, factory.put_void()))) return hr;
        if (FAILED(hr = factory->CreateDevice(dxgi.p, device.put()))) return hr;
        return device->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, dc.put());
    }
    HRESULT target(UINT w, UINT h, ID2D1Bitmap1** bmp)
    {
        auto p = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        HRESULT hr = dc->CreateBitmap(D2D1::SizeU(w, h), nullptr, 0, &p, bmp);
        if (SUCCEEDED(hr)) dc->SetTarget(*bmp);
        return hr;
    }
    HRESULT pixels(ID2D1Bitmap1* from, UINT w, UINT h, std::vector<UINT32>* out)
    {
        auto p = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        Com<ID2D1Bitmap1> cpu;
        HRESULT hr = dc->CreateBitmap(D2D1::SizeU(w, h), nullptr, 0, &p, cpu.put());
        if (FAILED(hr) || FAILED(hr = cpu->CopyFromBitmap(nullptr, from, nullptr))) return hr;
        D2D1_MAPPED_RECT m{};
        if (FAILED(hr = cpu->Map(D2D1_MAP_OPTIONS_READ, &m))) return hr;
        out->resize((size_t)w * h);
        for (UINT y = 0; y < h; y++) memcpy(out->data() + (size_t)y * w, m.bits + (size_t)y * m.pitch, w * 4);
        return cpu->Unmap();
    }
};

const char kPdf[] =
    "%PDF-1.4\n"
    "1 0 obj<</Type/Catalog/Pages 2 0 R>>endobj\n"
    "2 0 obj<</Type/Pages/Kids[3 0 R]/Count 1>>endobj\n"
    "3 0 obj<</Type/Page/Parent 2 0 R/MediaBox[0 0 200 200]/Contents 4 0 R/Resources<<>>>>endobj\n"
    "4 0 obj<</Length 26>>stream\n"
    "1 0 0 rg 0 0 200 200 re f \n"
    "endstream endobj\n"
    "xref\n"
    "0 5\n"
    "0000000000 65535 f \n"
    "0000000009 00000 n \n"
    "0000000052 00000 n \n"
    "0000000101 00000 n \n"
    "0000000193 00000 n \n"
    "trailer<</Size 5/Root 1 0 R>>\n"
    "startxref\n"
    "264\n"
    "%%EOF\n";

HRESULT pdf_render(D3D_DRIVER_TYPE type, std::string* extra)
{
    HSTRING name = nullptr;
    const wchar_t* cls = L"Windows.Data.Pdf.PdfDocument";
    WindowsCreateString(cls, (UINT32)wcslen(cls), &name);
    Com<PdfDocumentStatics> statics;
    HRESULT hr = RoGetActivationFactory(name, kIidPdfStatics, statics.put_void());
    WindowsDeleteString(name);
    if (FAILED(hr)) return hr;
    Com<IStream> mem;
    *mem.put() = SHCreateMemStream((const BYTE*)kPdf, sizeof kPdf - 1);
    Com<IInspectable> ras;
    if (FAILED(hr = CreateRandomAccessStreamOverStream(mem.p, BSOS_DEFAULT, kIidRandomAccessStream, ras.put_void()))) return hr;
    Com<AsyncOp> op;
    if (FAILED(hr = statics->LoadFromStreamAsync(ras.p, op.put())) || FAILED(hr = wait_async(op.p))) return hr;
    Com<PdfDocument> doc;
    if (FAILED(hr = op->GetResults(doc.put_void()))) return hr;
    UINT32 pages = 0;
    doc->get_PageCount(&pages);
    Com<IInspectable> page;
    if (FAILED(hr = doc->GetPage(0, page.put()))) return hr;
    Gpu gpu;
    if (FAILED(hr = gpu.init(type))) return hr;
    using CreateFn = HRESULT(WINAPI*)(IDXGIDevice*, PdfRendererNative**);
    auto create = (CreateFn)(void*)GetProcAddress(LoadLibraryW(L"Windows.Data.Pdf.dll"), "PdfCreateRenderer");
    if (!create) return HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    Com<PdfRendererNative> renderer;
    if (FAILED(hr = create(gpu.dxgi.p, renderer.put()))) return hr;
    Com<ID2D1Bitmap1> bmp;
    if (FAILED(hr = gpu.target(100, 100, bmp.put()))) return hr;
    PdfRenderParams params{{0, 0, 0, 0}, 100, 100, {1, 1, 1, 1}, TRUE};
    gpu.dc->BeginDraw();
    hr = renderer->RenderPageToDeviceContext(page.p, gpu.dc.p, &params);
    HRESULT end = gpu.dc->EndDraw();
    if (FAILED(hr) || FAILED(hr = end)) return hr;
    std::vector<UINT32> px;
    if (FAILED(hr = gpu.pixels(bmp.p, 100, 100, &px))) return hr;
    *extra = "\"pages\": " + std::to_string(pages) + ", \"red\": " + (px[50 * 100 + 50] == 0xFFFF0000 ? "true" : "false");
    return px[50 * 100 + 50] == 0xFFFF0000 ? S_OK : E_FAIL;
}

// ---- SVG in Direct2D ----

struct SvgCase { const char* name; const char* body; UINT32 expect; };
const SvgCase kSvg[] = {
    {"shape", "<rect width='100' height='100' fill='#ff0000'/>", 0xFFFF0000},
    {"path_transform", "<g transform='translate(50 50) scale(2)'><path d='M-25-25H25V25H-25Z' fill='#00ff00'/></g>", 0xFF00FF00},
    {"linear_gradient", "<defs><linearGradient id='g'><stop offset='0' stop-color='#0000ff'/><stop offset='1' stop-color='#0000ff'/></linearGradient></defs><rect width='100' height='100' fill='url(#g)'/>", 0xFF0000FF},
    {"use", "<defs><rect id='r' width='100' height='100' fill='#ff0000'/></defs><use href='#r'/>", 0xFFFF0000},
    {"use_xlink", "<defs><rect id='r' width='100' height='100' fill='#ff0000'/></defs><use xmlns:xlink='http://www.w3.org/1999/xlink' xlink:href='#r'/>", 0xFFFF0000},
    {"clip_path", "<clipPath id='c'><rect width='100' height='100'/></clipPath><rect width='100' height='100' fill='#ff0000' clip-path='url(#c)'/>", 0xFFFF0000},
    {"css_style_attribute", "<rect width='100' height='100' style='fill:#ff0000'/>", 0xFFFF0000},
    {"css_style_element", "<style>.a{fill:#ff0000}</style><rect class='a' width='100' height='100'/>", 0xFFFF0000},
    {"text", "<text x='-20' y='110' font-size='300' font-family='Segoe UI' fill='#ff0000'>\xE2\x96\x88</text>", 0xFFFF0000},
    {"mask", "<mask id='m'><rect width='100' height='100' fill='white'/></mask><rect width='100' height='100' fill='#ff0000' mask='url(#m)'/>", 0xFFFF0000},
    {"filter", "<filter id='f'><feOffset dx='0' dy='0'/></filter><rect width='100' height='100' fill='#ff0000' filter='url(#f)'/>", 0xFFFF0000}};

void svg_tests()
{
    printf("  \"svg\": {");
    Gpu gpu;
    HRESULT hr = gpu.init(D3D_DRIVER_TYPE_WARP);
    Com<ID2D1DeviceContext5> dc5;
    if (SUCCEEDED(hr)) hr = gpu.dc->QueryInterface(__uuidof(ID2D1DeviceContext5), dc5.put_void());
    bool first = true;
    for (auto& t : kSvg) {
        Clock clock;
        HRESULT r = hr;
        std::string svg = "<svg xmlns='http://www.w3.org/2000/svg' width='100' height='100' viewBox='0 0 100 100'>" + std::string(t.body) + "</svg>";
        std::string extra;
        if (SUCCEEDED(r)) {
            Com<IStream> mem;
            *mem.put() = SHCreateMemStream((const BYTE*)svg.data(), (UINT)svg.size());
            Com<ID2D1SvgDocument> doc;
            r = dc5->CreateSvgDocument(mem.p, D2D1::SizeF(100, 100), doc.put());
            if (SUCCEEDED(r)) {
                Com<ID2D1Bitmap1> bmp;
                gpu.target(100, 100, bmp.put());
                dc5->BeginDraw();
                dc5->Clear(D2D1::ColorF(0, 0, 0, 0));
                dc5->DrawSvgDocument(doc.p);
                r = dc5->EndDraw();
                std::vector<UINT32> px;
                if (SUCCEEDED(r)) r = gpu.pixels(bmp.p, 100, 100, &px);
                if (SUCCEEDED(r)) {
                    char b[40];
                    snprintf(b, sizeof b, "\"pixel\": \"%08X\"", px[5050]);
                    extra = b;
                    if (px[5050] != t.expect) r = E_FAIL;
                }
            }
        }
        printf("%s\n    \"%s\": %s", first ? "" : ",", t.name, result(r, clock.ms(), extra).c_str());
        first = false;
    }
    printf("\n  },\n");
}

// ---- Print to PDF and tar.exe ----

HRESULT print_pdf(const std::wstring& path, std::string* extra)
{
    HDC dc = CreateDCW(L"WINSPOOL", L"Microsoft Print to PDF", nullptr, nullptr);
    if (!dc) return HRESULT_FROM_WIN32(GetLastError() ? GetLastError() : ERROR_INVALID_PRINTER_NAME);
    DOCINFOW info{sizeof info, L"probe", path.c_str(), nullptr, 0};
    HRESULT hr = S_OK;
    if (StartDocW(dc, &info) <= 0) hr = HRESULT_FROM_WIN32(GetLastError());
    else {
        StartPage(dc);
        const wchar_t text[] = L"Gda\u0144sk \u6771\u4EAC";
        TextOutW(dc, 300, 300, text, (int)wcslen(text));
        EndPage(dc);
        EndDoc(dc);
        // The spooler writes the file later.
        long long size = -1;
        for (int i = 0; i < 1000; i++) {
            Sleep(10);
            HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
            if (f != INVALID_HANDLE_VALUE) { size = file_size(path); CloseHandle(f); if (size > 0) break; }
        }
        if (size <= 0) hr = HRESULT_FROM_WIN32(ERROR_TIMEOUT);
        *extra = "\"bytes\": " + std::to_string(size);
    }
    DeleteDC(dc);
    return hr;
}

int run(std::wstring cmd, const std::wstring& dir, std::string* output)
{
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    CreatePipe(&rd, &wr, &sa, 0);
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = si.hStdError = wr;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, dir.c_str(), &si, &pi)) { CloseHandle(rd); CloseHandle(wr); return -1; }
    CloseHandle(wr);
    char b[1024];
    DWORD n = 0;
    while (ReadFile(rd, b, sizeof b, &n, nullptr) && n) output->append(b, n);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(rd); CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    return (int)code;
}

void tar_tests(const std::wstring& dir)
{
    WCHAR sys[MAX_PATH];
    GetSystemDirectoryW(sys, MAX_PATH);
    const std::wstring tar = L"\"" + std::wstring(sys) + L"\\tar.exe\" ";
    std::string version;
    int code = run(tar + L"--version", dir, &version);
    while (!version.empty() && (version.back() == '\n' || version.back() == '\r' || version.back() == ' ')) version.pop_back();
    printf("  \"tar\": {\"version\": %s", quote(code == 0 ? version : "missing").c_str());
    HANDLE f = CreateFileW((dir + L"\\payload.txt").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    DWORD n = 0;
    for (int i = 0; i < 2000; i++) WriteFile(f, "LightConvert payload line\r\n", 27, &n, nullptr);
    CloseHandle(f);
    struct { const wchar_t* ext; const wchar_t* args; } cases[] = {
        {L"tar", L"-cf"}, {L"tgz", L"-czf"}, {L"7z", L"--format=7zip -cf"}, {L"zip", L"--format=zip -cf"},
        {L"txz", L"-cJf"}, {L"tbz2", L"-cjf"}, {L"tzst", L"--zstd -cf"}};
    for (auto& c : cases) {
        Clock clock;
        std::string log, list;
        const std::wstring name = std::wstring(L"probe.") + c.ext;
        DeleteFileW((dir + L"\\" + name).c_str());
        const bool made = run(tar + c.args + L" " + name + L" payload.txt", dir, &log) == 0 && file_size(dir + L"\\" + name) > 0;
        const bool listed = made && run(tar + L"-tf " + name, dir, &list) == 0 && list.find("payload.txt") != std::string::npos;
        printf(",\n    \"%s\": {\"write\": %s, \"read\": %s, \"bytes\": %lld, \"ms\": %.1f, \"log\": %s}", utf8(c.ext).c_str(), made ? "true" : "false",
               listed ? "true" : "false", file_size(dir + L"\\" + name), clock.ms(), quote(log).c_str());
    }
    printf("\n  },\n");
}

} // namespace

extern "C" int wmain(int argc, wchar_t** argv)
{
    if (argc < 2) { fprintf(stderr, "usage: probe.exe <work-dir> [samples-dir]\n"); return 2; }
    WCHAR full[MAX_PATH];
    GetFullPathNameW(argv[1], MAX_PATH, full, nullptr);
    setvbuf(stdout, nullptr, _IONBF, 0);
    const std::wstring dir = full;
    CreateDirectoryW(dir.c_str(), nullptr);
    RoInitialize(RO_INIT_MULTITHREADED);
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, __uuidof(IWICImagingFactory), (void**)&g_wic);
    const HRESULT mf = MFStartup(MF_VERSION, MFSTARTUP_FULL);

    printf("{\n");
    wic_list(WICDecoder, "wic_decoders");
    wic_list(WICEncoder, "wic_encoders");
    struct { const wchar_t* ext; const GUID* id; } images[] = {
        {L"png", &GUID_ContainerFormatPng}, {L"jpg", &GUID_ContainerFormatJpeg}, {L"gif", &GUID_ContainerFormatGif}, {L"bmp", &GUID_ContainerFormatBmp},
        {L"tiff", &GUID_ContainerFormatTiff}, {L"dds", &GUID_ContainerFormatDds}, {L"heic", &GUID_ContainerFormatHeif}, {L"webp", &GUID_ContainerFormatWebp},
        {L"jxr", &GUID_ContainerFormatWmp}};
    printf("  \"wic_write\": {");
    for (auto& i : images) {
        Clock clock;
        std::string extra;
        HRESULT hr = wic_encode(dir + L"\\wic." + i.ext, *i.id, &extra);
        printf("%s\n    \"%s\": %s", &i == images ? "" : ",", utf8(i.ext).c_str(), result(hr, clock.ms(), extra).c_str());
    }
    printf("\n  },\n  \"media_foundation\": %s,\n", SUCCEEDED(mf) ? "true" : "false");
    mft_list(MFT_CATEGORY_AUDIO_ENCODER, true, "mf_audio_encoders");
    mft_list(MFT_CATEGORY_VIDEO_ENCODER, true, "mf_video_encoders");
    mft_list(MFT_CATEGORY_AUDIO_DECODER, false, "mf_audio_decoders");
    mft_list(MFT_CATEGORY_VIDEO_DECODER, false, "mf_video_decoders");

    struct { const wchar_t* name; const GUID* container; const GUID* subtype; } audio[] = {
        {L"aac.m4a", &MFTranscodeContainerType_MPEG4, &MFAudioFormat_AAC}, {L"alac.m4a", &MFTranscodeContainerType_MPEG4, &MFAudioFormat_ALAC},
        {L"tone.mp3", &MFTranscodeContainerType_MP3, &MFAudioFormat_MP3}, {L"tone.flac", &MFTranscodeContainerType_FLAC, &MFAudioFormat_FLAC},
        {L"tone.wma", &MFTranscodeContainerType_ASF, &MFAudioFormat_WMAudioV8}, {L"tone.wav", &MFTranscodeContainerType_WAVE, &MFAudioFormat_PCM},
        {L"tone.aac", &MFTranscodeContainerType_ADTS, &MFAudioFormat_AAC}};
    printf("  \"mf_write\": {");
    for (auto& a : audio) {
        Clock clock;
        const std::wstring path = dir + L"\\" + a.name;
        std::string extra;
        HRESULT hr = mf_write_audio(path, *a.container, *a.subtype);
        const double ms = clock.ms();
        if (SUCCEEDED(hr)) hr = mf_read(path, &extra);
        printf("%s\n    \"%s\": %s", &a == audio ? "" : ",", utf8(a.name).c_str(), result(hr, ms, extra).c_str());
    }
    struct { const wchar_t* name; const GUID* container; const GUID* subtype; bool hw; } video[] = {
        {L"h264.mp4", &MFTranscodeContainerType_MPEG4, &MFVideoFormat_H264, false}, {L"h264-gpu.mp4", &MFTranscodeContainerType_MPEG4, &MFVideoFormat_H264, true},
        {L"hevc.mp4", &MFTranscodeContainerType_MPEG4, &MFVideoFormat_HEVC, false}, {L"hevc-gpu.mp4", &MFTranscodeContainerType_MPEG4, &MFVideoFormat_HEVC, true},
        {L"av1-gpu.mp4", &MFTranscodeContainerType_MPEG4, &MFVideoFormat_AV1, true}, {L"wmv9.wmv", &MFTranscodeContainerType_ASF, &MFVideoFormat_WMV3, false}};
    for (auto& v : video) {
        Clock clock;
        const std::wstring path = dir + L"\\" + v.name;
        std::string extra;
        HRESULT hr = mf_write_video(path, *v.container, *v.subtype, v.hw);
        const double ms = clock.ms();
        if (SUCCEEDED(hr)) hr = mf_read(path, &extra);
        printf(",\n    \"%s\": %s", utf8(v.name).c_str(), result(hr, ms, extra).c_str());
    }
    printf("\n  },\n");

    tar_tests(dir);
    svg_tests();
    std::string extra;
    Clock pdf_clock;
    HRESULT hr = pdf_render(D3D_DRIVER_TYPE_HARDWARE, &extra);
    printf("  \"pdf_render\": %s,\n", result(hr, pdf_clock.ms(), extra).c_str());
    Clock warp_clock;
    extra.clear();
    hr = pdf_render(D3D_DRIVER_TYPE_WARP, &extra);
    printf("  \"pdf_render_software\": %s,\n", result(hr, warp_clock.ms(), extra).c_str());
    Clock print_clock;
    extra.clear();
    hr = print_pdf(dir + L"\\print.pdf", &extra);
    printf("  \"print_to_pdf\": %s,\n", result(hr, print_clock.ms(), extra).c_str());
    HMODULE fontsub = LoadLibraryW(L"fontsub.dll");
    printf("  \"font_subset\": %s,\n", fontsub && GetProcAddress(fontsub, "CreateFontPackage") ? "true" : "false");

    printf("  \"samples\": {");
    if (argc > 2) {
        WIN32_FIND_DATAW fd;
        const std::wstring samples = argv[2];
        HANDLE find = FindFirstFileW((samples + L"\\*").c_str(), &fd);
        bool first = true;
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            const std::wstring path = samples + L"\\" + fd.cFileName;
            std::string a, b;
            Clock clock;
            HRESULT image = wic_decode(path, &a);
            const double wic_ms = clock.ms();
            Clock media_clock;
            HRESULT media = SUCCEEDED(image) ? S_OK : mf_read(path, &b);
            printf("%s\n    %s: %s", first ? "" : ",", quote(file_name(path)).c_str(),
                   SUCCEEDED(image) ? result(image, wic_ms, "\"engine\": \"WIC\", " + a).c_str()
                                    : result(media, media_clock.ms(), "\"engine\": \"MF\", \"wic\": \"" + hex(image) + "\"" + (b.empty() ? "" : ", " + b)).c_str());
            first = false;
        } while (FindNextFileW(find, &fd));
        FindClose(find);
    }
    printf("\n  }\n}\n");
    fflush(stdout);
    ExitProcess(0);
}
