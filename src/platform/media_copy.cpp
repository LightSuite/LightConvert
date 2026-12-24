#include <algorithm>
#include <cmath>
#include <deque>

#include "media_video.h"

// Moves the compressed sound and video to another container without touching them.

struct Packet {
    Com<IMFSample> sample;
    int64_t time = 0, decode = 0, duration = 0;
};

static const size_t kAhead = 48; // no video of the real world mixes the order of more than 16

// One stream of the original, with the times that the new container needs.
class PacketSource {
public:
    HRESULT open(const Job& job, DWORD stream)
    {
        stream_ = stream;
        HRESULT hr = open_reader(job.input, job.from, false, &reader_);
        if (SUCCEEDED(hr))
            hr = reader_->GetNativeMediaType(stream, 0, type.put());
        if (SUCCEEDED(hr))
            hr = reader_->SetStreamSelection(stream, TRUE);
        if (SUCCEEDED(hr))
            hr = reader_->SetCurrentMediaType(stream, nullptr, type.get());
        if (FAILED(hr))
            return hr;
        seconds = reader_seconds(reader_.get());
        fill();
        if (ahead_.empty())
            return MF_E_INVALID_STREAM_DATA;
        first = ahead_[0].time;
        // How much later than its place in order a picture can be needed.
        for (size_t i = 0; i < ahead_.size() && (i + kAhead / 2 < ahead_.size() || end_); i++)
            delay_ = std::max(delay_, order_[i] - ahead_[i].time);
        return S_OK;
    }
    // 1, 0 at the end, -1 when the order of the pictures does not make sense.
    int next(Packet* p)
    {
        fill();
        if (failed_)
            return -1;
        if (ahead_.empty())
            return 0;
        *p = ahead_.front();
        ahead_.pop_front();
        p->decode = order_.front() - first;
        order_.pop_front();
        p->time += delay_ - first;
        if (p->time < p->decode || p->decode <= last_)
            return -1;
        last_ = p->decode;
        if (p->duration <= 0)
            p->duration = order_.empty() ? 1 : std::max<int64_t>(1, order_.front() - first - p->decode);
        return 1;
    }
    // Sound has no order to fix, but MKV rounds its times to a millisecond.
    void smooth(double frame)
    {
        step_ = frame;
        delay_ = 0;
        for (size_t i = 0; i < ahead_.size(); i++)
            smooth_one(i);
    }
    int64_t span() const { return ahead_.size() > 1 ? (ahead_.back().time - first) / (int64_t)(ahead_.size() - 1) : 0; }

    Com<IMFMediaType> type;
    double seconds = 0;
    int64_t first = 0;
    int64_t delay() const { return delay_; }

private:
    void smooth_one(size_t i)
    {
        Packet& p = ahead_[i];
        if (step_ > 0) {
            if (std::fabs((double)p.time - expected_) < 30000) // 3 ms
                p.time = std::llround(expected_);
            expected_ = (double)p.time + step_;
            p.duration = std::llround(step_);
            order_[i] = p.time;
        }
    }
    void fill()
    {
        while (!end_ && !failed_ && ahead_.size() < kAhead) {
            DWORD flags = 0;
            LONGLONG time = 0;
            Packet p;
            const HRESULT hr = reader_->ReadSample(stream_, 0, nullptr, &flags, &time, p.sample.put());
            failed_ = FAILED(hr) || (flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_NATIVEMEDIATYPECHANGED | MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED));
            end_ = flags & MF_SOURCE_READERF_ENDOFSTREAM;
            if (!p.sample)
                continue;
            p.time = time;
            LONGLONG d = 0;
            p.sample->GetSampleDuration(&d);
            p.duration = d;
            ahead_.push_back(p);
            order_.insert(std::upper_bound(order_.begin(), order_.end(), p.time), p.time);
            if (step_ > 0)
                smooth_one(ahead_.size() - 1);
        }
    }

    Com<IMFSourceReader> reader_;
    DWORD stream_ = 0;
    std::deque<Packet> ahead_;
    std::deque<int64_t> order_; // the times of ahead_ from first to last
    int64_t delay_ = 0, last_ = -1;
    double step_ = 0, expected_ = 0;
    bool end_ = false, failed_ = false;
};

static HRESULT write_packet(MediaWriter& w, DWORD stream, const Packet& p, bool ordered)
{
    p.sample->SetSampleTime(p.time);
    p.sample->SetSampleDuration(p.duration);
    if (ordered)
        p.sample->SetUINT64(MFSampleExtension_DecodeTimestamp, (UINT64)p.decode);
    return w.write(stream, p.sample.get());
}

// Edit lists in a file that Media Foundation wrote. Its index is at the end.
static bool patch_edits(const std::wstring& path, const Mp4Edits& edits)
{
    std::string moov;
    uint64_t at = 0, bytes = 0;
    {
        InputFile in;
        if (!in.open(path, nullptr) || !find_moov([&](uint64_t p, void* to, size_t n) { return in.read_at(p, to, n); }, in.size(), &at, &bytes) || at + bytes != in.size())
            return false;
        moov.resize((size_t)bytes);
        if (!in.read_at(at, &moov[0], moov.size()))
            return false;
    }
    if (!add_mp4_edits(&moov, edits))
        return false;
    const HANDLE h = CreateFileW(long_path(path).c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    LARGE_INTEGER to;
    to.QuadPart = (LONGLONG)at;
    DWORD done = 0;
    const bool ok = SetFilePointerEx(h, to, nullptr, FILE_BEGIN) && WriteFile(h, moov.data(), (DWORD)moov.size(), &done, nullptr) && done == moov.size();
    CloseHandle(h);
    return ok;
}

CopyStatus copy_media(const Job& job, Result* r)
{
    const Options& o = job.options;
    const bool only_sound = format_info(job.to).family == Family::Audio;
    if (o.start > 0 || o.end > 0)
        return CopyStatus::No;
    const bool sound_same = !o.audio_kbps && !o.sample_rate && !o.channels;
    if (only_sound ? !sound_same : job.to != Fmt::Mp4 || o.video_height || o.fps || o.quality < 90)
        return CopyStatus::No;

    const Mp4Edits original = edits_of(job);
    Mp4Edits edits;
    GUID sub{};
    PacketSource video, sound;
    if (!only_sound) {
        if (FAILED(video.open(job, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM)))
            return CopyStatus::No;
        video.type->GetGUID(MF_MT_SUBTYPE, &sub);
        if (sub != MFVideoFormat_H264 && sub != MFVideoFormat_H264_ES)
            return CopyStatus::No;
        edits.video = original.video - video.first * 1e-7; // the delay of B frames comes from the file
    }
    bool copy_sound = false;
    std::unique_ptr<AudioTrack> track;
    AudioPlan plan;
    if (only_sound || !o.mute) {
        if (sound_same && SUCCEEDED(sound.open(job, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM))) {
            sound.type->GetGUID(MF_MT_SUBTYPE, &sub);
            copy_sound = sub == MFAudioFormat_AAC ? job.to == Fmt::Mp4 || job.to == Fmt::M4a : sub == MFAudioFormat_MP3 ? job.to == Fmt::Mp3 : sub == MFAudioFormat_WMAudioV8 && job.to == Fmt::Wma;
            const double rate = get_u32(sound.type.get(), MF_MT_AUDIO_SAMPLES_PER_SECOND);
            if (copy_sound && sub == MFAudioFormat_AAC && rate > 0) {
                // 1024 samples in each packet, or 2048 in HE-AAC.
                double step = 0;
                for (const double n : {1024.0, 2048.0})
                    if (std::fabs(sound.span() - n / rate * kSecond) < n / rate * kSecond / 50)
                        step = n / rate * kSecond;
                sound.smooth(step);
            }
            edits.audio = original.audio - sound.first * 1e-7;
        }
        if (only_sound && !copy_sound)
            return CopyStatus::No;
        if (!copy_sound) {
            std::wstring why;
            bool missing = false;
            std::unique_ptr<AudioSource> source = open_audio(job, &why, &missing);
            if (!source && !missing)
                r->note(L"The video has no sound now. " + why);
            if (source) {
                if (!plan_audio(job.to, *source, o, &plan, r))
                    return CopyStatus::Done;
                if (plan.channels < source->channels && !o.channels)
                    r->note(L"The sound was mixed to two channels");
                track.reset(new AudioTrack(std::move(source), plan.rate, plan.channels, 0, 0));
            }
            edits.audio = 0;
        }
    }

    OutputFile out;
    if (!out.open(job, &r->error, false))
        return CopyStatus::Done;
    MediaWriter w;
    const GUID& container = job.to == Fmt::Mp3 ? MFTranscodeContainerType_MP3 : job.to == Fmt::Wma ? MFTranscodeContainerType_ASF : MFTranscodeContainerType_MPEG4;
    HRESULT hr = w.open(out.temp_path(), container, false);
    DWORD video_stream = 0, sound_stream = 0;
    const auto add = [&](PacketSource& s, DWORD* stream) {
        if (SUCCEEDED(hr))
            hr = w.get()->AddStream(s.type.get(), stream);
        if (SUCCEEDED(hr))
            hr = w.get()->SetInputMediaType(*stream, s.type.get(), nullptr);
    };
    if (!only_sound)
        add(video, &video_stream);
    if (copy_sound)
        add(sound, &sound_stream);
    else if (track && SUCCEEDED(hr))
        hr = w.add_audio(plan);
    if (SUCCEEDED(hr))
        hr = w.get()->BeginWriting();

    Packet v, s;
    std::vector<float> block;
    const double seconds = only_sound ? sound.seconds : video.seconds;
    bool more_video = !only_sound, more_sound = copy_sound || track, have_v = false, have_s = false;
    while (SUCCEEDED(hr) && (more_video || more_sound)) {
        if (job.cancelled()) {
            *r = stopped();
            return CopyStatus::Done;
        }
        if (more_video && !have_v) {
            const int got = video.next(&v);
            if (got < 0)
                return CopyStatus::No;
            have_v = got;
            more_video = got;
            if (!got)
                w.get()->NotifyEndOfSegment(video_stream);
        }
        if (copy_sound && more_sound && !have_s) {
            const int got = sound.next(&s);
            if (got < 0)
                return CopyStatus::No;
            have_s = got;
            more_sound = got;
            if (!got)
                w.get()->NotifyEndOfSegment(sound_stream);
        }
        const int64_t sound_time = copy_sound ? s.time : w.audio_time();
        if (have_v && (!more_sound || v.decode <= sound_time)) {
            hr = write_packet(w, video_stream, v, true);
            have_v = false;
            if (seconds > 0)
                job.report(std::min(1.0, v.decode * 1e-7 / seconds));
        } else if (have_s) {
            hr = write_packet(w, sound_stream, s, false);
            have_s = false;
            if (only_sound && seconds > 0)
                job.report(std::min(1.0, s.time * 1e-7 / seconds));
        } else if (track && more_sound) {
            more_sound = track->read(&block);
            if (more_sound)
                hr = w.write_audio(block);
            else
                hr = w.end_audio();
        }
    }
    if (SUCCEEDED(hr))
        hr = w.finish();
    if (job.cancelled()) {
        *r = stopped();
        return CopyStatus::Done;
    }
    // Anything strange: decoding and encoding again always works, or has a better error.
    if (FAILED(hr))
        return CopyStatus::No;
    if (container == MFTranscodeContainerType_MPEG4 && !patch_edits(out.temp_path(), edits))
        return CopyStatus::No;
    if (only_sound) {
        const Tags tags = read_tags(job);
        if (!tags.empty() && !write_tags(out.temp_path(), tags))
            r->note(L"The title, artist and cover of the original could not be kept");
    }
    out.commit(r);
    return CopyStatus::Done;
}
