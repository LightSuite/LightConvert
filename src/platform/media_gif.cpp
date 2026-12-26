#include <algorithm>
#include <cmath>
#include <cstring>

#include "gif_writer.h"
#include "image.h"
#include "media_video.h"

static const int kGifWidth = 480, kGifFps = 12, kGifSeconds = 60;

Result video_to_gif(const Job& job)
{
    Result r;
    const Options& o = job.options;
    VideoSource video;
    bool missing = false;
    if (!video.open(job, o.start, &r.error, &missing))
        return r;
    video.color_note(&r);
    double seconds = video.seconds > 0 ? video.seconds : 0;
    if (o.end > 0 && (seconds <= 0 || o.end < seconds))
        seconds = o.end;
    seconds = std::max(0.0, seconds - o.start);
    int64_t end = o.end > 0 ? std::llround((o.end - o.start) * kSecond) : INT64_MAX;
    if (o.end <= 0 && seconds > kGifSeconds + 0.5) {
        end = kGifSeconds * kSecond;
        seconds = kGifSeconds;
        r.note(L"The GIF has only the first " + std::to_wstring(kGifSeconds) + L" seconds. Choose a start and an end to get another part");
    }

    FrameShaper shape;
    shape.plan(video, o.video_height, o.video_height ? 0 : kGifWidth);
    // The time of a GIF frame is in hundredths of a second, and programs do not accept less than 2.
    const double want = std::min(50, o.fps ? o.fps : kGifFps);
    FramePicker picker(video.fps > 0 && want > video.fps - 0.01 && video.fps <= 50 ? 0 : want);
    OutputFile out;
    if (!out.open(job, &r.error))
        return r;
    GifWriter gif([&](const uint8_t* p, size_t n) { return out.write(p, n); }, shape.width, shape.height);
    std::vector<uint8_t> pixels((size_t)shape.width * shape.height * 4);
    const auto hundredths = [](int64_t t) { return (t + kSecond / 200) / (kSecond / 100); };
    VideoFrame f;
    int64_t last = 0;
    bool good = true;
    while (good && video.next(&f) && f.time < end) {
        if (job.cancelled())
            return stopped();
        last = f.time + f.duration;
        if (!picker.take(&f))
            continue;
        if (!shape.to_bgra(FramePixels(f), pixels.data(), shape.width * 4))
            return fail(L"The video could not be decoded");
        good = gif.add(pixels.data(), shape.width * 4, hundredths(f.time));
        if (seconds > 0)
            job.report(std::min(1.0, (double)f.time / kSecond / seconds));
    }
    if (job.cancelled())
        return stopped();
    gif.finish(hundredths(std::min(last, end)));
    if (!video.note.empty())
        r.note(video.note);
    out.commit(&r);
    return r;
}

// ---- One picture ----

// How interesting a picture is: black and flat ones have nearly nothing.
static double interest(const FramePixels& p)
{
    double sum = 0, squares = 0;
    int n = 0;
    for (int y = 0; p.y && y < p.height; y += 8)
        for (int x = 0; x < p.width; x += 8, n++) {
            const double l = p.y[(ptrdiff_t)y * p.stride + x];
            sum += l;
            squares += l * l;
        }
    return n ? std::sqrt(std::max(0.0, squares / n - sum / n * (sum / n))) : 0;
}

Result video_to_picture(const Job& job)
{
    Result r;
    const Options& o = job.options;
    // Without a chosen moment: the first picture if it shows something, or one from later.
    std::unique_ptr<VideoSource> best;
    VideoFrame frame;
    double most = -1;
    bool missing = false;
    const double tries[] = {0, 0.02, 0.1, 0.25, 0.5, 0.75};
    for (const double part : tries) {
        if (job.cancelled())
            return stopped();
        const double at = o.start > 0 ? o.start : part * (best ? best->seconds : 0);
        if (part > 0 && at <= 0)
            break;
        auto v = std::make_unique<VideoSource>();
        std::wstring error;
        VideoFrame f;
        if (!v->open(job, at, &error, &missing) || !v->next(&f)) {
            if (!best)
                return fail(error);
            break;
        }
        const double i = interest(FramePixels(f));
        if (i > most) {
            most = i;
            best = std::move(v);
            frame = f;
        }
        if (o.start > 0 || most > 12)
            break;
    }
    best->color_note(&r);
    FrameShaper shape;
    shape.plan(*best, o.video_height, 0);
    if (!o.video_height && shape.width != best->show_width)
        shape.width = best->show_width; // only videos need even sizes
    if (!o.video_height && shape.height != best->show_height)
        shape.height = best->show_height;
    Bitmap b;
    b.width = shape.width;
    b.height = shape.height;
    b.pixels.allocate((size_t)b.stride() * b.height);
    if (!shape.to_bgra(FramePixels(frame), b.pixels.data.get(), b.stride()))
        return fail(L"The video could not be decoded");
    Picture p;
    p.pixels = from_bitmap(b);
    p.width = b.width;
    p.height = b.height;
    OutputFile out;
    if (!out.open(job, &r.error, false) || !encode_picture(p, job, out.temp_path(), &r.error))
        return r;
    out.commit(&r);
    return r;
}

// ---- GIF to video ----

static UINT gif_number(IWICMetadataQueryReader* q, const wchar_t* name)
{
    PROPVARIANT v;
    PropVariantInit(&v);
    UINT n = 0;
    if (q && SUCCEEDED(q->GetMetadataByName(name, &v)))
        n = v.vt == VT_UI1 ? v.bVal : v.vt == VT_UI2 ? v.uiVal : 0;
    PropVariantClear(&v);
    return n;
}

static Result encode_gif(const Job& job, SizeTry& fit)
{
    Result r;
    Options o = job.options;
    const bool wmv = job.to == Fmt::Wmv;
    Com<IWICBitmapDecoder> decoder;
    HRESULT hr = wic()->CreateDecoderFromFilename(long_path(job.input).c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, decoder.put());
    UINT count = 0, w = 0, h = 0;
    Com<IWICMetadataQueryReader> all;
    if (FAILED(hr) || FAILED(hr = decoder->GetFrameCount(&count)) || !count)
        return fail(error_text(FAILED(hr) ? hr : E_FAIL));
    decoder->GetMetadataQueryReader(all.put());
    w = gif_number(all.get(), L"/logscrdesc/Width");
    h = gif_number(all.get(), L"/logscrdesc/Height");
    if (!w || !h) {
        Com<IWICBitmapFrameDecode> f;
        if (FAILED(hr = decoder->GetFrame(0, f.put())) || FAILED(hr = f->GetSize(&w, &h)))
            return fail(error_text(hr));
    }
    if (!w || !h || (uint64_t)w * h > kMostVideoPixels)
        return fail(L"The picture is too big for a video");

    // The times first: they decide the length and the speed.
    std::vector<UINT> delays(count);
    double total = 0;
    UINT shortest = 1000;
    for (UINT i = 0; i < count; i++) {
        Com<IWICBitmapFrameDecode> f;
        Com<IWICMetadataQueryReader> q;
        if (FAILED(decoder->GetFrame(i, f.put())))
            break;
        f->GetMetadataQueryReader(q.put());
        delays[i] = gif_number(q.get(), L"/grctlext/Delay");
        if (delays[i] < 2)
            delays[i] = 10; // as every browser does
        total += delays[i];
        shortest = std::min(shortest, delays[i]);
        if (job.cancelled())
            return stopped();
    }
    const double fps = std::min(60.0, std::max(1.0, 100.0 / shortest));
    const int64_t start = std::llround(o.start * 100), end = o.end > 0 ? std::llround(o.end * 100) : INT64_MAX;
    const double seconds = (std::min(total, (double)end) - (double)start) / 100;
    if (seconds <= 0)
        return fail(L"The file is shorter than the start that was chosen");

    // Encoders need some size, and even numbers: tiny ones grow by whole pixels, and odd ones
    // repeat their last line.
    int times = 1;
    while (std::min(w, h) * times < 64)
        times++;
    double scale = times, bitrate = 0;
    if (fit.most > 0) {
        SizeAsk ask;
        ask.seconds = seconds;
        ask.width = (int)w * times;
        ask.height = (int)h * times;
        ask.fps = fps;
        SizePlan p;
        if (!fit.plan(ask, &o, &p, &r))
            return r;
        bitrate = p.video;
        o.video_height = p.height == ask.height ? 0 : p.height;
        o.fps = (int)std::lround(p.fps);
    }
    if (o.video_height)
        scale = (double)o.video_height / h;
    scale = std::min(scale, std::min(4096.0 / std::max(w, h), 2304.0 / std::min(w, h)));
    const bool whole = scale == std::floor(scale);
    const int ow = ((int)std::lround(w * scale) + 1) & ~1, oh = ((int)std::lround(h * scale) + 1) & ~1;
    const bool bt709 = usual_bt709(oh);

    OutputFile out;
    if (!out.open(job, &r.error, false))
        return r;
    reserve_video(job, (uint64_t)w * h, (uint64_t)ow * oh); // four pictures of the GIF are like a decoder
    VideoWriter writer(job, nullptr);
    hr = writer.open(out.temp_path(), ow, oh, fps, bitrate > 0 ? bitrate : video_bitrate(ow, oh, fps, o.quality, wmv), AudioPlan(), false, bitrate > 0 ? seconds : 0);

    const size_t bytes = (size_t)w * h * 4;
    std::vector<uint8_t> canvas(bytes), saved, piece, flat((size_t)ow * oh * 4), solid(bytes);
    PlaneScaler scaler;
    FramePicker picker(o.fps && o.fps < fps ? o.fps : 0);
    const uint8_t back = o.black_background ? 0 : 255;
    int64_t time = 0, last = 0;
    UINT old_dispose = 0;
    RECT old = {};
    bool see_through = false;
    for (UINT i = 0; i < count && SUCCEEDED(hr) && time < end; i++) {
        if (job.cancelled())
            return stopped();
        Com<IWICBitmapFrameDecode> f;
        Com<IWICMetadataQueryReader> q;
        UINT fw = 0, fh = 0;
        if (FAILED(decoder->GetFrame(i, f.put())) || FAILED(f->GetSize(&fw, &fh))) {
            r.note(L"The file is damaged. The pictures after the damage were lost");
            break;
        }
        f->GetMetadataQueryReader(q.put());
        const UINT left = gif_number(q.get(), L"/imgdesc/Left"), top = gif_number(q.get(), L"/imgdesc/Top"), dispose = gif_number(q.get(), L"/grctlext/Disposal");
        // What the last picture leaves behind.
        if (old_dispose == 2)
            for (LONG y = old.top; y < old.bottom; y++)
                memset(canvas.data() + ((size_t)y * w + old.left) * 4, 0, (size_t)(old.right - old.left) * 4);
        else if (old_dispose == 3 && !saved.empty())
            canvas = saved;
        if (dispose == 3)
            saved = canvas;
        const Com<IWICBitmapSource> pixels = to_format(f.get(), GUID_WICPixelFormat32bppBGRA);
        const UINT cw = left < w ? std::min(fw, w - left) : 0, ch = top < h ? std::min(fh, h - top) : 0;
        old = {(LONG)std::min(left, w), (LONG)std::min(top, h), (LONG)(std::min(left, w) + cw), (LONG)(std::min(top, h) + ch)};
        old_dispose = dispose;
        if (cw && ch && pixels) {
            piece.resize((size_t)cw * ch * 4);
            const WICRect rect = {0, 0, (INT)cw, (INT)ch};
            if (SUCCEEDED(pixels->CopyPixels(&rect, cw * 4, (UINT)piece.size(), piece.data())))
                for (UINT y = 0; y < ch; y++)
                    for (UINT x = 0; x < cw; x++)
                        if (piece[((size_t)y * cw + x) * 4 + 3])
                            memcpy(&canvas[((size_t)(y + top) * w + x + left) * 4], &piece[((size_t)y * cw + x) * 4], 4);
        }
        VideoFrame at;
        at.time = std::max<int64_t>(0, time - start) * (kSecond / 100);
        at.duration = (std::min(end, time + (int64_t)delays[i]) - std::max(time, start)) * (kSecond / 100);
        time += delays[i];
        if (at.duration <= 0)
            continue;
        last = at.time + at.duration;
        if (!picker.take(&at))
            continue;
        for (size_t p = 0; p < bytes; p += 4) {
            const bool clear = !canvas[p + 3];
            see_through = see_through || clear;
            for (int c = 0; c < 3; c++)
                solid[p + c] = clear ? back : canvas[p + c];
        }
        if (whole) {
            for (int y = 0; y < oh; y++) {
                const uint8_t* src = &solid[(size_t)std::min<int>(y / (int)scale, (int)h - 1) * w * 4];
                uint32_t* to = (uint32_t*)&flat[(size_t)y * ow * 4];
                for (int x = 0; x < ow; x++)
                    memcpy(to + x, src + (size_t)std::min<int>(x / (int)scale, (int)w - 1) * 4, 4);
            }
        } else {
            scaler.scale(solid.data(), (int)w * 4, (int)w, (int)h, 4, flat.data(), ow * 4, ow, oh);
        }
        Com<IMFMediaBuffer> buffer;
        BYTE* data = nullptr;
        Com<IMFSample> s = new_frame(ow, oh, &buffer, &data);
        if (!s)
            return fail(error_text(E_OUTOFMEMORY));
        bgra_to_nv12(flat.data(), ow * 4, ow, oh, bt709, data, data + (size_t)ow * oh, ow);
        buffer->Unlock();
        hr = writer.add(std::move(s), at.time, at.duration);
        job.report(std::min(1.0, (double)at.time / kSecond / seconds));
    }
    if (SUCCEEDED(hr))
        hr = writer.finish(last);
    if (job.cancelled())
        return stopped();
    if (fit.missed(writer, bitrate / 8 * seconds))
        return r;
    if (FAILED(hr)) {
        r.error = writer_error(hr);
        return r;
    }
    if (!fit.fits(out))
        return r;
    if (see_through)
        r.note(std::wstring(L"Videos have no transparency: it is ") + (o.black_background ? L"black" : L"white") + L" now");
    out.commit(&r);
    return r;
}

Result gif_to_video(const Job& job)
{
    return fit_size(job, encode_gif);
}
