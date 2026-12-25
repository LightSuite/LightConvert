#include <algorithm>
#include <cmath>
#include <cstring>

#include "media_mf.h"
#include "ogg.h"
#include "pcm.h"
#include "resample.h"

#define STB_VORBIS_HEADER_ONLY
#define STB_VORBIS_NO_STDIO
#define STB_VORBIS_NO_PUSHDATA_API
#define STB_VORBIS_NO_INTEGER_CONVERSION
#define STB_VORBIS_NO_COMMENTS
#include "stb_vorbis.c"

static const wchar_t kDamaged[] = L"The file is damaged or incomplete";

// ---- AIFF and WAV ----

class PcmSource : public AudioSource {
public:
    PcmStatus open(const std::wstring& path, bool aiff)
    {
        if (!file_.open(path, &error))
            return PcmStatus::Bad;
        const ReadAt read = [this](uint64_t at, void* to, size_t n) { return file_.read_at(at, to, n); };
        const PcmStatus s = aiff ? parse_aiff(read, file_.size(), &l_) : parse_wav(read, file_.size(), &l_);
        if (s != PcmStatus::Ok) {
            error = aiff && s == PcmStatus::Unsupported ? L"This AIFF file uses a compression that LightConvert cannot read" : kDamaged;
            return s;
        }
        rate = l_.rate;
        channels = l_.channels;
        mask = l_.mask;
        bits = l_.bits > 16 ? 24 : 16;
        seconds = (double)l_.frames / rate;
        read_chunk_tags(read, file_.size(), aiff, &tags);
        has_tags = true;
        return s;
    }
    void seek(int64_t frame) override { at_ = std::min((uint64_t)frame, l_.frames); }
    bool next(std::vector<float>* block, int64_t* at) override
    {
        const size_t n = (size_t)std::min<uint64_t>(16384, l_.frames - at_);
        if (!n)
            return false;
        raw_.resize(n * l_.frame_bytes());
        if (!file_.read_at(l_.data + at_ * l_.frame_bytes(), raw_.data(), raw_.size())) {
            error = last_error_text();
            return false;
        }
        block->resize(n * channels);
        pcm_to_float(l_, raw_.data(), block->size(), block->data());
        if (l_.kind == PcmLayout::Float && lost.notes.empty())
            for (const float v : *block)
                if (std::fabs(v) > 1.0001f) {
                    lost.note(L"The sound goes over the maximum in some places. The excess was cut");
                    break;
                }
        *at = (int64_t)at_;
        at_ += n;
        return true;
    }

private:
    InputFile file_;
    PcmLayout l_;
    uint64_t at_ = 0;
    std::vector<uint8_t> raw_;
};

// Vorbis and Opus put the speakers in another order than Windows.
static void windows_order(float* p, size_t frames, int channels)
{
    static const uint8_t orders[9][8] = {{}, {}, {}, {0, 2, 1}, {}, {0, 2, 1, 3, 4}, {0, 2, 1, 5, 3, 4}, {0, 2, 1, 6, 5, 3, 4}, {0, 2, 1, 7, 5, 6, 3, 4}};
    if (channels < 3 || channels > 8 || channels == 4)
        return;
    float t[8];
    for (; frames; frames--, p += channels) {
        memcpy(t, p, channels * sizeof(float));
        for (int c = 0; c < channels; c++)
            p[c] = t[orders[channels][c]];
    }
}

// ---- Vorbis ----

class VorbisSource : public AudioSource {
public:
    ~VorbisSource()
    {
        if (v_)
            stb_vorbis_close(v_);
    }
    bool open(Buffer file)
    {
        file_ = std::move(file);
        OggReader ogg(file_.data.get(), file_.size);
        OggPacket p;
        if (!ogg.next(&p) || p.data.size() < 7 || memcmp(p.data.data() + 1, "vorbis", 6)) {
            const char* text = (const char*)p.data.data();
            const std::string head(text ? text : "", std::min<size_t>(p.data.size(), 16));
            error = head.find("FLAC") != std::string::npos ? L"This Ogg file has FLAC sound, which LightConvert cannot read"
                    : head.find("theora") != std::string::npos || head.find("fishead") != std::string::npos ? L"This Ogg file is a video, which LightConvert cannot read"
                    : head.find("Speex") != std::string::npos ? L"This Ogg file has Speex sound, which LightConvert cannot read"
                                                              : kDamaged;
            return false;
        }
        has_tags = true;
        if (ogg.next(&p) && p.data.size() > 7)
            parse_vorbis_comment(p.data.data() + 7, p.data.size() - 7, &tags);
        // Everything it needs comes from one block: a damaged file cannot ask for more. The pages
        // of the block that are not used never exist.
        stb_vorbis_alloc block;
        arena_.reset(new char[kArena]);
        block.alloc_buffer = arena_.get();
        block.alloc_buffer_length_in_bytes = kArena;
        int e = 0;
        v_ = stb_vorbis_open_memory(file_.data.get(), (int)file_.size, &e, &block);
        if (!v_) {
            error = kDamaged;
            return false;
        }
        const stb_vorbis_info info = stb_vorbis_get_info(v_);
        rate = (int)info.sample_rate;
        channels = info.channels;
        if (channels == 7)
            mask = 0x70F; // one behind and two at the sides, not the usual ones of Windows
        if (rate < 1 || rate > 768000 || channels < 1) {
            error = kDamaged;
            return false;
        }
        const unsigned total = stb_vorbis_stream_length_in_samples(v_);
        seconds = total == ~0u ? 0 : (double)total / rate;
        if (ogg.chained())
            lost.note(L"The file has several recordings one after another. Only the first one was converted");
        return true;
    }
    void seek(int64_t frame) override
    {
        if (frame > 0 && frame < 0x7FFFFFFF && stb_vorbis_seek(v_, (unsigned)frame))
            at_ = frame;
        else
            stb_vorbis_seek_start(v_);
    }
    bool next(std::vector<float>* block, int64_t* at) override
    {
        const int most = 8192;
        block->resize((size_t)most * channels);
        const int n = stb_vorbis_get_samples_float_interleaved(v_, channels, block->data(), most * channels);
        if (n <= 0)
            return false;
        block->resize((size_t)n * channels);
        windows_order(block->data(), (size_t)n, channels);
        *at = at_;
        at_ += n;
        return true;
    }

private:
    static const int kArena = 48 << 20;
    Buffer file_;
    std::unique_ptr<char[]> arena_;
    stb_vorbis* v_ = nullptr;
    int64_t at_ = 0;
};

// ---- Opus: own Ogg reader, and the decoder of Windows ----

class OpusSource : public AudioSource {
    const MfSession session_;

public:
    bool open(Buffer file)
    {
        file_ = std::move(file);
        ogg_.reset(new OggReader(file_.data.get(), file_.size));
        OggPacket p;
        OpusHeader h;
        if (!ogg_->next(&p) || !parse_opus_header(p.data.data(), p.data.size(), &h)) {
            error = kDamaged;
            return false;
        }
        if (h.streams > 1) {
            error = L"This Opus file has more than two channels, which LightConvert cannot read";
            return false;
        }
        has_tags = true;
        if (ogg_->next(&p) && p.data.size() > 8 && !memcmp(p.data.data(), "OpusTags", 8))
            parse_vorbis_comment(p.data.data() + 8, p.data.size() - 8, &tags);
        rate = 48000;
        channels = h.channels;
        gain_ = std::pow(10.f, h.gain / 5120.f);
        skip_ = h.skip;
        // The first page says where the count starts: a piece of a longer stream does not start at 0.
        const OggReader here = *ogg_;
        int64_t samples = 0;
        while (ogg_->next(&p)) {
            samples += opus_packet_samples(p.data.data(), p.data.size());
            if (p.granule >= 0) {
                base_ = p.last ? 0 : std::max<int64_t>(0, p.granule - samples);
                break;
            }
        }
        *ogg_ = here;
        end_ = ogg_->last_granule() - base_ - skip_;
        seconds = end_ > 0 ? end_ / 48000.0 : 0;
        if (ogg_->chained())
            lost.note(L"The file has several recordings one after another. Only the first one was converted");

        IMFActivate** list = nullptr;
        UINT32 count = 0;
        const MFT_REGISTER_TYPE_INFO in = {MFMediaType_Audio, MFAudioFormat_Opus};
        mf()->enum_transforms(MFT_CATEGORY_AUDIO_DECODER, MFT_ENUM_FLAG_SYNCMFT, &in, nullptr, &list, &count);
        for (UINT32 i = 0; i < count; i++) {
            if (!mft_)
                list[i]->ActivateObject(__uuidof(IMFTransform), mft_.put_void());
            list[i]->Release();
        }
        CoTaskMemFree(list);
        if (!mft_ || !set_types()) {
            error = L"This Windows does not have the Opus decoder. It comes with Windows 10 version 1809 and later";
            return false;
        }
        return true;
    }
    void seek(int64_t frame) override
    {
        // The decoder needs 80 ms to settle.
        int64_t start = 0;
        if (ogg_->skip_to(base_ + skip_ + frame - 3840, &start))
            at_ = start - base_;
    }
    bool next(std::vector<float>* block, int64_t* at) override
    {
        OggPacket p;
        while (ogg_->next(&p)) {
            const int samples = opus_packet_samples(p.data.data(), p.data.size());
            if (!samples || !decode(p, block))
                continue;
            const int got = (int)(block->size() / channels);
            *at = at_ - skip_;
            at_ += samples;
            if (got != samples) // what the decoder hides counts as silence
                block->resize((size_t)samples * channels, 0.f);
            if (gain_ != 1)
                for (float& v : *block)
                    v *= gain_;
            if (end_ > 0 && at_ - skip_ > end_) {
                const int64_t keep = samples - (at_ - skip_ - end_);
                if (keep <= 0)
                    return false;
                block->resize((size_t)keep * channels);
            }
            return true;
        }
        return false;
    }

private:
    bool set_types()
    {
        const Com<IMFMediaType> in = new_type(MFMediaType_Audio, MFAudioFormat_Opus);
        in->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000);
        in->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, (UINT32)channels);
        if (FAILED(mft_->SetInputType(0, in.get(), 0)))
            return false;
        Com<IMFMediaType> out;
        for (DWORD i = 0; SUCCEEDED(mft_->GetOutputAvailableType(0, i, out.put())); i++) {
            GUID sub{};
            out->GetGUID(MF_MT_SUBTYPE, &sub);
            if (sub == MFAudioFormat_Float && get_u32(out.get(), MF_MT_AUDIO_NUM_CHANNELS) == (UINT32)channels)
                return SUCCEEDED(mft_->SetOutputType(0, out.get(), 0));
        }
        return false;
    }
    bool decode(const OggPacket& p, std::vector<float>* out)
    {
        out->clear();
        Com<IMFMediaBuffer> buffer;
        BYTE* data = nullptr;
        const Com<IMFSample> s = new_sample((DWORD)p.data.size(), &buffer, &data);
        if (!s)
            return false;
        memcpy(data, p.data.data(), p.data.size());
        buffer->Unlock();
        s->SetSampleTime(at_ * 625 / 3);
        if (FAILED(mft_->ProcessInput(0, s.get(), 0))) {
            lost.note(L"The file is damaged. Some parts of the sound are silent now");
            return true;
        }
        MFT_OUTPUT_STREAM_INFO info = {};
        mft_->GetOutputStreamInfo(0, &info);
        const DWORD bytes = std::max<DWORD>(info.cbSize, 5760 * 8);
        for (;;) {
            Com<IMFMediaBuffer> to;
            const Com<IMFSample> room = new_sample(bytes, &to, &data);
            if (!room)
                return false;
            to->Unlock();
            to->SetCurrentLength(0);
            MFT_OUTPUT_DATA_BUFFER o = {};
            o.pSample = room.get();
            DWORD status = 0, n = 0;
            const HRESULT hr = mft_->ProcessOutput(0, 1, &o, &status);
            if (o.pEvents)
                o.pEvents->Release();
            if (FAILED(hr))
                return true;
            if (SUCCEEDED(to->Lock(&data, nullptr, &n))) {
                const float* f = (const float*)data;
                out->insert(out->end(), f, f + n / sizeof(float));
                to->Unlock();
            }
        }
    }

    Buffer file_;
    std::unique_ptr<OggReader> ogg_;
    Com<IMFTransform> mft_;
    float gain_ = 1;
    int64_t skip_ = 0, base_ = 0, end_ = 0, at_ = 0; // samples since the start of the stream
};

// ---- Everything else ----

class MfSource : public AudioSource {
    const MfSession session_;

public:
    HRESULT open(const Job& job, bool* missing)
    {
        job_ = &job;
        format_ = job.from;
        HRESULT hr = reader_.open(job, false);
        if (FAILED(hr)) {
            error = media_error(hr);
            return hr;
        }
        if (FAILED(reader_->GetNativeMediaType(kStream, 0, native_.put()))) {
            *missing = true;
            error = L"The file has no sound";
            return MF_E_INVALIDSTREAMNUMBER;
        }
        native_->GetGUID(MF_MT_SUBTYPE, &sub_);
        hr = select();
        if (FAILED(hr)) {
            error = codec_error(format_, sub_, hr);
            return hr;
        }
        int others = 0;
        for (DWORD i = 0; i < 100; i++) {
            Com<IMFMediaType> t;
            GUID kind{};
            const HRESULT there = reader_->GetNativeMediaType(i, 0, t.put());
            if (there == MF_E_INVALIDSTREAMNUMBER)
                break;
            others += SUCCEEDED(there) && SUCCEEDED(t->GetMajorType(&kind)) && kind == MFMediaType_Audio;
        }
        if (others > 1)
            lost.note(L"The file has " + std::to_wstring(others) + L" sound tracks. Only the first one was kept");
        seconds = reader_.seconds();
        shift_ = std::llround(edits_of(job).audio * rate);
        InputFile in;
        if (format_ == Fmt::Mp3 && in.open(job.input, nullptr)) {
            const Mp3Gaps g = read_mp3_gaps([&](uint64_t p, void* to, size_t n) { return in.read_at(p, to, n); }, in.size());
            if (g.frame) {
                // Windows plays the table as a silent frame, and hides 528 of the 529 samples
                // that every decoder adds.
                shift_ = g.frame + g.before + 1;
                if (!g.joined)
                    last_ = g.samples;
                seconds = (double)g.samples / rate;
            }
        }
        guess = format_ == Fmt::Aac || (sub_ == MFAudioFormat_MP3 && last_ == INT64_MAX);
        // Some codecs of Windows say yes and then fail.
        DWORD flags = 0;
        for (int i = 0; i < 100 && !ahead_ && !(flags & MF_SOURCE_READERF_ENDOFSTREAM); i++)
            if (FAILED(hr = reader_.read(kStream, &flags, &ahead_time_, &ahead_))) {
                error = codec_error(format_, sub_, hr);
                return hr;
            }
        if (FAILED(hr = read_type())) { // Dolby only knows its channels now
            error = media_error(hr);
            return hr;
        }
        // Codecs without loss keep more than 16 bits when the original has them.
        const UINT32 deep = get_u32(native_.get(), MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
        if (sub_ == MFAudioFormat_FLAC || sub_ == MFAudioFormat_ALAC || sub_ == MFAudioFormat_PCM || sub_ == MFAudioFormat_WMAudio_Lossless)
            bits = deep > 16 ? 24 : 16;
        return S_OK;
    }
    void seek(int64_t frame) override
    {
        // These have no index: Windows guesses the place. Reading from the start is exact.
        if (sub_ == MFAudioFormat_MP3 || format_ == Fmt::Aac)
            return;
        const double to = (double)(frame + shift_) / rate - 0.3;
        if (to > 1 && reader_.seek(to)) {
            ahead_.reset();
            wanted_ = frame;
            sought_ = true;
        }
    }
    bool next(std::vector<float>* block, int64_t* at) override
    {
        for (;;) {
            if (at_ >= last_)
                return false;
            if (!silence_) {
                if (!pending_.empty()) {
                    if (at_ + (int64_t)(pending_.size() / channels) > last_)
                        pending_.resize((size_t)(last_ - at_) * channels);
                    block->swap(pending_);
                    pending_.clear();
                    *at = at_;
                    at_ += (int64_t)(block->size() / channels);
                    return true;
                }
            } else {
                const size_t n = (size_t)std::min<int64_t>(silence_, 16384);
                block->assign(n * channels, 0.f);
                silence_ -= (int64_t)n;
                *at = at_;
                at_ += (int64_t)n;
                return true;
            }
            DWORD flags = 0;
            LONGLONG time = 0;
            Com<IMFSample> s = std::move(ahead_);
            if (s)
                time = ahead_time_;
            const HRESULT hr = s ? S_OK : reader_.read(kStream, &flags, &time, &s);
            if (FAILED(hr) || (flags & MF_SOURCE_READERF_ERROR)) {
                // A cut file gives everything up to the damage.
                if (!at_)
                    error = codec_error(format_, sub_, FAILED(hr) ? hr : MF_E_INVALID_STREAM_DATA);
                else
                    lost.note(L"The file is damaged. The sound after the damage was lost");
                return false;
            }
            if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) {
                const int r = rate, c = channels;
                if (FAILED(read_type()) || r != rate || c != channels) {
                    rate = r;
                    channels = c;
                    lost.note(L"The sound changes its format in the middle of the file. The rest was lost");
                    return false;
                }
            }
            if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
                if (!guess && format_info(format_).family == Family::Audio && at_ < (seconds * 0.99 - 0.5) * rate)
                    lost.note(kCutNote);
                return false;
            }
            if (!s)
                continue;
            Com<IMFMediaBuffer> b;
            BYTE* data = nullptr;
            DWORD n = 0;
            if (FAILED(s->ConvertToContiguousBuffer(b.put())) || FAILED(b->Lock(&data, nullptr, &n)))
                continue;
            const size_t frames = n / layout_.frame_bytes();
            pending_.resize(frames * layout_.channels);
            pcm_to_float(layout_, data, pending_.size(), pending_.data());
            b->Unlock();
            if (channels < layout_.channels) {
                for (size_t i = 0; i < frames; i++)
                    for (int c = 0; c < channels; c++)
                        pending_[i * channels + c] = pending_[i * layout_.channels + c];
                pending_.resize(frames * channels);
            }
            const int64_t where = std::llround(time * 1e-7 * rate) - shift_;
            const bool first = first_;
            first_ = false;
            if (first && !sought_) {
                at_ = std::min<int64_t>(0, where);
                wait(where); // the sound starts later than the picture
            } else if (sought_) {
                sought_ = false;
                if (where > wanted_) { // it went too far
                    if (FAILED(reader_.open(*job_, false)) || FAILED(select()))
                        return false;
                    pending_.clear();
                    at_ = 0;
                    first_ = true;
                    continue;
                }
                at_ = where;
            } else if (where - at_ > rate / 20 && (seconds <= 0 || where < (seconds + 10) * rate)) {
                // A hole in the recording: without the silence the rest would play too soon.
                wait(where);
            }
        }
    }

private:
    // Silence until a moment. A small file that says that it has days of it does not get them.
    void wait(int64_t until)
    {
        silence_ = std::min(until - at_, quiet_ / channels);
        quiet_ -= silence_ * channels;
        if (silence_ < until - at_)
            lost.note(L"The file has hours without sound in the middle. They were made shorter");
    }

    static const DWORD kStream = (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM;

    HRESULT select()
    {
        reader_->SetStreamSelection(kStream, TRUE);
        const bool exact = sub_ == MFAudioFormat_FLAC || sub_ == MFAudioFormat_ALAC || sub_ == MFAudioFormat_PCM || sub_ == MFAudioFormat_WMAudio_Lossless;
        HRESULT hr = E_FAIL;
        for (int i = 0; i < 2 && FAILED(hr); i++)
            hr = reader_->SetCurrentMediaType(kStream, nullptr, new_type(MFMediaType_Audio, (i == 0) == exact ? MFAudioFormat_PCM : MFAudioFormat_Float).get());
        return FAILED(hr) ? hr : read_type();
    }
    HRESULT read_type()
    {
        Com<IMFMediaType> t;
        const HRESULT hr = reader_->GetCurrentMediaType(kStream, t.put());
        if (FAILED(hr))
            return hr;
        GUID sub{};
        t->GetGUID(MF_MT_SUBTYPE, &sub);
        layout_.bits = (int)get_u32(t.get(), MF_MT_AUDIO_BITS_PER_SAMPLE);
        layout_.kind = sub == MFAudioFormat_Float ? PcmLayout::Float : layout_.bits == 8 ? PcmLayout::Unsigned : PcmLayout::Int;
        layout_.channels = channels = (int)get_u32(t.get(), MF_MT_AUDIO_NUM_CHANNELS);
        // The Dolby decoder gives 6 channels always, and in a stereo file 4 are silent.
        if (channels > 2 && get_u32(native_.get(), MF_MT_AUDIO_NUM_CHANNELS) == 2)
            channels = 2;
        rate = (int)get_u32(t.get(), MF_MT_AUDIO_SAMPLES_PER_SECOND);
        mask = channels > 2 ? get_u32(t.get(), MF_MT_AUDIO_CHANNEL_MASK) : 0;
        return channels < 1 || channels > 32 || rate < 1 || !layout_.frame_bytes() ? MF_E_INVALIDMEDIATYPE : S_OK;
    }

    const Job* job_ = nullptr;
    Fmt format_ = Fmt::None;
    MediaReader reader_;
    Com<IMFMediaType> native_;
    GUID sub_{};
    PcmLayout layout_;
    std::vector<float> pending_;
    Com<IMFSample> ahead_; // read when opening
    LONGLONG ahead_time_ = 0;
    int64_t quiet_ = 512 << 20; // samples of silence that it can still add: 1 GB
    int64_t at_ = 0, silence_ = 0, wanted_ = 0, shift_ = 0, last_ = INT64_MAX;
    bool sought_ = false, first_ = true;
};

std::unique_ptr<AudioSource> open_audio(const Job& job, std::wstring* error, bool* missing)
{
    bool none = false;
    const auto done = [&](AudioSource* s, bool ok) {
        std::unique_ptr<AudioSource> p(s);
        if (!ok) {
            *error = p->error;
            p.reset();
        }
        if (missing)
            *missing = none;
        return p;
    };
    if (job.from == Fmt::Aiff || job.from == Fmt::Wav) {
        auto* s = new PcmSource;
        const PcmStatus status = s->open(job.input, job.from == Fmt::Aiff);
        if (status != PcmStatus::Unsupported || job.from == Fmt::Aiff)
            return done(s, status == PcmStatus::Ok);
        delete s; // compressed sound inside a WAV: Windows may have the codec
    }
    if (job.from == Fmt::Ogg || job.from == Fmt::Opus) {
        Buffer file;
        if (!read_file(job.input, &file, error, 1u << 30))
            return nullptr;
        if (job.from == Fmt::Ogg) {
            auto* s = new VorbisSource;
            return done(s, s->open(std::move(file)));
        }
        if (!mf()) {
            *error = need_text(Need::MediaFoundation);
            return nullptr;
        }
        auto* s = new OpusSource;
        return done(s, s->open(std::move(file)));
    }
    if (!mf()) {
        *error = need_text(Need::MediaFoundation);
        return nullptr;
    }
    auto* s = new MfSource;
    const HRESULT hr = s->open(job, &none);
    return done(s, SUCCEEDED(hr));
}

// ---- Track ----

AudioTrack::AudioTrack(const Job& job, std::unique_ptr<AudioSource> source, int rate, int channels)
    : job_(job), source_(std::move(source)), rate_(rate), channels_(channels)
{
    const double end = job.options.end;
    first_ = std::llround(job.options.start * source_->rate);
    last_ = end > 0 ? std::llround(end * source_->rate) : INT64_MAX / 2;
    if (first_ > 0)
        source_->seek(first_);
    if (rate != source_->rate)
        resampler_.reset(new Resampler(source_->rate, rate, channels));
}

AudioTrack::~AudioTrack() = default;

bool AudioTrack::read(std::vector<float>* block)
{
    block->clear();
    while (!done_) {
        if (job_.cancelled())
            return false;
        int64_t at = 0;
        const bool more = source_->next(&raw_, &at) && at < last_;
        const int from = source_->channels;
        if (more) {
            const int64_t n = (int64_t)(raw_.size() / from);
            const int64_t a = std::max<int64_t>(0, first_ - at), b = std::min(n, last_ - at);
            if (a >= b)
                continue;
            mixed_.clear();
            std::vector<float>* to = resampler_ ? &mixed_ : block;
            mix_channels(raw_.data() + a * from, (size_t)(b - a), from, source_->mask, channels_, to);
            if (resampler_)
                resampler_->push(mixed_.data(), (size_t)(b - a), block);
        } else {
            done_ = true;
            if (resampler_)
                resampler_->finish(block);
        }
        // Small blocks are slower, and with them the MP3 encoder of Windows loses the last 50 ms.
        if (block->size() >= (size_t)4096 * channels_)
            return true;
    }
    return !block->empty();
}

// ---- Choosing the output ----

bool plan_audio(Fmt to, const AudioSource& in, const Options& o, AudioPlan* p, Result* r)
{
    const int rate = o.sample_rate ? o.sample_rate : in.rate;
    int channels = o.channels ? o.channels : in.channels;
    if (channels > 2 && in.channels != channels)
        channels = 2;
    const int kbps = o.audio_kbps ? o.audio_kbps : 192;
    const int bits = (to == Fmt::Wav || to == Fmt::Flac) ? in.bits : 16;
    const std::wstring name = format_info(to).name;
    // A few bytes at 1 Hz would become gigabytes.
    const auto fits = [&] {
        if (p->rate / in.rate <= 64)
            return true;
        r->error = L"This sound has a rate of only " + std::to_wstring(in.rate) + L" Hz. It can only be converted to WAV, without changing the rate";
        return false;
    };
    if (to == Fmt::Wav) {
        p->rate = rate;
        p->channels = channels;
        p->bits = bits;
        return fits();
    }
    const bool mp4 = to == Fmt::M4a || to == Fmt::Mp4;
    const GUID& subtype = mp4 ? MFAudioFormat_AAC : to == Fmt::Mp3 ? MFAudioFormat_MP3 : to == Fmt::Flac ? MFAudioFormat_FLAC : MFAudioFormat_WMAudioV8;
    Com<IMFCollection> types;
    DWORD count = 0;
    if (SUCCEEDED(mf()->audio_types(subtype, MFT_ENUM_FLAG_ALL, nullptr, types.put())))
        types->GetElementCount(&count);
    double best = 1e30;
    for (DWORD i = 0; i < count; i++) {
        Com<IUnknown> u;
        if (FAILED(types->GetElement(i, u.put())))
            continue;
        const Com<IMFMediaType> t = u.as<IMFMediaType>();
        if (!t || get_u32(t.get(), MF_MT_AAC_PAYLOAD_TYPE) != 0)
            continue;
        const int tr = (int)get_u32(t.get(), MF_MT_AUDIO_SAMPLES_PER_SECOND), tc = (int)get_u32(t.get(), MF_MT_AUDIO_NUM_CHANNELS);
        const int tb = (int)get_u32(t.get(), MF_MT_AUDIO_BITS_PER_SAMPLE, 16), tk = (int)(get_u32(t.get(), MF_MT_AUDIO_AVG_BYTES_PER_SECOND) * 8 + 500) / 1000;
        if (!tr || !tc || (tb != 16 && tb != 24) || (tc > 2 && tc != channels))
            continue;
        // Channels weigh more than the rate, then the depth, then the bitrate.
        double cost = tc == channels ? 0 : tc > channels ? 1e6 : 2e6 + 1e6 * (channels - tc);
        cost += tr == rate ? 0 : tr > rate ? 1e4 + (double)tr / rate * 1e3 : 1e5 + (double)rate / tr * 1e4;
        cost += tb == bits ? 0 : 5e3;
        if (to != Fmt::Flac)
            cost += std::abs(tk - kbps) + (tk < kbps ? 0.1 : 0);
        if (cost < best) {
            best = cost;
            p->type = t;
            p->rate = tr;
            p->channels = tc;
            p->bits = tb;
            p->kbps = tk;
        }
    }
    if (!p->type) {
        r->error = need_text(Need::MediaFoundation);
        return false;
    }
    if (p->channels < channels)
        r->note(name + L" was made with " + (p->channels == 1 ? L"one channel" : L"two channels") + L": the encoder of Windows does not support " + std::to_wstring(channels));
    if (o.sample_rate && p->rate != o.sample_rate)
        r->note(L"The encoder of Windows does not support " + std::to_wstring(o.sample_rate) + L" Hz. It was made with " + std::to_wstring(p->rate) + L" Hz");
    if (o.audio_kbps && to != Fmt::Flac && std::abs(p->kbps - kbps) > 1)
        r->note(L"The encoder of Windows does not support " + std::to_wstring(kbps) + L" kbps with this sound. It was made with " + std::to_wstring(p->kbps) + L" kbps");
    return fits();
}

// ---- WAV ----

static const uint64_t kWavLimit = 0xFFFFFFFFull - 65536; // with the titles

static std::string wav_header(const AudioPlan& p, uint32_t mask, uint64_t bytes, uint64_t after, bool long_file)
{
    std::string h;
    const auto put = [&](uint64_t v, int n) { for (; n--; v >>= 8) h += (char)v; };
    const bool wide = p.channels > 2 || p.bits > 16;
    const uint32_t align = (uint32_t)(p.channels * p.bits / 8), format = wide ? 40 : 16;
    const uint64_t riff = 4 + 8 + format + 8 + bytes + (bytes & 1) + after + (long_file ? 36 : 0);
    h += long_file ? "RF64" : "RIFF";
    put(long_file ? 0xFFFFFFFF : riff, 4);
    h += "WAVE";
    if (long_file) {
        h += "ds64";
        put(28, 4);
        put(riff, 8);
        put(bytes, 8);
        put(bytes / align, 8);
        put(0, 4);
    }
    h += "fmt ";
    put(format, 4);
    put(wide ? 0xFFFE : 1, 2);
    put((uint64_t)p.channels, 2);
    put((uint64_t)p.rate, 4);
    put((uint64_t)p.rate * align, 4);
    put(align, 2);
    put((uint64_t)p.bits, 2);
    if (wide) {
        put(22, 2);
        put((uint64_t)p.bits, 2);
        put(mask ? mask : speaker_mask(p.channels), 4);
        put(1, 2);
        h.append("\x00\x00\x00\x00\x10\x00\x80\x00\x00\xAA\x00\x38\x9B\x71", 14);
    }
    h += "data";
    put(long_file ? 0xFFFFFFFF : bytes, 4);
    return h;
}

static void write_wav(const Job& job, AudioTrack& track, const AudioPlan& p, double seconds, const Tags& tags, Result* r)
{
    OutputFile out;
    if (!out.open(job, &r->error))
        return;
    const uint32_t mask = p.channels == track.source().channels ? track.source().mask : 0;
    const int align = p.channels * p.bits / 8;
    // The header needs its final size before the data. RF64 only when it does not fit in 4 GB.
    const double guess = (seconds + 1) * p.rate * align;
    const bool long_file = guess > (double)kWavLimit;
    uint64_t bytes = 0;
    std::string h = wav_header(p, mask, 0, 0, long_file);
    out.write(h.data(), h.size());
    std::vector<float> block;
    std::vector<uint8_t> raw;
    while (track.read(&block)) {
        raw.resize(block.size() * p.bits / 8);
        float_to_pcm(block.data(), block.size(), p.bits, raw.data());
        if (!long_file && bytes + raw.size() > kWavLimit) {
            r->error = L"The file says that it is shorter than it is, and the result does not fit in a WAV file";
            return;
        }
        if (!out.write(raw.data(), raw.size()))
            break; // commit() says why
        bytes += raw.size();
        if (seconds > 0)
            job.report(std::min(1.0, (double)bytes / align / p.rate / seconds));
    }
    if (job.cancelled() || !(r->error = track.error()).empty())
        return;
    if (!bytes) {
        r->error = L"There is no sound in that part of the file";
        return;
    }
    if (bytes & 1)
        out.write("", 1);
    const std::string info = wav_info(tags);
    out.write(info.data(), info.size());
    if (!tags.cover.empty())
        r->note(L"WAV files do not have a place for the cover");
    h = wav_header(p, mask, bytes, info.size(), long_file);
    out.write_at(0, h.data(), h.size());
    out.commit(r);
}

// ---- Engine ----

Result convert_audio(const Job& job)
{
    Result r;
    const Options& o = job.options;
    std::unique_ptr<AudioSource> source = open_audio(job, &r.error, nullptr);
    if (!source)
        return r;
    if (o.start > 0 && source->seconds > 0 && !source->guess && o.start >= source->seconds)
        return fail(L"The file is shorter than the start that was chosen");
    AudioPlan p;
    if (job.to != Fmt::Wav && !mf())
        return fail(need_text(Need::MediaFoundation));
    if (!plan_audio(job.to, *source, o, &p, &r))
        return r;
    if (p.channels < source->channels && o.channels == 0 && r.notes.empty())
        r.note(L"The sound was mixed to two channels");
    double seconds = source->seconds > 0 ? source->seconds : 0;
    if (o.end > 0 && (seconds <= 0 || o.end < seconds))
        seconds = o.end;
    seconds = std::max(0.0, seconds - o.start);
    Tags tags = source->tags;
    if (!source->has_tags)
        tags = read_tags(job, &r);
    AudioTrack track(job, std::move(source), p.rate, p.channels);

    if (job.to == Fmt::Wav) {
        write_wav(job, track, p, seconds, tags, &r);
    } else {
        OutputFile out;
        if (!out.open(job, &r.error, false))
            return r;
        MediaWriter w(job);
        const GUID& container = job.to == Fmt::Mp3 ? MFTranscodeContainerType_MP3 : job.to == Fmt::M4a ? MFTranscodeContainerType_MPEG4 : job.to == Fmt::Flac ? MFTranscodeContainerType_FLAC : MFTranscodeContainerType_ASF;
        HRESULT hr = w.open(out.temp_path(), container, true);
        if (SUCCEEDED(hr))
            hr = w.add_audio(p);
        if (SUCCEEDED(hr))
            hr = w.get()->BeginWriting();
        std::vector<float> block;
        while (SUCCEEDED(hr) && track.read(&block)) {
            hr = w.write_audio(block);
            if (seconds > 0)
                job.report(std::min(1.0, w.audio_time() * 1e-7 / seconds));
        }
        if (job.cancelled())
            return stopped();
        if (SUCCEEDED(hr))
            hr = w.end_audio();
        if (SUCCEEDED(hr) && !(r.error = track.error()).empty())
            return r;
        if (SUCCEEDED(hr) && !w.audio_time())
            return fail(L"There is no sound in that part of the file");
        if (SUCCEEDED(hr))
            hr = w.finish();
        if (FAILED(hr)) {
            r.error = writer_error(hr);
            return r;
        }
        if (!tags.empty() && !write_tags(out.temp_path(), job.to, tags))
            r.note(L"The title, artist and cover of the original could not be kept");
        if (job.cancelled())
            return stopped();
        out.commit(&r);
    }
    for (const std::wstring& n : track.source().lost.notes)
        r.note(n);
    return r;
}
