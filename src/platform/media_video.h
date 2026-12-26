#pragma once

#include <algorithm>

#include "color_map.h"
#include "media_mf.h"
#include "pixels.h"
#include "video_plan.h"

static const int64_t kSecond = 10000000; // units of Media Foundation

// Where the picture is in the memory of a frame. It can change in the middle of a video.
struct FrameLayout {
    int width = 0, height = 0; // of the visible part, before turning it
    int stride = 0, rows = 0, left = 0, top = 0;
    bool deep = false; // 16 bits for each number
    YuvColor color;
    std::shared_ptr<const FrameMap> map; // for the colors that need it
};

struct VideoFrame {
    Com<IMFSample> sample;
    int64_t time = 0, duration = 0; // from the start that was asked
    FrameLayout layout;
};

// Pictures of a video, in NV12 and in order.
class VideoSource {
public:
    // missing says that the file is right but has no pictures.
    bool open(const Job& job, double start, std::wstring* error, bool* missing);
    bool next(VideoFrame* f); // false at the end

    GUID codec{};
    int width = 0, height = 0;             // of the first picture, before turning it
    int show_width = 0, show_height = 0;   // as the user sees it
    int degrees = 0;                       // clockwise turn that it needs
    double fps = 0, seconds = 0, bitrate = 0; // 0 when they are not known

    std::wstring note;
    void color_note(Result* r) const;

    uint64_t pixels() const { return pixels_; }

private:
    HRESULT start(double seconds);
    HRESULT read_type();
    bool read(VideoFrame* f);
    const Job* job_ = nullptr;
    MediaReader reader_;
    Com<IMFMediaType> native_;
    HRESULT failed_ = S_OK;
    bool hdr_ = false;
    int map_of_[4] = {}; // what the map of the layout is made for
    FrameLayout layout_; // of the next one
    uint64_t pixels_ = 0; // that the decoder keeps for each picture
    double aspect_ = 1; // width of a pixel
    int64_t start_ = 0;
    VideoFrame ready_[2];
    int waiting_ = 0;
    bool any_ = false;
};

// Reads the memory of a frame while it exists.
class FramePixels {
public:
    explicit FramePixels(const VideoFrame& f);
    ~FramePixels();
    const uint8_t *y = nullptr, *uv = nullptr; // nullptr when it fails
    int stride = 0, width = 0, height = 0;
    YuvColor color;

private:
    Com<IMFMediaBuffer> buffer_;
    Com<IMF2DBuffer2> plane_;
    bool locked_ = false;
    std::vector<uint8_t> eight_; // when the source has more bits
};

// Cuts, scales and turns pictures.
class FrameShaper {
public:
    // Size of the output for the options, always even.
    void plan(const VideoSource& v, int height, int max_width);
    bool to_nv12(const FramePixels& p, uint8_t* out, int stride);
    bool to_bgra(const FramePixels& p, uint8_t* out, int stride);
    int width = 0, height = 0;

private:
    int degrees_ = 0;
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
    VideoWriter(const Job& job, std::unique_ptr<AudioTrack> audio) : job_(job), audio_(std::move(audio)), writer_(job) {}
    // With seconds, the video keeps that bitrate as a whole: what an easy part does not use is for the others.
    HRESULT open(const std::wstring& path, int width, int height, double fps, double bitrate, const AudioPlan& plan, bool hardware, double seconds = 0);
    // The pictures must come in order. Each one lasts until the next.
    HRESULT add(Com<IMFSample> sample, int64_t time, int64_t duration);
    HRESULT finish(int64_t end); // of the last picture; 0 uses its duration
    void sound_notes(Result* r) const;
    double over() const { return over_; } // bytes that the video was going to have, when it is too much

private:
    HRESULT steer(int64_t time);
    HRESULT flush(int64_t until, bool keep = false); // keep leaves the same picture for what follows
    HRESULT sound_until(int64_t time);
    const Job& job_;
    std::unique_ptr<AudioTrack> audio_;
    MediaWriter writer_;
    DWORD stream_ = 0;
    Com<IMFSample> held_;
    int64_t held_time_ = 0, held_duration_ = 0, usual_ = 0;
    bool sound_done_ = false;
    Com<ICodecAPI> encoder_;
    double bytes_ = 0, seconds_ = 0, bitrate_ = 0, over_ = 0;
    int64_t steered_ = 0;
    std::vector<float> block_;
};

// The custom is BT.601 for small pictures and BT.709 for the others.
inline bool usual_bt709(int height) { return height >= 720; }

// A result that has to fit in a size. When it does not, it is made again with less.
struct SizeTry {
    double most = 0;               // bytes; 0 has no limit
    double share = 1;              // of the bits that should fit
    double video = 0;              // bytes for the pictures in the last try
    int height = 0, below = 0;     // of the last try, and the one that was too much
    bool over = false;             // it did not fit
    double size = 0;               // what it was going to weigh then
    bool fits(const OutputFile& out);
    bool missed(const VideoWriter& w, double bytes); // it was going to have more than the bytes of its plan
    // The size, speed and bits of the video. It puts in o what the sound needs.
    bool plan(SizeAsk ask, Options* o, SizePlan* p, Result* r);
};
Result fit_size(const Job& job, Result (*make)(const Job&, SizeTry&));
Com<IMFSample> new_frame(int width, int height, Com<IMFMediaBuffer>* buffer, BYTE** data);
