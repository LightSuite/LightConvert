#pragma once

#include <algorithm>

#include "media_mf.h"
#include "pixels.h"

static const int64_t kSecond = 10000000; // units of Media Foundation

struct VideoFrame {
    Com<IMFSample> sample;
    int64_t time = 0, duration = 0; // from the start that was asked
};

// Pictures of a video, in NV12 and in order.
class VideoSource {
public:
    // missing says that the file is right but has no pictures.
    bool open(const Job& job, double start, std::wstring* error, bool* missing);
    bool next(VideoFrame* f); // false at the end

    GUID codec{};
    int width = 0, height = 0;             // of the visible part, before turning it
    int show_width = 0, show_height = 0;   // as the user sees it
    int degrees = 0;                       // clockwise turn that it needs
    double fps = 0, seconds = 0, bitrate = 0; // 0 when they are not known

    YuvColor color;
    bool hdr = false;
    std::wstring note;

private:
    friend class FramePixels;
    HRESULT start(double seconds);
    HRESULT read_type();
    bool read(VideoFrame* f);
    std::wstring path_;
    Fmt format_ = Fmt::None;
    Com<IMFSourceReader> reader_;
    Com<IMFMediaType> native_;
    HRESULT failed_ = S_OK;
    int frame_height_ = 0, stride_ = 0, left_ = 0, top_ = 0;
    int64_t start_ = 0;
    VideoFrame ready_[2];
    int waiting_ = 0;
    bool any_ = false, deep_ = false;
};

// Reads the memory of a frame while it exists.
class FramePixels {
public:
    FramePixels(const VideoFrame& f, const VideoSource& v);
    ~FramePixels();
    const uint8_t *y = nullptr, *uv = nullptr; // nullptr when it fails
    int stride = 0;

private:
    Com<IMFMediaBuffer> buffer_;
    Com<IMF2DBuffer> plane_;
    bool locked_ = false;
    std::vector<uint8_t> eight_; // when the source has more bits
};

// Cuts, scales and turns the pictures of a source.
class FrameShaper {
public:
    // Size of the output for the options, always even.
    void plan(const VideoSource& v, int height, int max_width);
    bool to_nv12(const FramePixels& p, const VideoSource& v, uint8_t* out, int stride);
    bool to_bgra(const FramePixels& p, const VideoSource& v, uint8_t* out, int stride);
    int width = 0, height = 0;

private:
    PlaneScaler luma_, chroma_;
    std::vector<uint8_t> scaled_, turned_;
};

// Picks frames to go down to a number of frames for each second. Times change to regular ones.
class FramePicker {
public:
    explicit FramePicker(double fps) : fps_(fps) {}
    bool take(VideoFrame* f)
    {
        if (fps_ <= 0)
            return true;
        // The picture that is closest to the moment, as far as one alone can know.
        const int64_t tick = (int64_t)(f->time * fps_ / kSecond + std::min(0.5, f->duration * fps_ / kSecond / 2));
        if (tick <= last_)
            return false;
        last_ = tick;
        f->time = (int64_t)(tick * (double)kSecond / fps_ + 0.5);
        return true;
    }

private:
    double fps_;
    int64_t last_ = -1;
};

// Writes video, and sound if there is any, keeping both together.
class VideoWriter {
public:
    // audio can be empty.
    VideoWriter(const Job& job, std::unique_ptr<AudioTrack> audio) : job_(job), audio_(std::move(audio)) {}
    HRESULT open(const std::wstring& path, int width, int height, double fps, double bitrate, const AudioPlan& plan, bool hardware);
    // The pictures must come in order. Each one lasts until the next.
    HRESULT add(Com<IMFSample> sample, int64_t time, int64_t duration);
    HRESULT finish(int64_t end); // of the last picture; 0 uses its duration
    // What went wrong with the sound, if the video is fine.
    std::wstring audio_note() const { return !audio_ ? std::wstring() : audio_->error().empty() ? audio_->source().note : L"Part of the sound was lost. " + audio_->error(); }

private:
    HRESULT flush(int64_t until);
    HRESULT sound_until(int64_t time);
    const Job& job_;
    std::unique_ptr<AudioTrack> audio_;
    MediaWriter writer_;
    DWORD stream_ = 0;
    Com<IMFSample> held_;
    int64_t held_time_ = 0, held_duration_ = 0;
    bool sound_done_ = false;
    std::vector<float> block_;
};

// The custom is BT.601 for small pictures and BT.709 for the others.
inline bool usual_bt709(int height) { return height >= 720; }
double video_bitrate(int width, int height, double fps, int quality, bool wmv);
Com<IMFSample> new_frame(int width, int height, Com<IMFMediaBuffer>* buffer, BYTE** data);
