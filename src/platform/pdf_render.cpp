#include <d2d1_1.h>
#include <d3d11.h>
#include <inspectable.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

#include "document_io.h"
#include "engines.h"
#include "image.h"
#include "pdf_pages.h"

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
static const IID kIidRandomAccessStream = {0x905a0fe1, 0xbc53, 0x11df, {0x8c, 0x49, 0x00, 0x1e, 0x4f, 0xc6, 0x86, 0xda}};

// Direct2D cannot draw more than this in one direction, and the total keeps the memory of a
// page under half a gigabyte.
static const double kMostSide = 16384, kMostPixels = 110e6;

// Only one page is drawn at a time in the whole program. Windows.Data.Pdf creates decoders and
// color profiles when a page first needs them, and not safely: when threads do it together the
// program can crash or hang inside windowscodecs.dll (8 of 386 runs with 12 threads that start
// together, 0 of 417 with this lock). Copying and encoding stay parallel: 24 files take 18% longer.
static SRWLOCK drawing = SRWLOCK_INIT;

namespace {

HRESULT wait(PdfAsyncOp* op, const Job& job)
{
    Com<PdfAsyncInfo> info;
    HRESULT hr = op->QueryInterface(kIidAsyncInfo, info.put_void());
    int status = 0; // started
    while (SUCCEEDED(hr) && SUCCEEDED(hr = info->get_Status(&status)) && !status) {
        if (job.cancelled()) {
            info->Cancel();
            return E_ABORT;
        }
        Sleep(1);
    }
    if (SUCCEEDED(hr) && status != 1) { // not completed
        info->get_ErrorCode(&hr);
        if (SUCCEEDED(hr))
            hr = E_FAIL;
    }
    return hr;
}

// A document with its own device. Each thread has one.
class PdfView {
public:
    bool open(const Job& job, const std::wstring& path, std::wstring* error);
    bool start(std::wstring* error);
    int pages() const { return (int)count_; }
    bool draw(int index, const Options& o, Picture* out, bool* smaller, std::wstring* error);

    // The page and its size in pixels.
    struct Size {
        UINT w = 0, h = 0;
        double dpi = 0;
        bool smaller = false; // than the options ask for
    };
    bool measure(int index, const Options& o, Com<IInspectable>* page, Size* size, std::wstring* error);

private:
    Com<PdfDocument> doc_;
    UINT32 count_ = 0;
    Com<ID2D1DeviceContext> dc_;
    Com<PdfNativeRenderer> renderer_;
};

bool PdfView::open(const Job& job, const std::wstring& path, std::wstring* error)
{
    const auto stream = system_function_as<HRESULT(WINAPI*)(const wchar_t*, DWORD, REFIID, void**)>(L"shcore.dll", "CreateRandomAccessStreamOnFile");
    Com<IInspectable> file;
    HRESULT hr = stream ? stream(long_path(path).c_str(), 0 /* read */, kIidRandomAccessStream, file.put_void()) : E_NOTIMPL;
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
    const std::wstring& password = job.options.password;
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
        hr = wait(op.get(), job);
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
    Com<ID2D1Device> device;
    HRESULT hr = make_d3d && make_d2d && make_renderer ? S_OK : HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    if (SUCCEEDED(hr))
        hr = make_d3d(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, d3d.put(), nullptr, nullptr);
    const Com<IDXGIDevice> dxgi = d3d.as<IDXGIDevice>();
    if (SUCCEEDED(hr))
        hr = make_d2d(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), nullptr, factory.put_void());
    if (SUCCEEDED(hr))
        hr = factory->CreateDevice(dxgi.get(), device.put());
    if (SUCCEEDED(hr))
        hr = device->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, dc_.put());
    if (SUCCEEDED(hr))
        hr = make_renderer(dxgi.get(), renderer_.put());
    if (FAILED(hr))
        *error = error_text(hr);
    return SUCCEEDED(hr);
}

bool PdfView::measure(int index, const Options& o, Com<IInspectable>* any, Size* out, std::wstring* error)
{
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
    const double side = std::max(size.width, size.height), most = std::min(kMostSide / side, std::sqrt(kMostPixels / ((double)size.width * size.height)));
    if (o.max_side > 0)
        k = std::min(k, o.max_side / side);
    out->smaller = k > most;
    k = std::min(k, most);
    out->w = (UINT)std::max(1.0, std::floor(size.width * k + 0.5));
    out->h = (UINT)std::max(1.0, std::floor(size.height * k + 0.5));
    out->dpi = k * 96;
    return true;
}

bool PdfView::draw(int index, const Options& o, Picture* out, bool* smaller, std::wstring* error)
{
    Com<IInspectable> page;
    Size size;
    if (!measure(index, o, &page, &size, error))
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
    if (SUCCEEDED(hr))
        hr = dc_->CreateBitmap(D2D1::SizeU(w, h), nullptr, 0, D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW, format), copy.put());
    if (SUCCEEDED(hr))
        hr = copy->CopyFromBitmap(nullptr, target.get(), nullptr);
    target.reset();
    if (SUCCEEDED(hr))
        hr = copy->Map(D2D1_MAP_OPTIONS_READ, &m);
    if (FAILED(hr)) {
        *error = L"Page " + std::to_wstring(index + 1) + L": " + error_text(hr);
        return false;
    }
    // Most pages are only text. In gray they are smaller and faster to write.
    bool gray = true;
    for (UINT y = 0; y < h && gray; y++) {
        const uint32_t* p = (const uint32_t*)(m.bits + (size_t)y * m.pitch);
        uint32_t differ = 0;
        for (UINT x = 0; x < w; x++)
            differ |= (p[x] ^ p[x] >> 8) & 0xFFFF;
        gray = !differ;
    }
    Buffer pixels;
    const UINT bytes = gray ? 1 : 3, stride = (w * bytes + 3) & ~3u;
    pixels.allocate((size_t)stride * h + 1); // each pixel writes one byte too many
    for (UINT y = 0; y < h; y++) {
        const uint32_t* p = (const uint32_t*)(m.bits + (size_t)y * m.pitch);
        uint8_t* q = pixels.data.get() + (size_t)y * stride;
        if (gray)
            for (UINT x = 0; x < w; x++)
                q[x] = (uint8_t)p[x];
        else
            for (UINT x = 0; x < w; x++, q += 3)
                memcpy(q, p + x, 4);
    }
    copy->Unmap();
    Com<IWICBitmap> bitmap;
    hr = wic()->CreateBitmapFromMemory(w, h, gray ? GUID_WICPixelFormat8bppGray : GUID_WICPixelFormat24bppBGR, stride, stride * h, pixels.data.get(), bitmap.put());
    if (FAILED(hr)) {
        *error = error_text(hr);
        return false;
    }
    *out = Picture();
    out->pixels = bitmap.as<IWICBitmapSource>();
    out->width = (int)w;
    out->height = (int)h;
    out->gray = gray;
    out->dpi_x = out->dpi_y = size.dpi;
    return true;
}

// Pages of one PDF that several threads take one by one.
struct PdfPages {
    const Job& job;
    const std::wstring& pdf;
    std::vector<int> pages;
    std::vector<std::wstring> paths;
    std::atomic<size_t> next{0}, done{0};
    std::atomic<bool> stop{false};
    SRWLOCK lock = SRWLOCK_INIT; // for the result
    Result* result;

    void fail(const std::wstring& error)
    {
        AcquireSRWLockExclusive(&lock);
        if (!stop.exchange(true))
            result->error = error;
        ReleaseSRWLockExclusive(&lock);
    }
    void work(PdfView& view)
    {
        std::wstring error;
        for (size_t i; !stop && !job.cancelled() && (i = next++) < pages.size();) {
            Picture p;
            bool smaller = false;
            if (!view.draw(pages[i], job.options, &p, &smaller, &error) || !encode_picture(p, job, paths[i], &error)) {
                fail(error);
                return;
            }
            if (smaller) {
                AcquireSRWLockExclusive(&lock);
                result->note(L"Page " + std::to_wstring(pages[i] + 1) + L" is too big for this resolution, so it is at " + std::to_wstring((int)p.dpi_x) + L" dpi");
                ReleaseSRWLockExclusive(&lock);
            }
            job.report((double)++done / (double)pages.size());
        }
    }
    // An exception must not leave a thread, nor leave the first one while others still work.
    void safely(PdfView& view)
    {
        try {
            work(view);
        } catch (const std::exception&) {
            fail(L"There is not enough memory for these pages. Try a lower resolution");
        }
    }
    static DWORD WINAPI helper(void* self)
    {
        const ComThread com;
        PdfPages& all = *static_cast<PdfPages*>(self);
        PdfView view;
        std::wstring error; // the first thread goes on without this one
        if (view.open(all.job, all.pdf, &error) && view.start(&error))
            all.safely(view);
        return 0;
    }
};

// Threads that render now in the whole program.
std::atomic<int> rendering{0};

} // namespace

Result engine_pdf_render(const Job& job)
{
    Result r;
    render_pdf(job, job.input, &r);
    return r;
}

void render_pdf(const Job& job, const std::wstring& pdf, Result* result)
{
    PdfView view;
    PdfView::Size size;
    Com<IInspectable> first;
    PdfPages all{job, pdf, {}, {}, {}, {}, {}, SRWLOCK_INIT, result};
    if (!view.open(job, pdf, &result->error) || !parse_pages(job.options.pages, view.pages(), &all.pages, &result->error) ||
        !view.measure(all.pages[0], job.options, &first, &size, &result->error) || !view.start(&result->error)) {
        if (job.cancelled())
            *result = stopped();
        return;
    }
    OutputSet out(job);
    const size_t digits = std::to_wstring(view.pages()).size();
    for (const int p : all.pages) {
        std::wstring path, number = std::to_wstring(p + 1);
        number.insert(0, digits - number.size(), L'0'); // so that they are in order in a folder
        if (!out.next(L"page " + number, &path, &result->error))
            return;
        all.paths.push_back(path);
    }

    // Four threads are three times faster than one, and more give little. Fewer when the pages
    // are huge, or when other PDF files already use the processor.
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    const int most = std::min({3, (int)all.pages.size() / 2, (int)(60e6 / ((double)size.w * size.h))});
    HANDLE threads[3];
    int count = 0;
    rendering++;
    while (count < most && rendering < (int)si.dwNumberOfProcessors / 2) {
        const HANDLE h = CreateThread(nullptr, 0, PdfPages::helper, &all, 0, nullptr);
        if (!h)
            break;
        SetThreadPriority(h, GetThreadPriority(GetCurrentThread())); // the queue lowers its own
        rendering++;
        threads[count++] = h;
    }
    all.safely(view);
    for (int i = 0; i < count; i++) {
        WaitForSingleObject(threads[i], INFINITE);
        CloseHandle(threads[i]);
    }
    rendering -= count + 1;
    if (job.cancelled())
        *result = stopped();
    else if (!all.stop)
        out.commit(result);
}
