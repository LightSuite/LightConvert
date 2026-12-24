#include "media_video.h"

#include <algorithm>
#include <cmath>

#include "image.h"

// ---- Reading ----

static const DWORD kVideo = (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM;

HRESULT VideoSource::start(double at)
{
    HRESULT hr = open_reader(path_, format_, true, &reader_);
    if (FAILED(hr))
        return hr;
    hr = reader_->GetNativeMediaType(kVideo, 0, native_.put());
    if (FAILED(hr))
        return MF_E_INVALIDSTREAMNUMBER;
    native_->GetGUID(MF_MT_SUBTYPE, &codec);
    reader_->SetStreamSelection(kVideo, TRUE);
    hr = reader_->SetCurrentMediaType(kVideo, nullptr, new_type(MFMediaType_Video, MFVideoFormat_NV12).get());
    if (SUCCEEDED(hr))
        hr = read_type();
    if (SUCCEEDED(hr) && at > 0)
        reader_seek(reader_.get(), at);
    return hr;
}

HRESULT VideoSource::read_type()
{
    Com<IMFMediaType> t;
    const HRESULT hr = reader_->GetCurrentMediaType(kVideo, t.put());
    if (FAILED(hr))
        return hr;
    UINT32 w = 0, h = 0, px = 1, py = 1, n = 0, d = 1;
    get_pair(t.get(), MF_MT_FRAME_SIZE, &w, &h);
    if (!w || !h || w > 16384 || h > 16384)
        return MF_E_INVALIDMEDIATYPE;
    // The VP9 decoder changes to this one by itself with 10 bits.
    GUID sub{};
    t->GetGUID(MF_MT_SUBTYPE, &sub);
    deep_ = sub == MFVideoFormat_P010 || sub == MFVideoFormat_P016;
    if (!deep_ && sub != MFVideoFormat_NV12)
        return MF_E_INVALIDMEDIATYPE;
    frame_height_ = (int)h;
    stride_ = (int)get_u32(t.get(), MF_MT_DEFAULT_STRIDE, deep_ ? w * 2 : w);
    left_ = top_ = 0;
    width = (int)w;
    height = (int)h;
    // Codecs work in blocks: the visible part can be smaller.
    MFVideoArea area = {};
    UINT32 got = 0;
    if (SUCCEEDED(t->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, (UINT8*)&area, sizeof(area), &got)) && got == sizeof(area) && area.Area.cx > 0 && area.Area.cy > 0 &&
        area.OffsetX.value >= 0 && area.OffsetY.value >= 0 && area.OffsetX.value + area.Area.cx <= (int)w && area.OffsetY.value + area.Area.cy <= (int)h) {
        left_ = area.OffsetX.value & ~1;
        top_ = area.OffsetY.value & ~1;
        width = area.Area.cx;
        height = area.Area.cy;
    }
    // The type of the decoded pictures knows more than the container, but not always.
    const auto either = [&](REFGUID key) {
        const UINT32 v = get_u32(t.get(), key);
        return v ? v : get_u32(native_.get(), key);
    };
    const UINT32 range = either(MF_MT_VIDEO_NOMINAL_RANGE), transfer = either(MF_MT_TRANSFER_FUNCTION);
    get_pair(native_.get(), MF_MT_PIXEL_ASPECT_RATIO, &px, &py);
    get_pair(native_.get(), MF_MT_FRAME_RATE, &n, &d);
    fps = n && d ? (double)n / d : 0;
    if (fps > 1000 || fps < 0.01)
        fps = 0;
    bitrate = get_u32(native_.get(), MF_MT_AVG_BITRATE);
    hdr = transfer == MFVideoTransFunc_2084 || transfer == MFVideoTransFunc_HLG;
    const UINT32 matrix = either(MF_MT_YUV_MATRIX);
    color.bt709 = matrix ? matrix != MFVideoTransferMatrix_BT601 : usual_bt709(height);
    color.full = range == MFNominalRange_0_255;
    degrees = (int)(get_u32(native_.get(), MF_MT_VIDEO_ROTATION) % 360 / 90 * 90);
    show_width = width;
    show_height = height;
    if (px && py && px != py && px < 1000000 && py < 1000000) { // pixels that are not square
        show_width = (int)std::lround((double)width * px / py);
        if (show_width < 1 || show_width > 16384)
            show_width = width;
    }
    if (degrees % 180)
        std::swap(show_width, show_height);
    return S_OK;
}

bool VideoSource::read(VideoFrame* f)
{
    for (;;) {
        DWORD flags = 0;
        LONGLONG time = 0;
        Com<IMFSample> s;
        const HRESULT hr = reader_->ReadSample(kVideo, 0, nullptr, &flags, &time, s.put());
        if (FAILED(hr) || (flags & MF_SOURCE_READERF_ERROR)) {
            failed_ = FAILED(hr) ? hr : MF_E_INVALID_STREAM_DATA;
            if (any_)
                note = L"The file is damaged. The video after the damage was lost";
            return false;
        }
        if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) {
            const int w = width, h = height;
            if (FAILED(read_type()))
                return false;
            if (any_ && (w != width || h != height)) {
                note = L"The video changes its size in the middle. The rest was lost";
                return false;
            }
        }
        if (s) {
            LONGLONG d = 0;
            s->GetSampleDuration(&d);
            if (format_ == Fmt::Mkv && !any_)
                fps = d > 0 ? (double)kSecond / d : 0; // its type says half or nothing at all
            f->sample = s;
            f->time = time - start_;
            f->duration = d > 0 ? d : (int64_t)(kSecond / (fps > 0 ? fps : 25));
            any_ = true;
            return true;
        }
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM)
            return false;
    }
}

bool VideoSource::open(const Job& job, double at, std::wstring* error, bool* missing)
{
    path_ = job.input;
    format_ = job.from;
    const double shift = edits_of(job).video;
    start_ = std::llround((at + shift) * kSecond);
    HRESULT hr = start(at > 0 ? at + shift : 0);
    *missing = hr == MF_E_INVALIDSTREAMNUMBER;
    if (FAILED(hr)) {
        *error = *missing ? L"The file has no video" : native_ ? codec_error(codec, hr) : media_error(hr);
        return false;
    }
    seconds = reader_seconds(reader_.get());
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
        *error = FAILED(failed_) ? codec_error(codec, failed_) : L"There is no video in that part of the file";
        return false;
    }
    return true;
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

FramePixels::FramePixels(const VideoFrame& f, const VideoSource& v)
{
    if (FAILED(f.sample->ConvertToContiguousBuffer(buffer_.put())))
        return;
    BYTE* p = nullptr;
    LONG pitch = 0;
    DWORD size = 0;
    plane_ = buffer_.as<IMF2DBuffer>();
    if (plane_) {
        if (FAILED(plane_->Lock2D(&p, &pitch))) {
            plane_.reset();
            return;
        }
    } else {
        if (FAILED(buffer_->Lock(&p, nullptr, &size)))
            return;
        pitch = v.stride_;
        if (pitch < v.width * (v.deep_ ? 2 : 1) || (uint64_t)pitch * v.frame_height_ * 3 / 2 > size) {
            buffer_->Unlock();
            return;
        }
    }
    locked_ = true;
    stride = (int)pitch;
    const int left = v.left_ * (v.deep_ ? 2 : 1);
    y = p + (ptrdiff_t)v.top_ * pitch + left;
    uv = p + (ptrdiff_t)(v.frame_height_ + v.top_ / 2) * pitch + left;
    if (v.deep_) {
        // The high byte of each number is the picture of 8 bits.
        const int w = (v.width + 1) & ~1, h = v.height, half = (h + 1) / 2;
        eight_.resize((size_t)w * (h + half));
        for (int row = 0; row < h + half; row++) {
            const uint8_t* from = (row < h ? y + (ptrdiff_t)row * pitch : uv + (ptrdiff_t)(row - h) * pitch) + 1;
            uint8_t* to = &eight_[(size_t)row * w];
            for (int x = 0; x < (row < h ? v.width : w); x++)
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

bool FrameShaper::to_nv12(const FramePixels& p, const VideoSource& v, uint8_t* out, int stride)
{
    if (!p.y)
        return false;
    // Scaling first: there is less to turn.
    const bool side = v.degrees % 180;
    const int w = side ? height : width, h = side ? width : height;
    // An odd size that is not scaled only loses a line.
    const int from_w = v.width == w + 1 ? w : v.width, from_h = v.height == h + 1 ? h : v.height;
    uint8_t* uv = out + (ptrdiff_t)height * stride;
    if (!v.degrees) {
        luma_.scale(p.y, p.stride, from_w, from_h, 1, out, stride, w, h);
        chroma_.scale(p.uv, p.stride, (from_w + 1) / 2, (from_h + 1) / 2, 2, uv, stride, w / 2, h / 2);
    } else {
        scaled_.resize((size_t)w * h);
        luma_.scale(p.y, p.stride, from_w, from_h, 1, scaled_.data(), w, w, h);
        rotate_plane(scaled_.data(), w, w, h, 1, out, stride, v.degrees);
        chroma_.scale(p.uv, p.stride, (from_w + 1) / 2, (from_h + 1) / 2, 2, scaled_.data(), w, w / 2, h / 2);
        rotate_plane(scaled_.data(), w, w / 2, h / 2, 2, uv, stride, v.degrees);
    }
    if (v.color.full)
        limit_range(out, uv, stride, width, height);
    // The encoders do not write which colors they are, and players guess it from the size.
    if (v.color.bt709 != usual_bt709(height))
        change_matrix(out, uv, stride, width, height, usual_bt709(height));
    return true;
}

bool FrameShaper::to_bgra(const FramePixels& p, const VideoSource& v, uint8_t* out, int stride)
{
    if (!p.y)
        return false;
    const bool side = v.degrees % 180;
    const int w = side ? height : width, h = side ? width : height;
    const size_t pixels = (size_t)w * h;
    scaled_.resize(pixels * 3);
    uint8_t *y = scaled_.data(), *uv = y + pixels;
    luma_.scale(p.y, p.stride, v.width, v.height, 1, y, w, w, h);
    chroma_.scale(p.uv, p.stride, (v.width + 1) / 2, (v.height + 1) / 2, 2, uv, w * 2, w, h);
    int ys = w, cs = w * 2;
    const uint8_t *py = y, *pc = uv;
    std::vector<uint8_t> second;
    if (v.degrees) {
        py = turn(turned_, y, ys, w, h, 1, v.degrees, &ys);
        pc = turn(second, uv, cs, w, h, 2, v.degrees, &cs);
    }
    yuv_to_bgra(py, ys, pc, cs, width, height, v.color, out, stride);
    return true;
}

// ---- Writing ----

double video_bitrate(int width, int height, double fps, int quality, bool wmv)
{
    // 8 Mbps for 1080p at 30 with the usual quality. Bigger pictures need less for each pixel.
    const double size = std::pow(width * (double)height / (1920 * 1080), 0.8), speed = std::pow(std::max(1.0, fps) / 30, 0.6);
    return std::max(100e3, 8e6 * size * speed * std::pow(2, (quality - 90) / 18.0) * (wmv ? 1.4 : 1));
}

Com<IMFSample> new_frame(int width, int height, Com<IMFMediaBuffer>* buffer, BYTE** data)
{
    return new_sample((DWORD)(width * height * 3 / 2), buffer, data);
}

HRESULT VideoWriter::open(const std::wstring& path, int width, int height, double fps, double bitrate, const AudioPlan& plan, bool hardware)
{
    const bool wmv = job_.to == Fmt::Wmv;
    HRESULT hr = writer_.open(path, wmv ? MFTranscodeContainerType_ASF : MFTranscodeContainerType_MPEG4, hardware);
    if (FAILED(hr))
        return hr;
    const Com<IMFMediaType> out = new_type(MFMediaType_Video, wmv ? MFVideoFormat_WMV3 : MFVideoFormat_H264), in = new_type(MFMediaType_Video, MFVideoFormat_NV12);
    if (fps <= 0)
        fps = 30;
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
        params->SetUINT32(CODECAPI_AVEncCommonRateControlMode, eAVEncCommonRateControlMode_UnconstrainedVBR);
        params->SetUINT32(CODECAPI_AVEncCommonMeanBitRate, (UINT32)bitrate);
        params->SetUINT32(CODECAPI_AVEncMPVGOPSize, (UINT32)std::max(1.0, std::round(fps * 4)));
    }
    if (FAILED(hr = writer_.get()->AddStream(out.get(), &stream_)) || FAILED(hr = writer_.get()->SetInputMediaType(stream_, in.get(), params.get())))
        return hr;
    if (audio_ && FAILED(hr = writer_.add_audio(plan)))
        return hr;
    return writer_.get()->BeginWriting();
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

HRESULT VideoWriter::flush(int64_t until)
{
    if (!held_)
        return S_OK;
    const HRESULT hr = sound_until(held_time_ + kSecond / 2);
    if (FAILED(hr))
        return hr;
    held_->SetSampleTime(held_time_);
    held_->SetSampleDuration(std::max<int64_t>(1, until - held_time_));
    const Com<IMFSample> s = std::move(held_);
    return writer_.write(stream_, s.get());
}

HRESULT VideoWriter::add(Com<IMFSample> sample, int64_t time, int64_t duration)
{
    const HRESULT hr = flush(time);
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
    const int64_t again = end - kSecond / 25;
    if (job_.to == Fmt::Wmv && held_ && again > held_time_ + kSecond / 25) {
        // WMV does not say how much the last picture lasts: a long one goes twice.
        Com<IMFMediaBuffer> same;
        Com<IMFSample> copy;
        if (SUCCEEDED(held_->GetBufferByIndex(0, same.put())) && SUCCEEDED(mf()->create_sample(copy.put())) && SUCCEEDED(copy->AddBuffer(same.get())))
            hr = add(std::move(copy), again, end - again);
    }
    if (SUCCEEDED(hr))
        hr = flush(end);
    if (SUCCEEDED(hr) && audio_)
        writer_.get()->NotifyEndOfSegment(stream_);
    if (SUCCEEDED(hr))
        hr = sound_until(INT64_MAX);
    return SUCCEEDED(hr) ? writer_.finish() : hr;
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

static Result encode_video(const Job& job, bool allow_hardware)
{
    Result r;
    const Options& o = job.options;
    const bool wmv = job.to == Fmt::Wmv;
    VideoSource video;
    bool missing = false;
    if (!video.open(job, o.start, &r.error, &missing))
        return r;
    if (video.hdr)
        r.note(L"The video has HDR colors and the result does not: its colors look paler");
    const double seconds = wanted_seconds(o, video.seconds);
    const int64_t end = o.end > 0 ? std::llround((o.end - o.start) * kSecond) : INT64_MAX;

    std::unique_ptr<AudioTrack> audio;
    AudioPlan plan;
    if (!o.mute) {
        std::wstring why;
        std::unique_ptr<AudioSource> source = open_audio(job, &why, &missing);
        if (!source && !missing)
            r.note(L"The video has no sound now. " + why);
        if (source) {
            if (!plan_audio(job.to, *source, o, &plan, &r))
                return r;
            if (plan.channels < source->channels && !o.channels)
                r.note(L"The sound was mixed to two channels");
            audio.reset(new AudioTrack(std::move(source), plan.rate, plan.channels, o.start, o.end));
        }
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
    const double fps = o.fps && (video.fps <= 0 || o.fps < video.fps - 0.01) ? o.fps : video.fps;
    FramePicker picker(o.fps && fps == o.fps ? fps : 0);
    // More than what the original has would only make the file bigger.
    double bitrate = video_bitrate(shape.width, shape.height, fps > 0 ? fps : 30, o.quality, wmv);
    if (video.bitrate > 0) {
        const bool better = video.codec == MFVideoFormat_HEVC || video.codec == MFVideoFormat_AV1 || video.codec == MFVideoFormat_VP90;
        const double size = std::pow(std::min(1.0, shape.width * (double)shape.height / ((double)video.width * video.height)), 0.8);
        bitrate = std::min(bitrate, std::max(150e3, video.bitrate * size * (better ? 2 : 1.25) * std::pow(2, (std::min(90, o.quality) - 90) / 18.0)));
    }

    OutputFile out;
    if (!out.open(job, &r.error, false))
        return r;
    VideoWriter writer(job, std::move(audio));
    const bool hardware = allow_hardware && !wmv && worth_hardware(shape.width, shape.height, seconds * (fps > 0 ? fps : 30));
    HRESULT hr = writer.open(out.temp_path(), shape.width, shape.height, fps, bitrate, plan, hardware);
    VideoFrame f;
    int64_t last = 0;
    while (SUCCEEDED(hr) && video.next(&f) && f.time < end) {
        if (job.cancelled())
            return stopped();
        last = std::min(end, f.time + f.duration);
        if (!picker.take(&f))
            continue;
        const FramePixels pixels(f, video);
        Com<IMFMediaBuffer> buffer;
        BYTE* data = nullptr;
        Com<IMFSample> s = new_frame(shape.width, shape.height, &buffer, &data);
        if (!s)
            return fail(error_text(E_OUTOFMEMORY));
        const bool good = shape.to_nv12(pixels, video, data, shape.width);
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
    if (FAILED(hr) && hardware) // its driver may fail where the encoder of Windows does not
        return encode_video(job, false);
    if (FAILED(hr)) {
        r.error = media_error(hr);
        return r;
    }
    if (!video.note.empty())
        r.note(video.note);
    if (!writer.audio_note().empty())
        r.note(writer.audio_note());
    out.commit(&r);
    return r;
}

Result convert_video(const Job& job)
{
    return encode_video(job, true);
}
