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
// page under a gigabyte.
static const double kMostSide = 16384, kMostPixels = 110e6;
static const int kPixelBytes = 8; // measured: 4 of the target, 3 of the result and a bit more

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

// A document with its own device. Each thread has one.
class PdfView {
public:
    bool open(const Job& job, std::wstring* error);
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
    Com<ID3D11DeviceContext> gpu_;
    Com<ID2D1Device> device_;
    Com<ID2D1DeviceContext> dc_;
    Com<PdfNativeRenderer> renderer_;
};

bool PdfView::open(const Job& job, std::wstring* error)
{
    const auto stream = system_function_as<HRESULT(WINAPI*)(const wchar_t*, DWORD, REFIID, void**)>(L"shcore.dll", "CreateRandomAccessStreamOnFile");
    Com<IInspectable> file;
    HRESULT hr = stream ? stream(long_path(job.input).c_str(), 0 /* read */, kIidRandomAccessStream, file.put_void()) : E_NOTIMPL;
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
    for (UINT y = 0; y < h && (p = row(y)); y++) {
        uint8_t* q = to + (size_t)y * stride;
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
    out->dpi_x = out->dpi_y = size.dpi;
    return true;
}

// ---- The process that draws ----

bool get(HANDLE pipe, void* to, size_t size)
{
    char* p = static_cast<char*>(to);
    for (DWORD n = 0; size; p += n, size -= n)
        if (!ReadFile(pipe, p, (DWORD)std::min<size_t>(size, 1 << 20), &n, nullptr) || !n)
            return false;
    return true;
}

const wchar_t kNoMemory[] = L"There is not enough memory for these pages. Try a lower resolution";

// Pages that several threads take one by one.
struct PdfPages {
    const Job& job;
    HANDLE pipe;
    std::vector<std::pair<uint32_t, std::wstring>> list; // page and where it goes
    std::atomic<size_t> next{0};
    std::atomic<bool> stop{false};

    void say(uint32_t kind, uint32_t number, uint32_t dpi = 0, const std::wstring& text = L"")
    {
        PdfReply r{};
        DWORD n = 0;
        r.kind = kind;
        r.number = number;
        r.dpi = dpi;
        lstrcpynW(r.text, text.c_str(), sizeof r.text / sizeof(wchar_t));
        WriteFile(pipe, &r, sizeof r, &n, nullptr); // a whole message each time
    }
    void fail(const std::wstring& error)
    {
        if (!stop.exchange(true))
            say(PdfReply::Failed, 0, 0, error);
    }
    // An exception must not leave a thread, nor leave the first one while others still work.
    void work(PdfView& view)
    {
        std::wstring error;
        try {
            for (size_t i; !stop && (i = next++) < list.size();) {
                Picture p;
                bool smaller = false;
                if (!view.draw((int)list[i].first, job.options, &p, &smaller, &error) || !encode_picture(p, job, list[i].second, &error)) {
                    fail(error);
                    return;
                }
                say(PdfReply::Drawn, (uint32_t)i, smaller ? (uint32_t)std::max(p.dpi_x, 1.0) : 0);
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
            ready = view.open(all.job, &error) && view.start(&error);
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
    if (!get(pipe, &ask, sizeof ask) || memcmp(ask.magic, kPdfMagic, sizeof ask.magic) || ask.path > 32767 || ask.password > 65536)
        return false;
    Job job;
    job.from = Fmt::Pdf;
    job.to = ask.to == (int)Fmt::Jpg ? Fmt::Jpg : Fmt::Png;
    job.options.dpi = ask.dpi;
    job.options.max_side = ask.max_side;
    job.options.quality = ask.quality;
    job.input.resize(ask.path);
    job.options.password.resize(ask.password);
    if (!get(pipe, &job.input[0], ask.path * sizeof(wchar_t)) || !get(pipe, &job.options.password[0], ask.password * sizeof(wchar_t)))
        return false;

    PdfPages all{job, pipe, {}, {}, {}};
    PdfFirst first;
    PdfView& view = first.view;
    std::wstring error;
    const HANDLE device = CreateThread(nullptr, 0, PdfFirst::start, &first, 0, nullptr);
    if (!device)
        return false;
    const bool open = view.open(job, &error);
    if (open)
        all.say(PdfReply::Opened, (uint32_t)view.pages()); // the parent prepares the list now
    WaitForSingleObject(device, INFINITE);
    CloseHandle(device);
    if (!open || !first.ready) {
        all.fail(open ? first.error : error);
        return true;
    }

    PdfList head;
    if (!get(pipe, &head, sizeof head) || head.size > 1u << 30)
        return false;
    std::vector<uint32_t> data(head.size / 4 + 1);
    if (!get(pipe, data.data(), head.size))
        return false;
    const char* at = reinterpret_cast<const char*>(data.data());
    size_t left = head.size;
    double biggest = 0;
    for (uint32_t i = 0; i < head.count; i++) {
        uint32_t page[2];
        if (left < sizeof page)
            return false;
        memcpy(page, at, sizeof page);
        const size_t bytes = (size_t)page[1] * sizeof(wchar_t);
        if (page[0] >= (uint32_t)view.pages() || bytes > left - sizeof page)
            return false;
        std::wstring path(page[1], 0);
        memcpy(&path[0], at + sizeof page, bytes);
        all.list.emplace_back(page[0], std::move(path));
        at += sizeof page + bytes;
        left -= sizeof page + bytes;
        Com<IInspectable> any;
        PdfView::Size size;
        if (!view.measure((int)page[0], job.options, &any, &size, &error)) {
            all.fail(error);
            return true;
        }
        biggest = std::max(biggest, (double)size.w * size.h);
    }
    all.say(PdfReply::Measured, (uint32_t)biggest);

    uint32_t threads = 0;
    if (!get(pipe, &threads, sizeof threads))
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

// The pages that one child draws.
struct PdfPart {
    PdfProcess process;
    std::vector<size_t> pages; // places in the whole list
    std::vector<char> drawn;
    size_t left = 0;
};

// Threads that draw now for the whole program.
std::atomic<int> rendering{0};
struct Rendering {
    int count = 0;
    void add(int n) { rendering += n, count += n; }
    ~Rendering() { rendering -= count; }
};

template <class T> void add(std::string& to, const T& v) { to.append(reinterpret_cast<const char*>(&v), sizeof v); }
void add(std::string& to, const std::wstring& v) { to.append(reinterpret_cast<const char*>(v.data()), v.size() * sizeof(wchar_t)); }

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

    PdfAsk ask{};
    memcpy(ask.magic, kPdfMagic, sizeof ask.magic);
    ask.to = (int)job.to;
    ask.dpi = job.options.dpi;
    ask.max_side = job.options.max_side;
    ask.quality = job.options.quality;
    ask.path = (uint32_t)pdf.size();
    ask.password = (uint32_t)std::min<size_t>(job.options.password.size(), 65536);
    std::string first;
    add(first, ask);
    add(first, pdf);
    add(first, job.options.password.substr(0, ask.password));
    const auto begin = [&] {
        parts.emplace_back(new PdfPart);
        PdfPart& p = *parts.back();
        if (!p.process.start(&result->error))
            return false;
        if (p.process.send(job, first.data(), first.size()))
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
    std::vector<std::wstring> paths;
    const size_t digits = std::to_wstring(count).size();
    for (const int p : pages) {
        std::wstring path, number = std::to_wstring(p + 1);
        number.insert(0, digits - number.size(), L'0'); // so that they are in order in a folder
        if (!out.next(L"page " + number, &path, &result->error))
            return;
        paths.push_back(path);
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
    for (size_t k = 0; k < parts.size(); k++) {
        PdfPart& p = *parts[k];
        std::string body, head;
        for (size_t i = k; i < pages.size(); i += parts.size()) {
            p.pages.push_back(i);
            add(body, (uint32_t)pages[i]);
            add(body, (uint32_t)paths[i].size());
            add(body, paths[i]);
        }
        p.left = p.pages.size();
        p.drawn.resize(p.left);
        add(head, PdfList{(uint32_t)p.left, (uint32_t)body.size()});
        if (!p.process.send(job, (head + body).data(), head.size() + body.size()))
            return failed(p, PdfReply{});
    }
    for (const auto& p : parts) {
        uint32_t pixels = 0;
        if (!expect(*p, PdfReply::Measured, &pixels))
            return;
        biggest = std::max(biggest, (double)pixels);
    }

    // Fewer threads when the pages are huge, or when other PDF files already use the processor.
    const int most = std::min({4, (int)parts[0]->pages.size(), 1 + (int)(60e6 / std::max(biggest, 1.0))});
    uint32_t threads = 1;
    while ((int)threads < most && rendering < cores / 2) {
        threads++;
        now.add((int)parts.size());
    }
    const PixelMemory memory(job, (uint64_t)(std::min(biggest, kMostPixels) * kPixelBytes) * threads * parts.size());
    std::vector<HANDLE> events;
    for (const auto& p : parts) {
        if (!p->process.send(job, &threads, sizeof threads))
            return failed(*p, PdfReply{});
        p->process.expect();
        events.push_back(p->process.ready());
    }

    // In a document that becomes images, making the PDF was the first part.
    const double from = job.from == Fmt::Pdf ? 0 : 0.75;
    for (size_t left = pages.size(); left;) {
        const DWORD which = WaitForMultipleObjects((DWORD)events.size(), events.data(), FALSE, 50);
        if (job.cancelled())
            return failed(*parts[0], PdfReply{});
        if (which >= events.size())
            continue;
        PdfPart& p = *parts[which];
        PdfReply r{};
        // Each page once, and its file must be there.
        if (!p.process.take(&r) || r.kind != PdfReply::Drawn || r.number >= p.pages.size() || p.drawn[r.number] || file_size(paths[p.pages[r.number]]) <= 0 || p.process.too_big())
            return failed(p, r);
        p.drawn[r.number] = 1;
        if (r.dpi)
            result->note(L"Page " + std::to_wstring(pages[p.pages[r.number]] + 1) + L" is too big for this resolution, so it is at " + std::to_wstring(r.dpi) + L" dpi");
        if (--p.left)
            p.process.expect();
        else
            ResetEvent(events[which]);
        job.report(from + (1 - from) * (double)(pages.size() - --left) / (double)pages.size());
    }
    parts.clear();
    out.commit(result);
}
