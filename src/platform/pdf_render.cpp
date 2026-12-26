#include <d2d1_1.h>
#include <d3d11.h>
#include <inspectable.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <memory>

#include "document_io.h"
#include "engines.h"
#include "image.h"
#include "pdf_pages.h"
#include "pdf_process.h"
#include "webp.h"

// Windows.Data.Pdf, declared by hand because MinGW has no header for it.
struct PdfAsyncOp : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE put_Completed(void*) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Completed(void**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetResults(void**) = 0;
};
struct PdfAsyncInfo : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_Id(UINT32*) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Status(int*) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_ErrorCode(HRESULT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE Cancel() = 0;
    virtual HRESULT STDMETHODCALLTYPE Close() = 0;
};
struct PdfPageSize {
    float width, height; // 1/96 inch
};
struct PdfPage : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE RenderToStreamAsync(void*, void**) = 0;
    virtual HRESULT STDMETHODCALLTYPE RenderWithOptionsToStreamAsync(void*, void*, void**) = 0;
    virtual HRESULT STDMETHODCALLTYPE PreparePageAsync(void**) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Index(UINT32*) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Size(PdfPageSize*) = 0; // as it is seen, already turned
};
struct PdfDocument : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE GetPage(UINT32, IInspectable**) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_PageCount(UINT32*) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_IsPasswordProtected(boolean*) = 0;
};
struct PdfDocumentStatics : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE LoadFromFileAsync(IInspectable*, PdfAsyncOp**) = 0;
    virtual HRESULT STDMETHODCALLTYPE LoadFromFileWithPasswordAsync(IInspectable*, HSTRING, PdfAsyncOp**) = 0;
    virtual HRESULT STDMETHODCALLTYPE LoadFromStreamAsync(IInspectable*, PdfAsyncOp**) = 0;
    virtual HRESULT STDMETHODCALLTYPE LoadFromStreamWithPasswordAsync(IInspectable*, HSTRING, PdfAsyncOp**) = 0;
};
struct PdfDrawParams {
    D2D_RECT_F source;
    UINT32 width, height;
    D2D1_COLOR_F background;
    BOOLEAN ignore_high_contrast;
};
struct PdfNativeRenderer : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE RenderPageToSurface(IUnknown*, IDXGISurface*, POINT, PdfDrawParams*) = 0;
    virtual HRESULT STDMETHODCALLTYPE RenderPageToDeviceContext(IUnknown*, ID2D1DeviceContext*, PdfDrawParams*) = 0;
};

static const IID kIidAsyncInfo = {0x00000036, 0, 0, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};
static const IID kIidPdfStatics = {0x433a0b5f, 0xc007, 0x4788, {0x90, 0xf2, 0x08, 0x14, 0x3d, 0x92, 0x25, 0x99}};
static const IID kIidPdfPage = {0x9db4b0c8, 0x5320, 0x4cfc, {0xad, 0x76, 0x49, 0x3f, 0xda, 0xd0, 0xe5, 0x94}};
// A file that the other process opened. It does not close it.
class HandleStream : public StreamBase {
public:
    explicit HandleStream(HANDLE file, uint64_t at = 0) : file_(file), at_(at) {}
    HRESULT STDMETHODCALLTYPE Read(void* data, ULONG size, ULONG* read) override
    {
        OVERLAPPED o = place();
        DWORD n = 0;
        const HRESULT hr = ReadFile(file_, data, size, &n, &o) || GetLastError() == ERROR_HANDLE_EOF ? S_OK : HRESULT_FROM_WIN32(GetLastError());
        at_ += n;
        if (read)
            *read = n;
        return hr;
    }
    HRESULT STDMETHODCALLTYPE Write(const void* data, ULONG size, ULONG* written) override
    {
        OVERLAPPED o = place();
        DWORD n = 0;
        const HRESULT hr = WriteFile(file_, data, size, &n, &o) ? S_OK : HRESULT_FROM_WIN32(GetLastError());
        at_ += n;
        if (written)
            *written = n;
        return hr;
    }
    HRESULT STDMETHODCALLTYPE Seek(LARGE_INTEGER move, DWORD from, ULARGE_INTEGER* now) override
    {
        LARGE_INTEGER base{};
        if (from == STREAM_SEEK_CUR)
            base.QuadPart = (LONGLONG)at_;
        else if (from == STREAM_SEEK_END && !GetFileSizeEx(file_, &base))
            return HRESULT_FROM_WIN32(GetLastError());
        if (base.QuadPart + move.QuadPart < 0)
            return STG_E_INVALIDFUNCTION;
        at_ = (uint64_t)(base.QuadPart + move.QuadPart);
        if (now)
            now->QuadPart = at_;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetSize(ULARGE_INTEGER size) override
    {
        FILE_END_OF_FILE_INFO end;
        end.EndOfFile.QuadPart = (LONGLONG)size.QuadPart;
        return SetFileInformationByHandle(file_, FileEndOfFileInfo, &end, sizeof end) ? S_OK : HRESULT_FROM_WIN32(GetLastError());
    }
    HRESULT STDMETHODCALLTYPE Stat(STATSTG* stat, DWORD) override
    {
        LARGE_INTEGER size{};
        *stat = STATSTG();
        stat->type = STGTY_STREAM;
        const bool ok = GetFileSizeEx(file_, &size);
        stat->cbSize.QuadPart = (ULONGLONG)size.QuadPart;
        return ok ? S_OK : HRESULT_FROM_WIN32(GetLastError());
    }
    HRESULT STDMETHODCALLTYPE Clone(IStream** to) override
    {
        *to = new HandleStream(file_, at_);
        return S_OK;
    }

private:
    OVERLAPPED place() const
    {
        OVERLAPPED o{};
        o.Offset = (DWORD)at_;
        o.OffsetHigh = (DWORD)(at_ >> 32);
        return o;
    }
    const HANDLE file_;
    uint64_t at_;
};

static const IID kIidRandomAccessStream = {0x905a0fe1, 0xbc53, 0x11df, {0x8c, 0x49, 0x00, 0x1e, 0x4f, 0xc6, 0x86, 0xda}};

// Direct2D cannot draw more than 16384 in one direction, nor WebP have more than this one. The
// total keeps the memory of a page under a gigabyte.
static const double kMostSide = 16383, kMostPixels = 110e6;
static const int kPixelBytes = 8; // measured: 4 of the target, 3 of the result and a bit more
// WebP without loss needs from 17 to 42 more for each pixel, so its pages are smaller.
static const double kMostLosslessPixels = 50e6;

// Only one page is drawn at a time in a process. Windows.Data.Pdf creates decoders and color
// profiles when a page first needs them, and not safely: when threads do it together the program
// can crash or hang inside windowscodecs.dll (8 of 386 runs with 12 threads that start together,
// 0 of 417 with this lock). Copying and encoding stay parallel.
static SRWLOCK drawing = SRWLOCK_INIT;

namespace {

HRESULT wait(PdfAsyncOp* op)
{
    Com<PdfAsyncInfo> info;
    HRESULT hr = op->QueryInterface(kIidAsyncInfo, info.put_void());
    int status = 0; // started
    while (SUCCEEDED(hr) && SUCCEEDED(hr = info->get_Status(&status)) && !status)
        Sleep(1);
    if (SUCCEEDED(hr) && status != 1) { // not completed
        info->get_ErrorCode(&hr);
        if (SUCCEEDED(hr))
            hr = E_FAIL;
    }
    return hr;
}

// Looks for pages of text and simple drawings: up to 256 colors, and most pixels as the one before.
class FlatLook {
public:
    void row(const uint32_t* p, UINT w)
    {
        for (UINT x = 0; x < w; x++)
            if (!x || p[x] != p[x - 1]) {
                changes_++;
                if (count_ <= 256)
                    add(p[x] | 0xFF000000);
            }
    }
    bool flat(double pixels) const { return count_ <= 256 && (double)changes_ < pixels * 0.3; }

private:
    void add(uint32_t color)
    {
        uint32_t at = color * 0x9E3779B1u >> 22;
        while (colors_[at] && colors_[at] != color)
            at = (at + 1) % 1024;
        count_ += !colors_[at];
        colors_[at] = color;
    }
    uint32_t colors_[1024] = {}; // 0 is a free place
    int count_ = 0;
    uint64_t changes_ = 0;
};

// A document with its own device. Each thread has one.
class PdfView {
public:
    bool open(HANDLE pdf, const std::wstring& password, std::wstring* error);
    bool start(std::wstring* error);
    int pages() const { return (int)count_; }
    bool draw(int index, const Job& job, Picture* out, bool* smaller, std::wstring* error);

    // The page and its size in pixels.
    struct Size {
        UINT w = 0, h = 0;
        double dpi = 0;
        bool smaller = false; // than the options ask for
    };
    bool measure(int index, const Job& job, Com<IInspectable>* page, Size* size, std::wstring* error);

private:
    Com<PdfDocument> doc_;
    UINT32 count_ = 0;
    Com<ID3D11DeviceContext> gpu_;
    Com<ID2D1Device> device_;
    Com<ID2D1DeviceContext> dc_;
    Com<PdfNativeRenderer> renderer_;
};

bool PdfView::open(HANDLE pdf, const std::wstring& password, std::wstring* error)
{
    const auto stream = system_function_as<HRESULT(WINAPI*)(IStream*, int, REFIID, void**)>(L"shcore.dll", "CreateRandomAccessStreamOverStream");
    Com<IStream> bytes;
    *bytes.put() = new HandleStream(pdf);
    Com<IInspectable> file;
    HRESULT hr = stream ? stream(bytes.get(), 0, kIidRandomAccessStream, file.put_void()) : E_NOTIMPL;
    if (FAILED(hr)) {
        *error = error_text(hr);
        return false;
    }
    using MakeString = HRESULT(WINAPI*)(const wchar_t*, UINT32, HSTRING*);
    using DropString = HRESULT(WINAPI*)(HSTRING);
    const auto make = system_function_as<MakeString>(L"combase.dll", "WindowsCreateString");
    const auto drop = system_function_as<DropString>(L"combase.dll", "WindowsDeleteString");
    const auto factory = system_function_as<HRESULT(WINAPI*)(HSTRING, REFIID, void**)>(L"combase.dll", "RoGetActivationFactory");
    Com<PdfDocumentStatics> statics;
    HSTRING name = nullptr;
    const std::wstring type = L"Windows.Data.Pdf.PdfDocument";
    if (!make || !drop || !factory || FAILED(make(type.c_str(), (UINT32)type.size(), &name))) {
        *error = L"This Windows cannot open PDF files";
        return false;
    }
    hr = factory(name, kIidPdfStatics, statics.put_void());
    drop(name);
    if (FAILED(hr)) {
        *error = L"This Windows cannot open PDF files. Editions without media features need the Media Feature Pack";
        return false;
    }
    Com<PdfAsyncOp> op;
    if (password.empty()) {
        hr = statics->LoadFromStreamAsync(file.get(), op.put());
    } else {
        HSTRING secret = nullptr;
        if (SUCCEEDED(hr = make(password.c_str(), (UINT32)password.size(), &secret)))
            hr = statics->LoadFromStreamWithPasswordAsync(file.get(), secret, op.put());
        drop(secret);
    }
    if (SUCCEEDED(hr))
        hr = wait(op.get());
    if (SUCCEEDED(hr))
        hr = op->GetResults(doc_.put_void());
    if (SUCCEEDED(hr) && !doc_)
        hr = E_FAIL;
    if (SUCCEEDED(hr))
        hr = doc_->get_PageCount(&count_);
    if (hr == HRESULT_FROM_WIN32(ERROR_WRONG_PASSWORD))
        *error = password.empty() ? L"The PDF needs a password" : L"The password of the PDF is not correct";
    else if (hr == (HRESULT)0x80048040) // Windows cannot open them, not even with the password
        *error = L"Windows cannot open PDF files with AES-256 encryption. Save a copy without a password in another program and use that one";
    else if (hr == E_FAIL || (hr & 0xFFFFFF00) == 0x80048000) // the errors of the PDF component
        *error = L"The PDF is damaged or uses something that Windows cannot open";
    else if (FAILED(hr))
        *error = error_text(hr);
    else if (!count_)
        *error = L"The PDF has no pages";
    return SUCCEEDED(hr) && count_;
}

// Always the software device. For 24 pages at 150 dpi it takes 0.85 s and the graphics card
// 0.97 s: the card saves 3 ms for each page but needs 170 ms to start, and with several
// threads the distance grows.
bool PdfView::start(std::wstring* error)
{
    const auto make_d3d = system_function_as<PFN_D3D11_CREATE_DEVICE>(L"d3d11.dll", "D3D11CreateDevice");
    const auto make_d2d = system_function_as<HRESULT(WINAPI*)(D2D1_FACTORY_TYPE, REFIID, const D2D1_FACTORY_OPTIONS*, void**)>(L"d2d1.dll", "D2D1CreateFactory");
    const auto make_renderer = system_function_as<HRESULT(WINAPI*)(IDXGIDevice*, PdfNativeRenderer**)>(L"Windows.Data.Pdf.dll", "PdfCreateRenderer");
    Com<ID3D11Device> d3d;
    Com<ID2D1Factory1> factory;
    HRESULT hr = make_d3d && make_d2d && make_renderer ? S_OK : HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    if (SUCCEEDED(hr))
        hr = make_d3d(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, d3d.put(), nullptr, gpu_.put());
    const Com<IDXGIDevice> dxgi = d3d.as<IDXGIDevice>();
    if (SUCCEEDED(hr))
        hr = make_d2d(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), nullptr, factory.put_void());
    if (SUCCEEDED(hr))
        hr = factory->CreateDevice(dxgi.get(), device_.put());
    if (SUCCEEDED(hr))
        hr = device_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, dc_.put());
    if (SUCCEEDED(hr))
        hr = make_renderer(dxgi.get(), renderer_.put());
    if (FAILED(hr))
        *error = error_text(hr);
    return SUCCEEDED(hr);
}

bool PdfView::measure(int index, const Job& job, Com<IInspectable>* any, Size* out, std::wstring* error)
{
    const Options& o = job.options;
    Com<PdfPage> page;
    PdfPageSize size{};
    HRESULT hr = doc_->GetPage((UINT32)index, any->put());
    if (SUCCEEDED(hr))
        hr = (*any)->QueryInterface(kIidPdfPage, page.put_void());
    if (SUCCEEDED(hr))
        hr = page->get_Size(&size);
    if (FAILED(hr) || !(size.width > 0 && size.height > 0 && size.width < 1e7f && size.height < 1e7f)) {
        *error = L"Page " + std::to_wstring(index + 1) + L" of the PDF is damaged";
        return false;
    }
    double k = std::min(std::max(o.dpi, 10), 2400) / 96.0;
    const double pixels = webp_memory(job) > 1 ? kMostLosslessPixels : kMostPixels;
    const double side = std::max(size.width, size.height), most = std::min(kMostSide / side, std::sqrt(pixels / ((double)size.width * size.height)));
    if (o.max_side > 0)
        k = std::min(k, o.max_side / side);
    out->smaller = k > most;
    k = std::min(k, most);
    out->w = (UINT)std::max(1.0, std::floor(size.width * k + 0.5));
    out->h = (UINT)std::max(1.0, std::floor(size.height * k + 0.5));
    out->dpi = k * 96;
    return true;
}

bool PdfView::draw(int index, const Job& job, Picture* out, bool* smaller, std::wstring* error)
{
    Com<IInspectable> page;
    Size size;
    if (!measure(index, job, &page, &size, error))
        return false;
    const UINT w = size.w, h = size.h;
    *smaller = size.smaller;
    const D2D1_PIXEL_FORMAT format = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
    Com<ID2D1Bitmap1> target, copy;
    D2D1_MAPPED_RECT m{};
    HRESULT hr = dc_->CreateBitmap(D2D1::SizeU(w, h), nullptr, 0, D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET, format), target.put());
    if (SUCCEEDED(hr)) {
        PdfDrawParams params{{0, 0, 0, 0}, w, h, {1, 1, 1, 1}, TRUE};
        dc_->SetTarget(target.get());
        dc_->BeginDraw();
        dc_->Clear(D2D1::ColorF(1, 1, 1, 1));
        AcquireSRWLockExclusive(&drawing);
        hr = renderer_->RenderPageToDeviceContext(page.get(), dc_.get(), &params);
        const HRESULT end = dc_->EndDraw();
        ReleaseSRWLockExclusive(&drawing);
        dc_->SetTarget(nullptr);
        hr = FAILED(hr) ? hr : end;
    }
    // The page comes back in bands, so a big one is not in memory once more.
    const UINT band = std::min(h, 8000000 / w + 1);
    if (SUCCEEDED(hr))
        hr = dc_->CreateBitmap(D2D1::SizeU(w, band), nullptr, 0, D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW, format), copy.put());
    UINT have = h; // the first row of the band in memory
    const auto row = [&](UINT y) -> const uint32_t* {
        const UINT first = y / band * band;
        if (SUCCEEDED(hr) && have != first) {
            if (have != h)
                copy->Unmap();
            have = h;
            const D2D1_RECT_U part{0, first, w, std::min(h, first + band)};
            hr = copy->CopyFromBitmap(nullptr, target.get(), &part);
            if (SUCCEEDED(hr))
                hr = copy->Map(D2D1_MAP_OPTIONS_READ, &m);
            if (SUCCEEDED(hr))
                have = first;
        }
        return SUCCEEDED(hr) ? (const uint32_t*)(m.bits + (size_t)(y - first) * m.pitch) : nullptr;
    };
    // Most pages are only text. In gray they are smaller and faster to write.
    bool gray = true;
    const uint32_t* p;
    for (UINT y = 0; y < h && gray && (p = row(y)); y++) {
        uint32_t differ = 0;
        for (UINT x = 0; x < w; x++)
            differ |= (p[x] ^ p[x] >> 8) & 0xFFFF;
        gray = !differ;
    }
    const UINT bytes = gray ? 1 : 3;
    Com<IWICBitmap> bitmap;
    Com<IWICBitmapLock> lock;
    UINT stride = 0, room = 0;
    BYTE* to = nullptr;
    if (SUCCEEDED(hr))
        hr = wic()->CreateBitmap(w, h, gray ? GUID_WICPixelFormat8bppGray : GUID_WICPixelFormat24bppBGR, WICBitmapCacheOnLoad, bitmap.put());
    if (SUCCEEDED(hr))
        hr = bitmap->Lock(nullptr, WICBitmapLockWrite, lock.put());
    if (SUCCEEDED(hr))
        hr = lock->GetStride(&stride);
    if (SUCCEEDED(hr))
        hr = lock->GetDataPointer(&room, &to);
    if (SUCCEEDED(hr) && room < (size_t)stride * (h - 1) + (size_t)w * bytes)
        hr = E_UNEXPECTED;
    FlatLook look;
    const bool may_be_flat = job.to == Fmt::Webp && (double)w * h <= kMostLosslessPixels;
    for (UINT y = 0; y < h && (p = row(y)); y++) {
        uint8_t* q = to + (size_t)y * stride;
        if (may_be_flat)
            look.row(p, w);
        if (gray) {
            for (UINT x = 0; x < w; x++)
                q[x] = (uint8_t)p[x];
        } else {
            for (UINT x = 0; x + 1 < w; x++, q += 3) // four bytes at a time, except the last
                memcpy(q, p + x, 4);
            memcpy(q, p + w - 1, 3);
        }
    }
    lock.reset();
    if (have != h)
        copy->Unmap();
    target.reset();
    copy.reset();
    if ((double)w * h > 10e6) { // or Windows keeps the memory until it draws again
        dc_->Flush();
        device_->ClearResources(0);
        gpu_->Flush();
    }
    if (FAILED(hr)) {
        *error = L"Page " + std::to_wstring(index + 1) + L": " + error_text(hr);
        return false;
    }
    *out = Picture();
    out->pixels = bitmap.as<IWICBitmapSource>();
    out->width = (int)w;
    out->height = (int)h;
    out->gray = gray;
    out->flat = may_be_flat && look.flat((double)w * h);
    out->dpi_x = out->dpi_y = size.dpi;
    return true;
}

// ---- The process that draws ----

const wchar_t kNoMemory[] = L"There is not enough memory for these pages. Try a lower resolution";

// Pages that several threads take one by one.
struct PdfPages {
    const Job& job;
    HANDLE pipe, pdf;
    SRWLOCK talking = SRWLOCK_INIT;
    std::atomic<bool> stop{false};

    void say(uint32_t kind, uint32_t number, uint32_t dpi = 0, const std::wstring& text = L"")
    {
        pipe_reply(pipe, kind, number, dpi, text);
    }
    void fail(const std::wstring& error)
    {
        if (!stop.exchange(true))
            say(PdfReply::Failed, 0, 0, error);
    }
    // Says something and gets the next page. False when there are no more.
    bool turn(uint32_t kind, uint32_t number, uint32_t dpi, PdfTurn* next)
    {
        AcquireSRWLockExclusive(&talking);
        say(kind, number, dpi);
        const bool more = pipe_read(pipe, next, sizeof *next) && next->page != PdfTurn::kNone;
        ReleaseSRWLockExclusive(&talking);
        return more && !stop;
    }
    // An exception must not leave a thread, nor leave the first one while others still work.
    void work(PdfView& view)
    {
        std::wstring error;
        try {
            PdfTurn t{};
            for (bool more = turn(PdfReply::Free, 0, 0, &t); more;) {
                Picture p;
                bool smaller = false;
                const HANDLE file = reinterpret_cast<HANDLE>(t.file);
                Com<IStream> to;
                *to.put() = new HandleStream(file);
                if (t.page >= (uint32_t)view.pages() || !view.draw((int)t.page, job, &p, &smaller, &error) || !encode_picture(p, job.to, job.options, to.get(), &error)) {
                    fail(error);
                    return;
                }
                to.reset();
                CloseHandle(file);
                more = turn(PdfReply::Drawn, t.place, smaller ? (uint32_t)std::max(p.dpi_x, 1.0) : 0, &t);
            }
        } catch (const std::exception&) {
            fail(kNoMemory);
        }
    }
    static DWORD WINAPI helper(void* self)
    {
        const ComThread com;
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        PdfPages& all = *static_cast<PdfPages*>(self);
        PdfView view;
        std::wstring error;
        bool ready = false;
        try {
            ready = view.open(all.pdf, all.job.options.password, &error) && view.start(&error);
        } catch (const std::exception&) {
        }
        if (ready) // or the others go on without this one
            all.work(view);
        return 0;
    }
};

// The device does not depend on the file, so it starts while the file opens: 15 ms less.
struct PdfFirst {
    PdfView view;
    std::wstring error;
    bool ready = false;
    static DWORD WINAPI start(void* self)
    {
        const ComThread com;
        PdfFirst& f = *static_cast<PdfFirst*>(self);
        try {
            f.ready = f.view.start(&f.error);
        } catch (const std::exception&) {
            f.error = kNoMemory;
        }
        return 0;
    }
};

// False when what came is not what a parent sends, or it went away.
bool draw_for_parent(HANDLE pipe)
{
    PdfAsk ask;
    if (!pipe_read(pipe, ask.magic, sizeof ask.magic))
        return false;
    if (!memcmp(ask.magic, kSvgMagic, sizeof ask.magic))
        return draw_svg_for_parent(pipe);
    if (memcmp(ask.magic, kPdfMagic, sizeof ask.magic) || !pipe_read(pipe, &ask.to, sizeof ask - sizeof ask.magic) || ask.password > 65536)
        return false;
    Job job;
    job.from = Fmt::Pdf;
    job.to = ask.to == (int)Fmt::Jpg ? Fmt::Jpg : ask.to == (int)Fmt::Webp ? Fmt::Webp : Fmt::Png;
    job.options.dpi = ask.dpi;
    job.options.max_side = ask.max_side;
    job.options.quality = ask.quality;
    job.options.password.resize(ask.password);
    if (!pipe_read(pipe, &job.options.password[0], ask.password * sizeof(wchar_t)))
        return false;

    PdfPages all{job, pipe, reinterpret_cast<HANDLE>(ask.file)};
    PdfFirst first;
    PdfView& view = first.view;
    std::wstring error;
    const HANDLE device = CreateThread(nullptr, 0, PdfFirst::start, &first, 0, nullptr);
    if (!device)
        return false;
    const bool open = view.open(all.pdf, job.options.password, &error);
    if (open)
        all.say(PdfReply::Opened, (uint32_t)view.pages()); // the parent prepares the list now
    WaitForSingleObject(device, INFINITE);
    CloseHandle(device);
    if (!open || !first.ready) {
        all.fail(open ? first.error : error);
        return true;
    }

    uint32_t count = 0;
    if (!pipe_read(pipe, &count, sizeof count) || count > (uint32_t)view.pages())
        return false;
    std::vector<uint32_t> list(count);
    if (!pipe_read(pipe, list.data(), count * sizeof(uint32_t)))
        return false;
    double biggest = 0;
    for (const uint32_t page : list) {
        Com<IInspectable> any;
        PdfView::Size size;
        if (page >= (uint32_t)view.pages())
            return false;
        if (!view.measure((int)page, job, &any, &size, &error)) {
            all.fail(error);
            return true;
        }
        biggest = std::max(biggest, (double)size.w * size.h);
    }
    all.say(PdfReply::Measured, (uint32_t)biggest);

    uint32_t threads = 0;
    if (!pipe_read(pipe, &threads, sizeof threads))
        return false;
    std::vector<HANDLE> helpers;
    while (helpers.size() + 1 < std::min(threads, 16u)) {
        const HANDLE h = CreateThread(nullptr, 0, PdfPages::helper, &all, 0, nullptr);
        if (!h)
            break;
        helpers.push_back(h);
    }
    all.work(view);
    for (const HANDLE h : helpers)
        WaitForSingleObject(h, INFINITE); // all of it ends with the process
    return true;
}

} // namespace

int pdf_child()
{
    const HANDLE pipe = GetStdHandle(STD_INPUT_HANDLE);
    // A parent writes at once. Someone who starts it by hand could leave it waiting forever.
    const ULONGLONG start = GetTickCount64();
    for (DWORD ready = 0; !ready; Sleep(ready ? 0 : 1))
        if (GetFileType(pipe) != FILE_TYPE_PIPE || !PeekNamedPipe(pipe, nullptr, 0, nullptr, &ready, nullptr) || GetTickCount64() - start > 2000)
            return 2;
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    const ComThread com;
    // As in the queue. Not the whole process: with every core busy, the threads that Windows
    // draws with would wait many seconds.
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    bool good = false;
    try {
        good = draw_for_parent(pipe);
    } catch (const std::exception&) {
        // The parent sees that the pipe breaks.
    }
    return good ? 0 : 2;
}

// ---- The process that asks ----

namespace {

// A child, and the pages that it is drawing: places in the whole list.
struct PdfPart {
    PdfProcess process;
    std::vector<uint32_t> drawing;
};

// Threads that draw now for the whole program.
std::atomic<int> rendering{0};
struct Rendering {
    int count = 0;
    void add(int n) { rendering += n, count += n; }
    ~Rendering() { rendering -= count; }
};

// Closes with its owner.
struct OwnedFile {
    HANDLE h;
    ~OwnedFile()
    {
        if (h != INVALID_HANDLE_VALUE)
            CloseHandle(h);
    }
};

} // namespace

Result engine_pdf_render(const Job& job)
{
    Result r;
    render_pdf(job, job.input, &r);
    return r;
}

void render_pdf(const Job& job, const std::wstring& pdf, Result* result)
{
    OutputSet out(job); // goes away after the processes, that could have its files open
    std::vector<std::unique_ptr<PdfPart>> parts;

    // What a child that did not answer well was doing.
    const auto failed = [&](PdfPart& p, const PdfReply& r) {
        if (job.cancelled())
            *result = stopped();
        else if (p.process.too_big())
            result->error = L"Drawing this PDF needs more than " + std::to_wstring(kPdfMostGigabytes) + L" GB of memory. Try a lower resolution or fewer pages";
        else if (r.kind == PdfReply::Failed && r.text[0])
            result->error = r.text;
        else
            result->error = L"The PDF is damaged or uses something that Windows cannot draw";
    };
    const auto expect = [&](PdfPart& p, uint32_t kind, uint32_t* number) {
        PdfReply r{};
        if (p.process.receive(job, &r) && r.kind == kind) {
            *number = r.number;
            return true;
        }
        failed(p, r);
        return false;
    };

    const OwnedFile file{CreateFileW(long_path(pdf).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_RANDOM_ACCESS, nullptr)};
    if (file.h == INVALID_HANDLE_VALUE) {
        result->error = last_error_text();
        return;
    }
    PdfAsk ask{};
    memcpy(ask.magic, kPdfMagic, sizeof ask.magic);
    ask.to = (int)job.to;
    ask.dpi = job.options.dpi;
    ask.max_side = job.options.max_side;
    ask.quality = job.options.quality;
    ask.password = (uint32_t)std::min<size_t>(job.options.password.size(), 65536);
    const auto begin = [&] {
        parts.emplace_back(new PdfPart);
        PdfPart& p = *parts.back();
        if (!p.process.start(&result->error))
            return false;
        ask.file = p.process.give(file.h, GENERIC_READ);
        if (ask.file && p.process.send(job, &ask, sizeof ask) && (!ask.password || p.process.send(job, job.options.password.data(), ask.password * sizeof(wchar_t))))
            return true;
        failed(p, PdfReply{});
        return false;
    };

    uint32_t count = 0;
    std::vector<int> pages;
    if (!begin() || !expect(*parts[0], PdfReply::Opened, &count))
        return;
    if (!count || count > 10000000) {
        result->error = L"The PDF is damaged";
        return;
    }
    if (!parse_pages(job.options.pages, (int)count, &pages, &result->error))
        return;
    if (pages.size() > (size_t)kMostPages) {
        result->error = L"The PDF has " + std::to_wstring(pages.size()) + L" pages, and LightConvert makes up to " + std::to_wstring(kMostPages) + L" images at a time. Choose some of them in Pages";
        return;
    }

    SYSTEM_INFO si;
    GetSystemInfo(&si);
    const int cores = (int)si.dwNumberOfProcessors;
    Rendering now;
    now.add(1);
    // Each process draws one page at a time, and with four threads that is all it can do. Two are
    // faster from some 40 pages (249 pages: 1.4 s instead of 2.0), and three almost the same.
    if (pages.size() >= 40 && rendering <= cores / 4) {
        uint32_t same = 0;
        if (!begin() || !expect(*parts.back(), PdfReply::Opened, &same))
            return;
        now.add(1);
        if (same != count) {
            result->error = L"The PDF changed during the conversion";
            return;
        }
    }
    double biggest = 0;
    std::vector<uint32_t> list{(uint32_t)pages.size()};
    list.insert(list.end(), pages.begin(), pages.end());
    for (const auto& p : parts)
        if (!p->process.send(job, list.data(), list.size() * sizeof(uint32_t)))
            return failed(*p, PdfReply{});
    for (const auto& p : parts) {
        uint32_t pixels = 0;
        if (!expect(*p, PdfReply::Measured, &pixels))
            return;
        biggest = std::max(biggest, (double)pixels);
    }

    // Fewer threads when the pages are huge, or when other PDF files already use the processor.
    const int times = job.to == Fmt::Webp ? std::max(3, webp_memory(job)) : 1; // text goes without loss
    const int most = std::min({4, (int)(pages.size() / parts.size()), 1 + (int)(60e6 / std::max(biggest * times, 1.0))});
    uint32_t threads = 1;
    while ((int)threads < most && rendering < cores / 2) {
        threads++;
        now.add((int)parts.size());
    }
    const PixelMemory memory(job, (uint64_t)(std::min(biggest, kMostPixels) * kPixelBytes) * times * threads * parts.size());
    std::vector<HANDLE> events;
    for (const auto& p : parts) {
        if (!p->process.send(job, &threads, sizeof threads))
            return failed(*p, PdfReply{});
        p->process.expect();
        events.push_back(p->process.ready());
    }

    // In a document that becomes images, making the PDF was the first part.
    const double from = job.from == Fmt::Pdf ? 0 : 0.75;
    std::vector<std::wstring> paths; // of the pages that started, in order
    const size_t digits = std::to_wstring(count).size();
    // The next page for a thread. The file is made here: the child cannot open any.
    const auto give_turn = [&](PdfPart& p) {
        PdfTurn t{PdfTurn::kNone, (uint32_t)paths.size(), 0};
        if (paths.size() < pages.size()) {
            t.page = (uint32_t)pages[t.place];
            std::wstring path, number = std::to_wstring(t.page + 1);
            number.insert(0, digits - number.size(), L'0'); // so that they are in order in a folder
            if (!out.next(L"page " + number, &path, &result->error))
                return false;
            const OwnedFile to{CreateFileW(long_path(path).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr)};
            if (to.h == INVALID_HANDLE_VALUE) {
                result->error = last_error_text();
                return false;
            }
            t.file = p.process.give(to.h, GENERIC_READ | GENERIC_WRITE);
            paths.push_back(path);
            p.drawing.push_back(t.place);
        }
        if ((t.page == PdfTurn::kNone || t.file) && p.process.send(job, &t, sizeof t))
            return true;
        failed(p, PdfReply{});
        return false;
    };
    for (size_t left = pages.size(); left;) {
        const DWORD which = WaitForMultipleObjects((DWORD)events.size(), events.data(), FALSE, 50);
        if (job.cancelled())
            return failed(*parts[0], PdfReply{});
        if (which >= events.size())
            continue;
        PdfPart& p = *parts[which];
        PdfReply r{};
        if (!p.process.take(&r) || p.process.too_big())
            return failed(p, r);
        if (r.kind == PdfReply::Drawn) {
            // Only a page that it was drawing, and there must be something in its file.
            const auto place = std::find(p.drawing.begin(), p.drawing.end(), r.number);
            const int64_t size = place == p.drawing.end() ? 0 : file_size(paths[r.number]);
            if (size <= 0)
                return failed(p, PdfReply{});
            p.drawing.erase(place);
            if (!reserve_output(job, (uint64_t)std::max<int64_t>(size, 4096))) // what it takes in the disk
                return; // convert() says why
            if (r.dpi)
                result->note(L"Page " + std::to_wstring(pages[r.number] + 1) + L" is too big for this resolution, so it is at " + std::to_wstring(r.dpi) + L" dpi");
            left--;
            job.report(from + (1 - from) * (double)(pages.size() - left) / (double)pages.size());
        } else if (r.kind != PdfReply::Free) {
            return failed(p, r);
        }
        if (!give_turn(p))
            return;
        if (p.drawing.empty() && paths.size() == pages.size())
            ResetEvent(events[which]); // nothing else is expected from this one
        else
            p.process.expect();
    }
    parts.clear();
    out.commit(result);
}
