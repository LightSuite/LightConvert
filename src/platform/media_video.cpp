#include "media_video.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "hevc_card.h"
#include "image.h"

// ---- Reading ----

static const DWORD kVideo = (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM;

HRESULT VideoSource::start(double at)
{
    const HevcHere here;
    HRESULT hr = reader_.open(*job_, true);
    if (FAILED(hr))
        return hr;
    hr = reader_->GetNativeMediaType(kVideo, 0, native_.put());
    if (FAILED(hr))
        return MF_E_INVALIDSTREAMNUMBER;
    native_->GetGUID(MF_MT_SUBTYPE, &codec);
    reader_->SetStreamSelection(kVideo, TRUE);
    // Asking for the other one, Windows looks 6 seconds for somebody who changes it.
    hr = reader_->SetCurrentMediaType(kVideo, nullptr, new_type(MFMediaType_Video, is_deep_hevc(native_.get()) ? MFVideoFormat_P010 : MFVideoFormat_NV12).get());
    if (SUCCEEDED(hr))
        hr = read_type();
    if (SUCCEEDED(hr) && at > 0)
        reader_.seek(at);
    return hr;
}

HRESULT VideoSource::read_type()
{
    Com<IMFMediaType> t;
    const HRESULT hr = reader_->GetCurrentMediaType(kVideo, t.put());
    if (FAILED(hr))
        return hr;
    UINT32 w = 0, h = 0, n = 0, d = 1;
    get_pair(t.get(), MF_MT_FRAME_SIZE, &w, &h);
    if (!w || !h || w > 16384 || h > 16384)
        return MF_E_INVALIDMEDIATYPE;
    pixels_ = (uint64_t)w * h;
    if (pixels_ > kMostVideoPixels)
        return E_BOUNDS;
    // The VP9 decoder changes to this one by itself with 10 bits.
    GUID sub{};
    t->GetGUID(MF_MT_SUBTYPE, &sub);
    FrameLayout l;
    l.deep = sub == MFVideoFormat_P010 || sub == MFVideoFormat_P016;
    if (!l.deep && sub != MFVideoFormat_NV12)
        return MF_E_INVALIDMEDIATYPE;
    l.rows = (int)h;
    l.stride = (int)get_u32(t.get(), MF_MT_DEFAULT_STRIDE, l.deep ? w * 2 : w);
    l.width = (int)w;
    l.height = (int)h;
    // Codecs work in blocks: the visible part can be smaller.
    MFVideoArea area = {};
    UINT32 got = 0;
    if (SUCCEEDED(t->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, (UINT8*)&area, sizeof(area), &got)) && got == sizeof(area) && area.Area.cx > 0 && area.Area.cy > 0 &&
        area.OffsetX.value >= 0 && area.OffsetY.value >= 0 && area.OffsetX.value + area.Area.cx <= (int)w && area.OffsetY.value + area.Area.cy <= (int)h) {
        l.left = area.OffsetX.value & ~1;
        l.top = area.OffsetY.value & ~1;
        l.width = area.Area.cx;
        l.height = area.Area.cy;
    }
    // The type of the decoded pictures knows more than the container, but not always.
    const auto either = [&](REFGUID key) {
        const UINT32 v = get_u32(t.get(), key);
        return v ? v : get_u32(native_.get(), key);
    };
    const UINT32 range = either(MF_MT_VIDEO_NOMINAL_RANGE), transfer = either(MF_MT_TRANSFER_FUNCTION);
    aspect_ = 1;
    for (IMFMediaType* from : {native_.get(), t.get()}) { // for MKV only the decoder knows it
        UINT32 x = 1, y = 1;
        get_pair(from, MF_MT_PIXEL_ASPECT_RATIO, &x, &y);
        if (aspect_ == 1 && x && y)
            aspect_ = (double)x / y;
    }
    get_pair(native_.get(), MF_MT_FRAME_RATE, &n, &d);
    fps = n && d ? (double)n / d : 0;
    if (fps > 1000 || fps < 0.01)
        fps = 0;
    bitrate = get_u32(native_.get(), MF_MT_AVG_BITRATE);
    hdr_ = transfer == MFVideoTransFunc_2084 || transfer == MFVideoTransFunc_HLG;
    const UINT32 matrix = either(MF_MT_YUV_MATRIX), primaries = either(MF_MT_VIDEO_PRIMARIES);
    l.color.bt709 = matrix ? matrix != MFVideoTransferMatrix_BT601 : usual_bt709(l.height);
    l.color.full = range == MFNominalRange_0_255;
    // With the numbers of the standard, that are not the ones of Windows.
    const int colors[4] = {primaries == MFVideoPrimaries_BT2020 ? 9 : primaries == MFVideoPrimaries_DCI_P3 ? 11 : 1, transfer == MFVideoTransFunc_2084 ? 16 : transfer == MFVideoTransFunc_HLG ? 18 : 1,
                           matrix == MFVideoTransferMatrix_BT2020_10 || matrix == MFVideoTransferMatrix_BT2020_12 ? 9 : l.color.bt709 ? 1 : 6, l.color.full};
    if (l.deep && ColorMap::needed(colors[0], colors[1])) {
        l.map = layout_.map;
        if (!l.map || memcmp(colors, map_of_, sizeof(colors)))
            l.map = std::make_shared<FrameMap>(colors[0], colors[1], colors[2], l.color.full);
        memcpy(map_of_, colors, sizeof(colors));
    }
    degrees = (int)(get_u32(native_.get(), MF_MT_VIDEO_ROTATION) % 360 / 90 * 90);
    layout_ = l;
    return S_OK;
}

bool VideoSource::read(VideoFrame* f)
{
    for (;;) {
        DWORD flags = 0;
        LONGLONG time = 0;
        Com<IMFSample> s;
        const HRESULT hr = reader_.read(kVideo, &flags, &time, &s);
        if (FAILED(hr) || (flags & MF_SOURCE_READERF_ERROR)) {
            failed_ = FAILED(hr) ? hr : MF_E_INVALID_STREAM_DATA;
            if (any_)
                note = L"The file is damaged. The video after the damage was lost";
            return false;
        }
        if ((flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) || (s && !any_)) { // the decoder knows more now
            const int w = layout_.width, h = layout_.height;
            const double rate = fps;
            if (FAILED(failed_ = read_type()))
                return false;
            if (any_) {
                fps = rate;
                if (w != layout_.width || h != layout_.height)
                    note = L"The video changes its size in the middle. All of it has now the size of the start";
            }
        }
        if (s) {
            LONGLONG d = 0;
            s->GetSampleDuration(&d);
            if (job_->from == Fmt::Mkv && !any_)
                fps = d > 0 ? (double)kSecond / d : 0; // its type says half or nothing at all
            f->sample = s;
            f->layout = layout_;
            f->time = time - start_;
            f->duration = d > 0 ? d : (int64_t)(kSecond / (fps > 0 ? fps : 25));
            any_ = true;
            if (get_u32(s.get(), kDamagedPicture))
                note = L"The file is damaged: some pictures are missing or look wrong";
            return true;
        }
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM)
            return false;
    }
}

bool VideoSource::open(const Job& job, double at, std::wstring* error, bool* missing)
{
    job_ = &job;
    const double shift = edits_of(job).video;
    start_ = std::llround((at + shift) * kSecond);
    HRESULT hr = start(at > 0 ? at + shift : 0);
    *missing = hr == MF_E_INVALIDSTREAMNUMBER;
    if (FAILED(hr)) {
        *error = *missing ? L"The file has no video" : native_ ? codec_error(job.from, codec, hr) : media_error(hr);
        return false;
    }
    reserve_video(job, pixels_, 0);
    seconds = reader_.seconds();
    if (bitrate <= 0 && seconds > 0)
        bitrate = file_size(job.input) * 8.0 / seconds;
    if (seconds > 0 && at >= seconds) {
        *error = L"The file is shorter than the start that was chosen";
        return false;
    }
    // Everything before the start is only there to decode the rest. The picture that was on
    // screen at the start is the first one.
    const int64_t near_start = kSecond / 2000;
    VideoFrame f, before;
    bool first = true, again = false;
    while (read(&f)) {
        if (job.cancelled())
            return false;
        if (first && !again && f.time > near_start && at > 0) {
            // The jump went too far. From the beginning, then.
            again = true;
            any_ = false;
            if (FAILED(start(0)))
                break;
            continue;
        }
        first = false;
        if (f.time <= near_start) {
            before = f;
            if (f.time >= -near_start)
                break;
            continue;
        }
        ready_[1] = f;
        waiting_ = 1;
        break;
    }
    if (before.sample) {
        // A video without pictures at first shows the first one from the start.
        before.duration = std::max<int64_t>(1, before.time + before.duration);
        before.time = 0;
        ready_[0] = before;
        waiting_++;
    } else if (waiting_) {
        ready_[1].duration += ready_[1].time;
        ready_[1].time = 0;
    }
    if (!waiting_) {
        *error = FAILED(failed_) ? codec_error(job.from, codec, failed_) : at > 0 ? L"There is no video in that part of the file" : L"Windows could not decode any picture of this video";
        return false;
    }
    const FrameLayout& l = (before.sample ? ready_[0] : ready_[1]).layout;
    show_width = width = l.width;
    show_height = height = l.height;
    if (aspect_ == 1)
        aspect_ = facts_of(job).aspect;
    if (width * aspect_ >= 1 && width * aspect_ <= 16384)
        show_width = (int)std::lround(width * aspect_);
    if (degrees % 180)
        std::swap(show_width, show_height);
    return true;
}

void VideoSource::color_note(Result* r) const
{
    if (hdr_)
        r->note(layout_.map ? L"The video has HDR colors, and the result has the usual ones" : L"The video has HDR colors and the result does not: its colors look paler");
}

bool VideoSource::next(VideoFrame* f)
{
    if (!waiting_)
        return read(f);
    // The older one is in the first place when there are two.
    VideoFrame& r = ready_[0].sample ? ready_[0] : ready_[1];
    *f = r;
    r = VideoFrame();
    waiting_--;
    return true;
}

// The colors of an HDR frame of 2160p take 23 ms of one processor, more than everything else.
struct MapBands {
    const FrameMap& map;
    const uint8_t *y, *uv;
    int stride, width, height;
    uint8_t *to_y, *to_uv;
    int to_stride;
    volatile LONG next;

    void run()
    {
        const int rows = 128;
        for (int row; (row = (InterlockedIncrement(&next) - 1) * rows) < height;)
            map.frame(y + (ptrdiff_t)row * stride, uv + (ptrdiff_t)(row / 2) * stride, stride, width, std::min(rows, height - row), to_y + (ptrdiff_t)row * to_stride, to_uv + (ptrdiff_t)(row / 2) * to_stride, to_stride);
    }
    static void CALLBACK worker(PTP_CALLBACK_INSTANCE, void* p, PTP_WORK) { ((MapBands*)p)->run(); }
};

FramePixels::FramePixels(const VideoFrame& f)
{
    const FrameLayout& l = f.layout;
    if (FAILED(f.sample->ConvertToContiguousBuffer(buffer_.put())))
        return;
    BYTE *p = nullptr, *memory = nullptr;
    LONG pitch = l.stride;
    DWORD size = 0;
    plane_ = buffer_.as<IMF2DBuffer2>();
    if (plane_) {
        if (FAILED(plane_->Lock2DSize(MF2DBuffer_LockFlags_Read, &p, &pitch, &memory, &size)))
            return;
    } else {
        if (FAILED(buffer_->Lock(&p, nullptr, &size)))
            return;
        memory = p;
    }
    locked_ = true;
    const int each = l.deep ? 2 : 1, left = l.left * each;
    const int64_t row = left + (int64_t)((l.width + 1) & ~1) * each, last = l.rows + l.top / 2 + (l.height + 1) / 2 - 1; // the last row of color
    if (row > pitch || p < memory || last * pitch + row > (int64_t)size - (p - memory))
        return;
    width = l.width;
    height = l.height;
    color = l.color;
    stride = (int)pitch;
    y = p + (ptrdiff_t)l.top * pitch + left;
    uv = p + (ptrdiff_t)(l.rows + l.top / 2) * pitch + left;
    if (l.map) {
        const int w = (width + 1) & ~1, h = (height + 1) & ~1;
        eight_.resize((size_t)w * (h + h / 2));
        MapBands bands = {*l.map, y, uv, stride, width, height, eight_.data(), eight_.data() + (size_t)w * h, w, 0};
        const PTP_WORK work = height > 512 ? CreateThreadpoolWork(MapBands::worker, &bands, nullptr) : nullptr;
        for (int i = 0; work && i < 3; i++)
            SubmitThreadpoolWork(work);
        bands.run();
        if (work) {
            WaitForThreadpoolWorkCallbacks(work, TRUE);
            CloseThreadpoolWork(work);
        }
        stride = w;
        y = eight_.data();
        uv = y + (size_t)w * h;
        color = YuvColor();
    } else if (l.deep) {
        // The high byte of each number is the picture of 8 bits.
        const int w = (width + 1) & ~1, h = height, half = (h + 1) / 2;
        eight_.resize((size_t)w * (h + half));
        for (int row = 0; row < h + half; row++) {
            const uint8_t* from = (row < h ? y + (ptrdiff_t)row * pitch : uv + (ptrdiff_t)(row - h) * pitch) + 1;
            uint8_t* to = &eight_[(size_t)row * w];
            for (int x = 0; x < (row < h ? width : w); x++)
                to[x] = from[x * 2];
        }
        stride = w;
        y = eight_.data();
        uv = y + (size_t)w * h;
    }
}

FramePixels::~FramePixels()
{
    if (locked_ && plane_)
        plane_->Unlock2D();
    else if (locked_)
        buffer_->Unlock();
}

// ---- Shape ----

void FrameShaper::plan(const VideoSource& v, int want, int max_width)
{
    degrees_ = v.degrees;
    double w = v.show_width, h = v.show_height;
    double scale = want > 0 ? want / h : 1;
    if (max_width && w * scale > max_width)
        scale = max_width / w;
    // Sizes are even. Without scaling, an odd size loses its last line.
    width = scale == 1 ? v.show_width & ~1 : (int)std::lround(w * scale / 2) * 2;
    height = scale == 1 ? v.show_height & ~1 : (int)std::lround(h * scale / 2) * 2;
    width = std::max(2, width);
    height = std::max(2, height);
}

static const uint8_t* turn(std::vector<uint8_t>& to, const uint8_t* src, int stride, int width, int height, int channels, int degrees, int* new_stride)
{
    const bool side = degrees % 180;
    *new_stride = (side ? height : width) * channels;
    to.resize((size_t)width * height * channels);
    rotate_plane(src, stride, width, height, channels, to.data(), *new_stride, degrees);
    return to.data();
}

bool FrameShaper::to_nv12(const FramePixels& p, uint8_t* out, int stride)
{
    if (!p.y)
        return false;
    // Scaling first: there is less to turn.
    const bool side = degrees_ % 180;
    const int w = side ? height : width, h = side ? width : height;
    // An odd size that is not scaled only loses a line.
    const int from_w = p.width == w + 1 ? w : p.width, from_h = p.height == h + 1 ? h : p.height;
    uint8_t* uv = out + (ptrdiff_t)height * stride;
    if (!degrees_) {
        luma_.scale(p.y, p.stride, from_w, from_h, 1, out, stride, w, h);
        chroma_.scale(p.uv, p.stride, (from_w + 1) / 2, (from_h + 1) / 2, 2, uv, stride, w / 2, h / 2);
    } else {
        scaled_.resize((size_t)w * h);
        luma_.scale(p.y, p.stride, from_w, from_h, 1, scaled_.data(), w, w, h);
        rotate_plane(scaled_.data(), w, w, h, 1, out, stride, degrees_);
        chroma_.scale(p.uv, p.stride, (from_w + 1) / 2, (from_h + 1) / 2, 2, scaled_.data(), w, w / 2, h / 2);
        rotate_plane(scaled_.data(), w, w / 2, h / 2, 2, uv, stride, degrees_);
    }
    if (p.color.full)
        limit_range(out, uv, stride, width, height);
    // The encoders do not write which colors they are, and players guess it from the size.
    if (p.color.bt709 != usual_bt709(height))
        change_matrix(out, uv, stride, width, height, usual_bt709(height));
    return true;
}

bool FrameShaper::to_bgra(const FramePixels& p, uint8_t* out, int stride)
{
    if (!p.y)
        return false;
    const bool side = degrees_ % 180;
    const int w = side ? height : width, h = side ? width : height;
    const size_t pixels = (size_t)w * h;
    scaled_.resize(pixels * 3);
    uint8_t *y = scaled_.data(), *uv = y + pixels;
    luma_.scale(p.y, p.stride, p.width, p.height, 1, y, w, w, h);
    chroma_.scale(p.uv, p.stride, (p.width + 1) / 2, (p.height + 1) / 2, 2, uv, w * 2, w, h);
    int ys = w, cs = w * 2;
    const uint8_t *py = y, *pc = uv;
    std::vector<uint8_t> second;
    if (degrees_) {
        py = turn(turned_, y, ys, w, h, 1, degrees_, &ys);
        pc = turn(second, uv, cs, w, h, 2, degrees_, &cs);
    }
    yuv_to_bgra(py, ys, pc, cs, width, height, p.color, out, stride);
    return true;
}

// ---- Writing ----

Com<IMFSample> new_frame(int width, int height, Com<IMFMediaBuffer>* buffer, BYTE** data)
{
    return new_sample((DWORD)(width * height * 3 / 2), buffer, data);
}

HRESULT VideoWriter::open(const std::wstring& path, int width, int height, double fps, double bitrate, const AudioPlan& plan, bool hardware, double seconds)
{
    const bool wmv = job_.to == Fmt::Wmv;
    HRESULT hr = writer_.open(path, wmv ? MFTranscodeContainerType_ASF : MFTranscodeContainerType_MPEG4, false, hardware);
    if (FAILED(hr))
        return hr;
    const Com<IMFMediaType> out = new_type(MFMediaType_Video, wmv ? MFVideoFormat_WMV3 : MFVideoFormat_H264), in = new_type(MFMediaType_Video, MFVideoFormat_NV12);
    fps = fps > 0 ? std::max(4.0, fps) : 30; // see the parts of flush()
    usual_ = std::llround(kSecond / fps);
    for (IMFMediaType* t : {out.get(), in.get()}) {
        t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        set_pair(t, MF_MT_FRAME_SIZE, (UINT32)width, (UINT32)height);
        const bool film = std::fabs(fps - std::round(fps)) > 0.005 && std::fabs(fps * 1.001 - std::round(fps * 1.001)) < 0.002; // 29.97 and the like
        set_pair(t, MF_MT_FRAME_RATE, film ? (UINT32)std::lround(fps * 1.001) * 1000 : (UINT32)std::lround(fps * 1000), film ? 1001 : 1000);
        set_pair(t, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        t->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
        t->SetUINT32(MF_MT_YUV_MATRIX, usual_bt709(height) ? MFVideoTransferMatrix_BT709 : MFVideoTransferMatrix_BT601);
    }
    in->SetUINT32(MF_MT_DEFAULT_STRIDE, (UINT32)width);
    out->SetUINT32(MF_MT_AVG_BITRATE, (UINT32)bitrate);
    Com<IMFAttributes> params;
    if (!wmv) {
        out->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High);
        mf()->create_attributes(params.put(), 4);
        // With B frames the sink moves the video one frame later and the sound stays. They save 8%.
        params->SetUINT32(CODECAPI_AVEncMPVDefaultBPictureCount, 0);
        // The bitrate can only change on the way with CBR. Alone, the other one ends up to 50% over what it is asked.
        params->SetUINT32(CODECAPI_AVEncCommonRateControlMode, seconds > 0 ? eAVEncCommonRateControlMode_CBR : eAVEncCommonRateControlMode_UnconstrainedVBR);
        params->SetUINT32(CODECAPI_AVEncCommonMeanBitRate, (UINT32)bitrate);
        params->SetUINT32(CODECAPI_AVEncMPVGOPSize, (UINT32)std::max(1.0, std::round(fps * 4)));
    }
    if (FAILED(hr = writer_.get()->AddStream(out.get(), &stream_)) || FAILED(hr = writer_.get()->SetInputMediaType(stream_, in.get(), params.get())))
        return hr;
    if (audio_ && FAILED(hr = writer_.add_audio(plan)))
        return hr;
    if (FAILED(hr = writer_.get()->BeginWriting()) || !(seconds > 0))
        return hr;
    writer_.get()->GetServiceForStream(stream_, GUID{}, IID_ICodecAPI, (void**)encoder_.put());
    bytes_ = bitrate / 8 * seconds;
    seconds_ = seconds;
    bitrate_ = bitrate;
    return S_OK;
}

// Each second, what is left of the size goes to what is left of the video.
HRESULT VideoWriter::steer(int64_t time)
{
    if (!(seconds_ > 0) || time < steered_ + kSecond)
        return S_OK;
    steered_ = time;
    MF_SINK_WRITER_STATISTICS now = {};
    now.cb = sizeof(now);
    if (FAILED(writer_.get()->GetStatistics(stream_, &now)))
        return S_OK;
    const double used = (double)now.qwByteCountProcessed, at = (double)now.llLastTimestampProcessed / kSecond;
    if (used > bytes_ * 1.01) {
        over_ = used * std::max(1.0, seconds_ / std::max(1.0, at));
        return E_ABORT;
    }
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_UI4;
    // What is still inside of the encoder is going to use as much as the rest did.
    const double now_at = (double)time / kSecond, inside = at > 0 ? used / at * (now_at - at) : 0;
    v.ulVal = (ULONG)std::max(bitrate_ / 5, std::min(bitrate_ * 3, (bytes_ - used - inside) * 8 / std::max(1.0, seconds_ - now_at)));
    if (encoder_)
        encoder_->SetValue(&CODECAPI_AVEncCommonMeanBitRate, &v);
    return S_OK;
}

HRESULT VideoWriter::sound_until(int64_t time)
{
    HRESULT hr = S_OK;
    while (audio_ && !sound_done_ && writer_.audio_time() < time && SUCCEEDED(hr)) {
        if (job_.cancelled())
            return E_ABORT;
        if (audio_->read(&block_)) {
            hr = writer_.write_audio(block_);
        } else {
            sound_done_ = true;
            hr = writer_.end_audio();
        }
    }
    return hr;
}

HRESULT VideoWriter::flush(int64_t until, bool keep)
{
    for (bool parts = held_.get() != nullptr; parts;) {
        // When a picture lasts long, Windows makes the sound wait for the next one, nearly a
        // second for each second. It goes several times then.
        parts = until - held_time_ > kSecond / 2 && audio_ && !sound_done_;
        const int64_t lasts = parts ? kSecond / 4 : std::max<int64_t>(1, until - held_time_);
        HRESULT hr = sound_until(held_time_ + kSecond / 2);
        if (FAILED(hr))
            return hr;
        Com<IMFSample> s = std::move(held_);
        if (parts || keep) {
            Com<IMFMediaBuffer> same;
            if (FAILED(hr = s->GetBufferByIndex(0, same.put())) || FAILED(hr = mf()->create_sample(held_.put())) || FAILED(hr = held_->AddBuffer(same.get())))
                return hr;
        }
        s->SetSampleTime(held_time_);
        s->SetSampleDuration(lasts);
        held_time_ += lasts;
        if (FAILED(hr = writer_.write(stream_, s.get())))
            return hr;
        if (job_.cancelled())
            return E_ABORT;
    }
    return S_OK;
}

HRESULT VideoWriter::add(Com<IMFSample> sample, int64_t time, int64_t duration)
{
    HRESULT hr = flush(time);
    if (SUCCEEDED(hr))
        hr = steer(time);
    held_ = std::move(sample);
    held_time_ = time;
    held_duration_ = duration;
    return hr;
}

HRESULT VideoWriter::finish(int64_t end)
{
    if (end <= held_time_)
        end = held_time_ + held_duration_;
    HRESULT hr = S_OK;
    // WMV gives the length of a normal picture to the last one: a long one goes twice.
    if (job_.to == Fmt::Wmv && end - usual_ > held_time_ + kSecond / 100)
        hr = flush(end - usual_, true);
    if (SUCCEEDED(hr))
        hr = flush(end);
    if (SUCCEEDED(hr) && audio_)
        writer_.get()->NotifyEndOfSegment(stream_);
    if (SUCCEEDED(hr))
        hr = sound_until(INT64_MAX);
    return SUCCEEDED(hr) ? writer_.finish() : hr;
}

void VideoWriter::sound_notes(Result* r) const
{
    if (!audio_)
        return;
    for (const std::wstring& n : audio_->source().lost.notes)
        r->note(n);
    if (!audio_->error().empty())
        r->note(L"Part of the sound was lost. " + audio_->error());
}

// ---- A size to fit in ----

bool SizeTry::fits(const OutputFile& out)
{
    size = most > 0 ? (double)file_size(out.temp_path()) : 0;
    over = size > most;
    return !over;
}

bool SizeTry::missed(const VideoWriter& w, double bytes)
{
    over = w.over() > 0;
    size = over ? w.over() / std::max(1.0, bytes) * most : 0;
    return over;
}

static std::wstring megabytes(double bytes) { return std::to_wstring((int64_t)(bytes / 1e6)) + L" MB"; }

static Result too_much(double most)
{
    return fail(L"This video does not fit in " + megabytes(most) + L". Choose a bigger size, or only a part of it");
}

bool SizeTry::plan(SizeAsk ask, Options* o, SizePlan* p, Result* r)
{
    if (ask.seconds <= 0) {
        r->error = L"Windows does not know how long this video is, so it cannot be made to fit in a size. Choose the original size";
        return false;
    }
    ask.bytes = most;
    ask.below = below;
    if (!plan_size(ask, *o, p)) {
        r->error = !(p->least > 0) || share < 1 ? too_much(most).error : L"This video is too long for " + megabytes(most) + L". Choose " + megabytes(p->least + 1e6) + L" or more, or only a part of it";
        return false;
    }
    std::wstring now;
    if (p->height != ask.height && !o->video_height)
        now = std::to_wstring(p->height) + L" pixels of height";
    if (ask.fps > 0 && p->fps < ask.fps - 0.01 && !o->fps)
        now += (now.empty() ? L"" : L", ") + std::to_wstring((int)std::lround(p->fps)) + L" pictures for each second";
    if (p->channels == 1 && ask.channels > 1 && !o->channels)
        now += (now.empty() ? L"" : L", ") + std::wstring(L"one channel of sound");
    if (!now.empty())
        r->note(L"To fit in " + megabytes(most) + L" it has now " + now);
    height = o->video_height ? 0 : p->height;
    p->video *= share;
    video = p->video / 8 * ask.seconds;
    o->audio_kbps = p->kbps;
    o->channels = p->channels;
    return true;
}

Result fit_size(const Job& job, Result (*make)(const Job&, SizeTry&))
{
    SizeTry t;
    t.most = job.to == Fmt::Mp4 ? size_limit(job.options) : 0;
    for (int tries = 0; tries < 5; tries++) {
        Result r = make(job, t);
        if (!t.over || r.cancelled)
            return r;
        // The encoder cannot use less than some bits for each picture size. By a little, it can use less.
        if (t.height && (t.size > t.most * 1.2 || t.share < 1))
            t.below = t.height, t.share = 1;
        else
            t.share *= std::max(0.3, 1 - (t.size - t.most * 0.985) / t.video);
        t.over = false;
    }
    return too_much(t.most);
}

// ---- Engines ----

// Length of the output in seconds; 0 when it is not known.
static double wanted_seconds(const Options& o, double all)
{
    const double end = o.end > 0 && (all <= 0 || o.end < all) ? o.end : all;
    return std::max(0.0, end - o.start);
}

// The card only wins with few processors and long videos: it takes half a second to start.
// 1440 frames of 1080p (RTX 4090) against 24, 8 and 4 processors: 4.1 s against 3.6, 4.6 against
// 5.2, and 7.0 against 11.9. With 240 frames: 1.4 against 1.0 with 8, and 1.6 against 1.8 with 4.
static bool worth_hardware(int width, int height, double frames)
{
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    const double n = si.dwNumberOfProcessors;
    return n <= 8 && (double)width * height * frames > n * n * 3e7;
}

static Result encode_video(const Job& job, SizeTry& fit, bool allow_hardware)
{
    Result r;
    Options o = job.options;
    const bool wmv = job.to == Fmt::Wmv;
    VideoSource video;
    bool missing = false;
    if (!video.open(job, o.start, &r.error, &missing))
        return r;
    video.color_note(&r);
    const double seconds = wanted_seconds(o, video.seconds);
    const int64_t end = o.end > 0 ? std::llround((o.end - o.start) * kSecond) : INT64_MAX;

    std::unique_ptr<AudioTrack> audio;
    std::unique_ptr<AudioSource> source;
    AudioPlan plan;
    if (!o.mute) {
        std::wstring why;
        source = open_audio(job, &why, &missing);
        if (!source && !missing)
            r.note(L"The video has no sound now. " + why);
    }
    // More than what the original has would only make the file bigger.
    const bool better = video.codec == MFVideoFormat_HEVC || video.codec == MFVideoFormat_AV1 || video.codec == MFVideoFormat_VP90;
    const double as_now = video.bitrate * (better ? 2 : 1.25);
    SizePlan small_one;
    if (fit.most > 0) {
        SizeAsk ask;
        ask.seconds = seconds;
        ask.width = video.show_width;
        ask.height = video.show_height;
        ask.fps = video.fps;
        ask.bitrate = as_now;
        ask.channels = source ? source->channels : 0;
        if (!fit.plan(ask, &o, &small_one, &r))
            return r;
        o.video_height = small_one.height == video.show_height ? 0 : small_one.height;
        o.fps = (int)std::lround(small_one.fps);
    }
    if (source) {
        if (!plan_audio(job.to, *source, o, &plan, &r))
            return r;
        if (plan.channels == 2 && source->channels > 2 && !job.options.channels)
            r.note(L"The sound was mixed to two channels");
        audio.reset(new AudioTrack(job, std::move(source), plan.rate, plan.channels));
    }

    FrameShaper shape;
    // What the encoders of Windows accept.
    const double small = std::min(video.show_width, video.show_height), big = std::max(video.show_width, video.show_height), high = video.show_height;
    double scale = o.video_height ? o.video_height / high : 1;
    const double most = std::min(4096 / big, 2304 / small);
    if (scale > most)
        r.note(L"The video was made smaller: the encoder of Windows only goes up to 4096 x 2304");
    scale = std::max(std::min(scale, most), std::min(most, 48 / small));
    shape.plan(video, scale == 1 ? 0 : std::max(2, (int)std::lround(high * scale)), 0);
    double fps = o.fps && (video.fps <= 0 || o.fps < video.fps - 0.01) ? o.fps : video.fps;
    // H.264 encoder of Windows 11: up to 171 for any size, and to level 5.2 for the big ones.
    const double fastest = wmv ? 1000 : std::min(170.0, 2073600.0 / (((shape.width + 15) / 16) * ((shape.height + 15) / 16)));
    if (fps > fastest) {
        fps = std::max(fps, video.fps);
        fps /= std::ceil(fps / fastest);
        r.note(L"The video has now " + std::to_wstring((int)std::lround(fps)) + L" pictures for each second: the encoder of Windows does not go faster with this size");
    }
    FramePicker picker(video.fps <= 0 || fps < video.fps - 0.01 ? fps : 0);
    double bitrate = video_bitrate(shape.width, shape.height, fps > 0 ? fps : 30, o.quality, wmv);
    if (video.bitrate > 0) {
        const double size = std::pow(std::min(1.0, shape.width * (double)shape.height / ((double)video.width * video.height)), 0.8);
        bitrate = std::min(bitrate, std::max(150e3, as_now * size * std::pow(2, (std::min(90, o.quality) - 90) / 18.0)));
    }

    if (fit.most > 0) // the sound can have other bits than the ones of the plan
        bitrate = std::max(24e3, small_one.video + (audio ? small_one.kbps - plan.kbps : 0) * 1000.0);

    OutputFile out;
    if (!out.open(job, &r.error, false))
        return r;
    reserve_video(job, video.pixels(), (uint64_t)shape.width * shape.height);
    VideoWriter writer(job, std::move(audio));
    const bool hardware = allow_hardware && !wmv && worth_hardware(shape.width, shape.height, seconds * (fps > 0 ? fps : 30));
    HRESULT hr = writer.open(out.temp_path(), shape.width, shape.height, fps, bitrate, plan, hardware, fit.most > 0 ? seconds : 0);
    VideoFrame f;
    int64_t last = 0;
    while (SUCCEEDED(hr) && video.next(&f) && f.time < end) {
        if (job.cancelled())
            return stopped();
        last = std::min(end, f.time + f.duration);
        if (!picker.take(&f))
            continue;
        const FramePixels pixels(f);
        Com<IMFMediaBuffer> buffer;
        BYTE* data = nullptr;
        Com<IMFSample> s = new_frame(shape.width, shape.height, &buffer, &data);
        if (!s)
            return fail(error_text(E_OUTOFMEMORY));
        const bool good = shape.to_nv12(pixels, data, shape.width);
        buffer->Unlock();
        if (!good)
            return fail(L"The video could not be decoded");
        hr = writer.add(std::move(s), f.time, f.duration);
        if (seconds > 0)
            job.report(std::min(1.0, (double)f.time / kSecond / seconds));
    }
    if (job.cancelled())
        return stopped();
    if (SUCCEEDED(hr))
        hr = writer.finish(last);
    if (job.cancelled())
        return stopped();
    if (fit.missed(writer, bitrate / 8 * seconds))
        return r;
    if (FAILED(hr) && hardware && !(job.output && job.output->refused)) // its driver may fail where the encoder of Windows does not
        return encode_video(job, fit, false);
    if (FAILED(hr)) {
        r.error = writer_error(hr);
        return r;
    }
    if (!fit.fits(out))
        return r;
    if (!video.note.empty())
        r.note(video.note);
    writer.sound_notes(&r);
    out.commit(&r);
    return r;
}

Result convert_video(const Job& job)
{
    return fit_size(job, [](const Job& j, SizeTry& t) { return encode_video(j, t, true); });
}
