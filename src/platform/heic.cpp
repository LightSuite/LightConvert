#include "heic.h"

#include <algorithm>
#include <cstring>
#include <deque>

#include <shlwapi.h>

#include "hevc_card.h"
#include "jpeg_info.h"

// Starting a card takes 0.2 seconds and 60 MB, so the photos that convert at the same time use
// one, in turns. It goes away with the last of them.
static SRWLOCK s_lock = SRWLOCK_INIT;
static HevcCard* s_card;
static int s_users;

struct Turn {
    Turn() { AcquireSRWLockExclusive(&s_lock); }
    ~Turn() { ReleaseSRWLockExclusive(&s_lock); }
};

Com<HeicPhoto> HeicPhoto::open(const std::wstring& path, const Job* job)
{
    Com<HeicPhoto> p;
    *p.put() = new HeicPhoto;
    p->job_ = job;
    return p->start(path) ? p : Com<HeicPhoto>();
}

HeicPhoto::~HeicPhoto()
{
    const Turn turn;
    if (uses_card_ && !--s_users) {
        delete s_card;
        s_card = nullptr;
    }
}

bool HeicPhoto::read_headers(int number)
{
    if (number == now_)
        return true;
    std::vector<uint8_t> pieces;
    std::vector<HevcPicture> none;
    const std::vector<uint8_t>& h = facts_.headers[(size_t)number];
    reader_ = HevcReader();
    now_ = -1;
    if (!hevc_headers(h.data(), h.size(), &pieces, &size_bytes_) || !reader_.read(pieces.data(), pieces.size(), &none) || !reader_.any_sps())
        return false;
    now_ = number;
    return true;
}

bool HeicPhoto::start(const std::wstring& path)
{
    if (!file_.open(path, nullptr) || !read_heif([&](uint64_t at, void* to, size_t n) { return file_.read_at(at, to, n); }, file_.size(), &facts_) || !read_headers(0))
        return false;
    sps_ = reader_.any_sps();
    const HevcSps& s = *sps_;
    // More than this is refused later, with its words.
    if ((int64_t)s.show_width * facts_.columns < facts_.width || (int64_t)s.show_height * facts_.rows < facts_.height || (uint64_t)facts_.width * facts_.height > 1u << 29)
        return false;
    deep_ = s.bits() > 8;
    int matrix = facts_.matrix, primaries = facts_.primaries, transfer = facts_.transfer;
    bool full = facts_.full;
    if (!facts_.colors && s.colors) {
        matrix = s.matrix;
        primaries = s.primaries;
        transfer = s.transfer;
        full = s.full;
    }
    if (!deep_ && facts_.show_width == facts_.width && facts_.show_height == facts_.height && !((facts_.width | facts_.height) & 1))
        degrees_ = facts_.turn == 6 ? 90 : facts_.turn == 3 ? 180 : facts_.turn == 8 ? 270 : 0;
    width_ = degrees_ % 180 ? facts_.height : facts_.width;
    height_ = degrees_ % 180 ? facts_.width : facts_.height;
    rows_.reset(new PhotoRows(matrix, full, deep_));
    if (facts_.icc.empty() && ColorMap::needed(primaries, transfer))
        colors_.reset(new ColorMap(primaries, transfer));
    const Turn turn;
    if (!s_card)
        s_card = new HevcCard;
    uses_card_ = true;
    s_users++;
    return s_card->open(s);
}

// ---- Drawing ----

HRESULT HeicPhoto::draw_tiles(int* missing)
{
    const int w = sps_->show_width, h = sps_->show_height, each = deep_ ? 2 : 1;
    uint8_t *const y = pixels_.data.get(), *const uv = y + (size_t)stride_ * ((height_ + 1) & ~1);
    std::deque<int> waiting;
    std::vector<uint8_t> piece(degrees_ ? (size_t)w * (h + h / 2) : 0);
    const auto receive = [&] {
        const int i = waiting.front(), left = i % facts_.columns * w, top = i / facts_.columns * h, wide = std::min(w, facts_.width - left), high = std::min(h, facts_.height - top);
        waiting.pop_front();
        const auto to = [&](uint8_t* plane, int x, int row) { return plane + (size_t)row * stride_ + x * each; };
        if (!degrees_)
            return s_card->receive(to(y, left, top), to(uv, left, top / 2), stride_, wide, high);
        uint8_t* const half = piece.data() + (size_t)w * h;
        const HRESULT hr = s_card->receive(piece.data(), half, w, wide, high);
        const int right = facts_.width - left - wide, below = facts_.height - top - high;
        const int x = degrees_ == 90 ? below : degrees_ == 180 ? right : top, row = degrees_ == 90 ? left : degrees_ == 180 ? below : right;
        rotate_plane(piece.data(), w, wide, high, 1, to(y, x, row), stride_, degrees_);
        rotate_plane(half, w, wide / 2, high / 2, 2, to(uv, x, row / 2), stride_, degrees_);
        return hr;
    };
    std::vector<uint8_t> data;
    std::vector<HevcPicture> pictures;
    HRESULT hr = s_card->open(*sps_) ? S_OK : E_FAIL;
    for (int i = 0; i < (int)facts_.tiles.size() && SUCCEEDED(hr); i++) {
        if (job_ && job_->cancelled())
            return E_ABORT;
        const HeifPhoto::Tile& t = facts_.tiles[(size_t)i];
        if (i % facts_.columns * (int64_t)w >= facts_.width || i / facts_.columns * (int64_t)h >= facts_.height)
            continue;
        uint64_t size = 0;
        bool good = true;
        for (const HeifPart& p : t.parts) {
            good = good && p.at <= file_.size() && p.size <= file_.size() - p.at;
            size += good ? p.size : 0;
        }
        good = good && size <= 256 << 20 && read_headers(t.headers);
        if (good) {
            data.resize((size_t)size);
            size_t at = 0;
            for (const HeifPart& p : t.parts) {
                good = good && file_.read_at(p.at, data.data() + at, (size_t)p.size);
                at += (size_t)p.size;
            }
        }
        reader_.forget();
        pictures.clear();
        good = good && reader_.read_sized(data.data(), data.size(), size_bytes_, &pictures) && !pictures.empty();
        // All of them have the same size.
        if (good) {
            const HevcSps& s = *pictures[0].sps;
            good = s.width == sps_->width && s.height == sps_->height && s.show_width == w && s.show_height == h && s.bits() == sps_->bits() && s.buffers == sps_->buffers;
        }
        if (!good) {
            ++*missing;
            continue;
        }
        if (s_card->waiting() == HevcCard::kWaiting)
            hr = receive();
        if (SUCCEEDED(hr))
            hr = s_card->draw(pictures[0]);
        if (SUCCEEDED(hr))
            hr = s_card->send(pictures[0].slot);
        waiting.push_back(i);
    }
    while (SUCCEEDED(hr) && !waiting.empty())
        hr = receive();
    return hr;
}

HRESULT HeicPhoto::draw()
{
    const int each = deep_ ? 2 : 1, w = (width_ + 1) & ~1, h = (height_ + 1) & ~1;
    stride_ = w * each;
    pixels_.allocate((size_t)stride_ * (h + h / 2));
    memset(pixels_.data.get(), 128, pixels_.size);
    int missing = 0;
    HRESULT hr;
    {
        const Turn turn;
        hr = draw_tiles(&missing);
        if (FAILED(hr) && hr != E_ABORT) { // the driver can start again in the middle, and what it had is lost
            delete s_card;
            s_card = new HevcCard;
            missing = 0;
            hr = draw_tiles(&missing);
        }
    }
    if (SUCCEEDED(hr) && missing == (int)facts_.tiles.size())
        hr = WINCODEC_ERR_BADIMAGE;
    if (FAILED(hr))
        pixels_ = Buffer();
    cut_ = missing > 0;
    return hr;
}

HRESULT HeicPhoto::CopyPixels(const WICRect* rect, UINT stride, UINT size, BYTE* to)
{
    UINT wide = 0, high = 0;
    GetSize(&wide, &high);
    const WICRect all = {0, 0, (INT)wide, (INT)high}, r = rect ? *rect : all;
    const bool thin = !deep_ || colors_;
    const int64_t row = (int64_t)r.Width * (thin ? 3 : 6);
    if (r.X < 0 || r.Y < 0 || r.Width <= 0 || r.Height <= 0 || r.X > all.Width - r.Width || r.Y > all.Height - r.Height || row > stride || (uint64_t)stride * (r.Height - 1) + row > size)
        return E_INVALIDARG;
    if (!pixels_) {
        const HRESULT hr = draw();
        if (FAILED(hr))
            return hr;
    }
    // With one more point of color at each side, so a part is the same as in the whole picture.
    const int each = deep_ ? 2 : 1, left = facts_.left + r.X, skip = (left & 1) + (left >= 2 ? 2 : 0), count = std::min(skip + r.Width + 2, width_ - left + skip), half = (height_ + 1) / 2;
    const uint8_t *const y = pixels_.data.get(), *const uv = y + (size_t)stride_ * half * 2;
    std::vector<uint8_t> line((size_t)count * 3 * each);
    for (int i = 0; i < r.Height; i++, to += stride) {
        if (job_ && i % 64 == 0 && job_->cancelled())
            return E_ABORT;
        const int at = facts_.top + r.Y + i, near_row = at / 2, far_row = std::min(half - 1, std::max(0, at & 1 ? near_row + 1 : near_row - 1));
        const size_t from = (size_t)(left - skip) * each;
        rows_->row(y + (size_t)at * stride_ + from, uv + (size_t)near_row * stride_ + from, uv + (size_t)far_row * stride_ + from, count, line.data());
        const uint8_t* const p = line.data() + skip * 3 * each;
        if (!colors_) {
            memcpy(to, p, (size_t)row);
            continue;
        }
        for (int x = 0; x < r.Width * 3; x += 3) {
            float c[3];
            for (int k = 0; k < 3; k++) // red first
                c[k] = deep_ ? (float)((const uint16_t*)p)[x + k] / 65535 : (float)p[x + 2 - k] / 255;
            colors_->map(c);
            for (int k = 0; k < 3; k++)
                to[x + 2 - k] = (uint8_t)(c[k] * 255 + 0.5f);
        }
    }
    return S_OK;
}

// ---- What WIC asks ----

HRESULT HeicPhoto::QueryInterface(REFIID id, void** out)
{
    *out = nullptr;
    if (id == __uuidof(IUnknown) || id == __uuidof(IWICBitmapFrameDecode) || id == __uuidof(IWICBitmapSource))
        *out = static_cast<IWICBitmapFrameDecode*>(this);
    else if (id == __uuidof(IWICBitmapDecoder))
        *out = static_cast<IWICBitmapDecoder*>(this);
    if (!*out)
        return E_NOINTERFACE;
    AddRef();
    return S_OK;
}

ULONG HeicPhoto::Release()
{
    const LONG n = InterlockedDecrement(&refs_);
    if (!n)
        delete this;
    return (ULONG)n;
}

HRESULT HeicPhoto::GetFrameCount(UINT* count)
{
    *count = (UINT)std::max(1, facts_.photos);
    return S_OK;
}

HRESULT HeicPhoto::GetFrame(UINT, IWICBitmapFrameDecode** out)
{
    *out = this;
    AddRef();
    return S_OK;
}

HRESULT HeicPhoto::GetSize(UINT* w, UINT* h)
{
    *w = (UINT)(degrees_ ? width_ : facts_.show_width);
    *h = (UINT)(degrees_ ? height_ : facts_.show_height);
    return S_OK;
}

HRESULT HeicPhoto::GetPixelFormat(WICPixelFormatGUID* f)
{
    *f = deep_ && !colors_ ? GUID_WICPixelFormat48bppRGB : GUID_WICPixelFormat24bppBGR;
    return S_OK;
}

HRESULT HeicPhoto::GetResolution(double* x, double* y)
{
    *x = *y = 0; // photos do not know it
    return S_OK;
}

HRESULT HeicPhoto::GetColorContexts(UINT count, IWICColorContext** to, UINT* real)
{
    *real = facts_.icc.empty() ? 0 : 1;
    return *real && count ? to[0]->InitializeFromMemory((const BYTE*)facts_.icc.data(), (UINT)facts_.icc.size()) : S_OK;
}

// WIC reads the data of the camera inside of a JPEG, so it goes into the smallest one.
HRESULT HeicPhoto::GetMetadataQueryReader(IWICMetadataQueryReader** out)
{
    if (camera_)
        return camera_->GetMetadataQueryReader(out);
    std::string exif;
    for (const HeifPart& p : facts_.exif) {
        const size_t at = exif.size();
        if (p.size > 1 << 20 || at > 1 << 20)
            return WINCODEC_ERR_PROPERTYNOTFOUND;
        exif.resize(at + (size_t)p.size);
        if (p.size && !file_.read_at(p.at, &exif[at], (size_t)p.size))
            return WINCODEC_ERR_PROPERTYNOTFOUND;
    }
    // First, how far it starts.
    const auto byte = [&](size_t i) { return (uint32_t)(uint8_t)exif[i]; };
    const uint64_t from = exif.size() < 4 ? 0 : 4 + (uint64_t)(byte(0) << 24 | byte(1) << 16 | byte(2) << 8 | byte(3));
    if (exif.size() < 12 || from + 8 > exif.size() || exif.size() - from > 65000)
        return WINCODEC_ERR_PROPERTYNOTFOUND;
    exif.erase(0, (size_t)from);
    const size_t n = exif.size() + 8;
    std::string j = "\xFF\xD8\xFF\xE1";
    j += (char)(n >> 8);
    j += (char)n;
    j += std::string("Exif\0\0", 6) + exif;
    j += std::string("\xFF\xDB\0\x43\0", 5) + std::string(64, 1);
    j += std::string("\xFF\xC0\0\x0B\x08\0\1\0\1\1\1\x11\0", 13);
    for (const char kind : {'\0', '\x10'})
        j += std::string("\xFF\xC4\0\x14", 4) + kind + '\1' + std::string(16, 0);
    j += std::string("\xFF\xDA\0\x08\1\1\0\0\x3F\0\x3F\xFF\xD9", 13);
    Com<IStream> stream;
    *stream.put() = SHCreateMemStream((const BYTE*)j.data(), (UINT)j.size());
    Com<IWICBitmapDecoder> d;
    HRESULT hr = stream ? wic()->CreateDecoderFromStream(stream.get(), nullptr, WICDecodeMetadataCacheOnDemand, d.put()) : E_OUTOFMEMORY;
    if (SUCCEEDED(hr))
        hr = d->GetFrame(0, camera_.put());
    return FAILED(hr) ? hr : camera_->GetMetadataQueryReader(out);
}
