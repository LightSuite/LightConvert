#include "media_mf.h"

#include <algorithm>
#include <cstring>
#include <cmath>

#include "pcm.h"
#include "resample.h"

const MfApi* mf()
{
    static const MfApi* api = []() -> const MfApi* {
        static MfApi a;
        const auto get = [](const wchar_t* dll, const char* name, auto& to) {
            to = system_function_as<std::decay_t<decltype(to)>>(dll, name);
            return to != nullptr;
        };
        const wchar_t *plat = L"mfplat.dll", *rw = L"mfreadwrite.dll";
        const bool all = get(plat, "MFStartup", a.startup) && get(plat, "MFShutdown", a.shutdown) && get(plat, "MFCreateMediaType", a.create_type) &&
                         get(plat, "MFCreateAttributes", a.create_attributes) && get(plat, "MFCreateMemoryBuffer", a.create_buffer) &&
                         get(plat, "MFCreateSample", a.create_sample) && get(plat, "MFCreateFile", a.create_file) && get(plat, "MFTEnumEx", a.enum_transforms) &&
                         get(L"mf.dll", "MFTranscodeGetAudioOutputAvailableTypes", a.audio_types) && get(rw, "MFCreateSourceReaderFromByteStream", a.create_reader) &&
                         get(rw, "MFCreateSinkWriterFromURL", a.create_writer);
        return all ? &a : nullptr;
    }();
    return api;
}

std::wstring media_error(HRESULT hr)
{
    switch (hr) {
    case E_BOUNDS: return L"The video is too big. LightConvert opens up to 8192 x 8192"; // see kMostVideoPixels
    case MF_E_UNSUPPORTED_BYTESTREAM_TYPE:
    case MF_E_SOURCERESOLVER_MUTUALLY_EXCLUSIVE_FLAGS: return L"This Windows cannot open this kind of file, or it is damaged";
    case MF_E_INVALID_FILE_FORMAT:
    case MF_E_INVALID_STREAM_DATA:
    case MF_E_BAD_STARTUP_VERSION:
    case MF_E_ASF_PARSINGINCOMPLETE:
    case MF_E_ASF_MISSINGDATA:
    case MF_E_ASF_INVALIDDATA:
    case MF_E_MP3_NOTFOUND:
    case MF_E_MP3_OUTOFDATA:
    case MF_E_MP3_NOTMP3: return L"The file is damaged or incomplete";
    case kNoAnswer: return L"Windows did not answer when reading the file. It may be damaged, or its disk is not working";
    case MF_E_DRM_UNSUPPORTED: return L"The file is protected against copying";
    case MF_E_INVALIDMEDIATYPE:
    case MF_E_TOPO_CODEC_NOT_FOUND: return L"This Windows does not have the codec that the file needs";
    default: {
        // The codes of Media Foundation say nothing to anybody.
        char code[16];
        snprintf(code, sizeof(code), " (0x%08lX)", (unsigned long)hr);
        return HRESULT_FACILITY(hr) == 13 || hr == E_FAIL ? std::wstring(L"The file is damaged or has something that Windows does not support") + widen(code) : error_text(hr);
    }
    }
}

std::wstring writer_error(HRESULT hr)
{
    if (hr == MF_E_INVALIDMEDIATYPE || hr == MF_E_TOPO_CODEC_NOT_FOUND)
        return L"The encoder of Windows does not accept this size or these options. Try with others";
    return media_error(hr);
}

std::wstring codec_error(Fmt from, const GUID& subtype, HRESULT hr)
{
    // E_FAIL is what the decoder says of a variant that it does not know, like H.264 of 10 bits.
    if (hr != MF_E_TOPO_CODEC_NOT_FOUND && hr != MF_E_INVALIDMEDIATYPE && hr != MF_E_UNSUPPORTED_BYTESTREAM_TYPE && hr != E_FAIL)
        return media_error(hr);
    if (subtype == MFVideoFormat_HEVC || subtype == MFVideoFormat_HEVC_ES || subtype.Data1 == 0x31637668 || subtype.Data1 == 0x31766568)
        return L"Needs a graphics card that decodes this kind of HEVC video, or HEVC Video Extensions from Microsoft Store";
    if (subtype == MFVideoFormat_AV1)
        return L"Needs AV1 Video Extension from Microsoft Store";
    if (subtype == MFVideoFormat_H264 || subtype == MFVideoFormat_H264_ES)
        return L"The decoder of Windows does not support this kind of H264 video. It only knows the usual ones, of 8 bits";
    // Most subtypes are a code of four letters and a fixed tail.
    std::wstring name;
    for (int i = 0; i < 4; i++) {
        const wchar_t c = (wchar_t)(subtype.Data1 >> (8 * (from == Fmt::Mov || from == Fmt::Mp4 ? 3 - i : i)) & 255);
        if (c > 32 && c < 127)
            name += c;
    }
    return L"This Windows does not have the codec that the file needs" + (name.size() == 4 ? L" (" + name + L")" : L"");
}

Com<IMFMediaType> new_type(const GUID& major, const GUID& subtype)
{
    Com<IMFMediaType> t;
    if (SUCCEEDED(mf()->create_type(t.put()))) {
        t->SetGUID(MF_MT_MAJOR_TYPE, major);
        t->SetGUID(MF_MT_SUBTYPE, subtype);
    }
    return t;
}

// ---- Reading ----

// Windows keeps it as long as it wants, also after the reader is gone.
class ReadAnswer final : public IMFSourceReaderCallback {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override
    {
        const bool known = id == IID_IUnknown || id == __uuidof(IMFSourceReaderCallback);
        *out = known ? this : nullptr;
        if (known)
            AddRef();
        return known ? S_OK : E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG n = --refs_;
        if (!n)
            delete this;
        return n;
    }
    HRESULT STDMETHODCALLTYPE OnReadSample(HRESULT status, DWORD, DWORD f, LONGLONG t, IMFSample* s) override
    {
        hr = status;
        flags = f;
        time = t;
        sample = Com<IMFSample>::share(s);
        SetEvent(ready);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnFlush(DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnEvent(DWORD, IMFMediaEvent*) override { return S_OK; }

    const HANDLE ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HRESULT hr = S_OK;
    DWORD flags = 0;
    LONGLONG time = 0;
    Com<IMFSample> sample;

private:
    ~ReadAnswer() { CloseHandle(ready); }
    std::atomic<ULONG> refs_{0};
};

MediaReader::MediaReader() = default;
MediaReader::~MediaReader() = default;

HRESULT MediaReader::open(const Job& job, bool video)
{
    job_ = &job;
    start_ = job.from == Fmt::Mkv ? std::llround(facts_of(job).start * 1e7) : 0;
    lost_ = false;
    reader_.reset();
    // The extension of its real format is what Windows sees, whatever its name says.
    HRESULT hr = mf()->create_file(MF_ACCESSMODE_READ, MF_OPENMODE_FAIL_IF_NOT_EXIST, MF_FILEFLAGS_NONE, long_path(job.input).c_str(), file_.put());
    if (FAILED(hr))
        return hr;
    if (const auto a = file_.as<IMFAttributes>())
        a->SetString(MF_BYTESTREAM_ORIGIN_NAME, (std::wstring(L"file.") + format_info(job.from).ext).c_str());
    answer_ = Com<ReadAnswer>::share(new ReadAnswer);
    Com<IMFAttributes> attr;
    mf()->create_attributes(attr.put(), 2);
    attr->SetUnknown(MF_SOURCE_READER_ASYNC_CALLBACK, answer_.get());
    if (video)
        attr->SetUINT32(MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE);
    hr = mf()->create_reader(file_.get(), attr.get(), reader_.put());
    if (SUCCEEDED(hr))
        reader_->SetStreamSelection((DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
    return hr;
}

HRESULT MediaReader::read(DWORD stream, DWORD* flags, LONGLONG* time, Com<IMFSample>* s)
{
    if (lost_ || job_->cancelled())
        return job_->cancelled() ? E_ABORT : kNoAnswer;
    HRESULT hr = reader_->ReadSample(stream, 0, nullptr, nullptr, nullptr, nullptr);
    if (FAILED(hr))
        return hr;
    // Without an answer for 15 seconds in which nothing of the file was read either, there will
    // never be one. The slices count, not the clock: the computer may sleep in the middle.
    const int slice = 50, second = 16; // each slice ends up near 62 ms
    QWORD at = 0;
    for (int quiet = 1; WaitForSingleObject(answer_->ready, slice) == WAIT_TIMEOUT; quiet++) {
        QWORD now = at;
        if (quiet % second == 0 && SUCCEEDED(file_->GetCurrentPosition(&now)) && now != at) {
            at = now;
            quiet = 0;
        }
        lost_ = job_->cancelled() || quiet >= 15 * second;
        if (lost_)
            return job_->cancelled() ? E_ABORT : kNoAnswer;
    }
    *flags = answer_->flags;
    *time = answer_->time - start_;
    *s = std::move(answer_->sample);
    return answer_->hr;
}

double MediaReader::seconds() const
{
    PROPVARIANT v;
    PropVariantInit(&v);
    reader_->GetPresentationAttribute((DWORD)MF_SOURCE_READER_MEDIASOURCE, MF_PD_DURATION, &v);
    const int64_t all = v.vt == VT_UI8 ? (int64_t)v.uhVal.QuadPart : 0;
    PropVariantClear(&v);
    return (double)(all > start_ ? all - start_ : all) / 1e7; // some count from 0 and others not
}

bool MediaReader::seek(double seconds)
{
    PROPVARIANT v;
    PropVariantInit(&v);
    v.vt = VT_I8;
    v.hVal.QuadPart = std::llround(seconds * 1e7) + start_;
    return SUCCEEDED(reader_->SetCurrentPosition(GUID{}, v));
}

MediaFacts facts_of(const Job& job)
{
    InputFile in;
    if (!in.open(job.input, nullptr))
        return {};
    return read_media_facts([&](uint64_t at, void* to, size_t n) { return in.read_at(at, to, n); }, in.size());
}

Mp4Edits edits_of(const Job& job)
{
    InputFile in;
    if ((job.from != Fmt::Mp4 && job.from != Fmt::Mov && job.from != Fmt::ThreeGp && job.from != Fmt::M4a) || !in.open(job.input, nullptr))
        return {};
    return read_mp4_edits([&](uint64_t at, void* to, size_t n) { return in.read_at(at, to, n); }, in.size());
}

Com<IMFSample> new_sample(DWORD bytes, Com<IMFMediaBuffer>* buffer, BYTE** data)
{
    Com<IMFSample> s;
    if (FAILED(mf()->create_buffer(bytes, buffer->put())) || FAILED(mf()->create_sample(s.put())) || FAILED((*buffer)->Lock(data, nullptr, nullptr)))
        return {};
    (*buffer)->SetCurrentLength(bytes);
    s->AddBuffer(buffer->get());
    return s;
}

// ---- Writing ----

MediaWriter::~MediaWriter()
{
    // Leaving the FLAC encoder of Windows with work inside can block it for ever.
    if (writer_ && flac_ && audio_frames_)
        writer_->Finalize();
    // The file must be closed before its owner deletes it.
    writer_.reset();
    if (file_)
        file_->Close();
}

HRESULT MediaWriter::open(const std::wstring& path, REFGUID container, bool only_sound, bool hardware)
{
    path_ = path;
    only_sound_ = only_sound;
    Com<IMFAttributes> attr;
    mf()->create_attributes(attr.put(), 2);
    attr->SetGUID(MF_TRANSCODE_CONTAINERTYPE, container);
    // This only helps to keep sound and pictures together. Alone, 10 minutes of sound took 12
    // seconds instead of 1, waiting. send_audio() has its own limit.
    if (only_sound)
        attr->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE);
    if (hardware)
        attr->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
    const HRESULT hr = mf()->create_file(MF_ACCESSMODE_READWRITE, MF_OPENMODE_DELETE_IF_EXIST, MF_FILEFLAGS_NONE, long_path(path).c_str(), file_.put());
    if (FAILED(hr))
        return hr;
    // With many at the same time Windows refuses some FLAC files.
    static SRWLOCK one = SRWLOCK_INIT;
    AcquireSRWLockExclusive(&one);
    const HRESULT made = mf()->create_writer(nullptr, file_.get(), attr.get(), writer_.put());
    ReleaseSRWLockExclusive(&one);
    return made;
}

HRESULT MediaWriter::count(uint64_t size)
{
    if (size > counted_) {
        const uint64_t more = size - counted_;
        counted_ = size;
        if (!reserve_output(job_, more))
            return E_ABORT; // convert() has the words for it
    }
    return S_OK;
}

HRESULT MediaWriter::write(DWORD stream, IMFSample* s)
{
    const ULONGLONG now = GetTickCount64();
    QWORD size = 0;
    if (now - asked_ >= 50) {
        asked_ = now;
        if (SUCCEEDED(file_->GetLength(&size)) && FAILED(count(size)))
            return E_ABORT;
    }
    return writer_->WriteSample(stream, s);
}

HRESULT MediaWriter::add_audio(const AudioPlan& p)
{
    HRESULT hr = writer_->AddStream(p.type.get(), &audio_);
    if (FAILED(hr))
        return hr;
    const Com<IMFMediaType> in = new_type(MFMediaType_Audio, MFAudioFormat_PCM);
    const UINT32 align = (UINT32)(p.channels * p.bits / 8);
    in->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, (UINT32)p.bits);
    in->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, (UINT32)p.rate);
    in->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, (UINT32)p.channels);
    in->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, align);
    in->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, align * (UINT32)p.rate);
    if (p.channels > 2)
        in->SetUINT32(MF_MT_AUDIO_CHANNEL_MASK, get_u32(p.type.get(), MF_MT_AUDIO_CHANNEL_MASK, speaker_mask(p.channels)));
    audio_rate_ = p.rate;
    audio_channels_ = p.channels;
    audio_bits_ = p.bits;
    GUID sub{};
    p.type->GetGUID(MF_MT_SUBTYPE, &sub);
    flac_ = sub == MFAudioFormat_FLAC;
    if (sub == MFAudioFormat_MP3) {
        unit_ = p.rate < 32000 ? 576 : 1152;
        spare_ = unit_ * 8; // it keeps from 0 to 3 frames, it depends on the bitrate
    } else if (sub == MFAudioFormat_WMAudioV8) {
        unit_ = p.rate <= 16000 ? 512 : p.rate <= 22050 ? 1024 : 2048;
        spare_ = unit_ / 2;
    }
    return writer_->SetInputMediaType(audio_, in.get(), nullptr);
}

HRESULT MediaWriter::write_audio(const std::vector<float>& block)
{
    if (unit_ == 1)
        return send_audio(block);
    waiting_.insert(waiting_.end(), block.begin(), block.end());
    const size_t whole = waiting_.size() / (unit_ * audio_channels_) * (unit_ * audio_channels_);
    std::vector<float> rest(waiting_.begin() + (ptrdiff_t)whole, waiting_.end());
    waiting_.resize(whole);
    const HRESULT hr = send_audio(waiting_);
    waiting_.swap(rest);
    return hr;
}

HRESULT MediaWriter::end_audio()
{
    HRESULT hr = S_OK;
    if (unit_ > 1 && (audio_frames_ || !waiting_.empty())) {
        if (spare_ == unit_ * 8)
            mp3_samples_ = audio_frames_ + (int64_t)(waiting_.size() / audio_channels_);
        waiting_.resize((waiting_.size() / audio_channels_ + spare_ + unit_ - 1) / unit_ * unit_ * audio_channels_);
        hr = send_audio(waiting_);
    }
    writer_->NotifyEndOfSegment(audio_);
    return hr;
}

HRESULT MediaWriter::send_audio(const std::vector<float>& block)
{
    const size_t total = block.size() / audio_channels_;
    for (size_t at = 0; at < total;) {
        const size_t n = std::min<size_t>(total - at, unit_ > 1 ? unit_ : 16384), samples = n * audio_channels_;
        Com<IMFMediaBuffer> buffer;
        BYTE* data = nullptr;
        const Com<IMFSample> s = new_sample((DWORD)(samples * audio_bits_ / 8), &buffer, &data);
        if (!s)
            return E_OUTOFMEMORY;
        float_to_pcm(block.data() + at * audio_channels_, samples, audio_bits_, data);
        buffer->Unlock();
        const int64_t t = audio_time();
        audio_frames_ += (int64_t)n;
        s->SetSampleTime(t);
        s->SetSampleDuration(audio_time() - t);
        const HRESULT hr = write(audio_, s.get());
        if (FAILED(hr))
            return hr;
        MF_SINK_WRITER_STATISTICS now = {};
        now.cb = sizeof(now);
        for (int i = 0; only_sound_ && i < 100 && SUCCEEDED(writer_->GetStatistics(audio_, &now)) && now.dwByteCountQueued > 16u << 20; i++)
            Sleep(1); // the encoder is behind
        at += n;
    }
    return S_OK;
}

// Cuts an MP3 after the frame that has its last sample.
static void cut_mp3(const std::wstring& path, int64_t samples, int64_t unit)
{
    int64_t frames = (samples + 1201 + unit - 1) / unit;
    static const uint16_t kbps[2][16] = {{0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0}, {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0}};
    static const int rates[4] = {44100, 48000, 32000, 0};
    // The sink writes the exact length for the players, and counts what is cut here.
    static const char kGaps[] = "iTunSMPB\0 00000000 000002a0 ";
    char text[64];
    const int size = snprintf(text, sizeof(text), "%08X %016llX 00000000 00000000", (unsigned)(frames * unit - 672 - samples), (unsigned long long)samples);
    uint64_t at = 0, gaps = 0;
    {
        InputFile in;
        std::vector<uint8_t> b(1 << 20);
        if (!in.open(path, nullptr) || !in.read_at(0, b.data(), 1024))
            return;
        const auto end = b.begin() + 1024, found = std::search(b.begin(), end, kGaps, kGaps + sizeof(kGaps) - 1);
        if (found != end)
            gaps = (uint64_t)(found - b.begin()) + sizeof(kGaps) - 1;
        if (!memcmp(b.data(), "ID3", 3))
            at = 10 + ((uint64_t)b[6] << 21 | b[7] << 14 | b[8] << 7 | b[9]);

        for (uint64_t from = 0, have = 0; frames > 0; frames--) {
            if (at + 4 > from + have) {
                from = at;
                have = std::min<uint64_t>(b.size(), in.size() - at);
                if (have < 4 || !in.read_at(from, b.data(), (size_t)have))
                    return;
            }
            const uint8_t* h = &b[(size_t)(at - from)];
            const int version = h[1] >> 3 & 3, rate = rates[h[2] >> 2 & 3] >> (version == 3 ? 0 : version == 2 ? 1 : 2), rows = version == 3 ? 0 : 1;
            if (h[0] != 0xFF || (h[1] & 0xE0) != 0xE0 || !rate || !kbps[rows][h[2] >> 4])
                return;
            at += (rows ? 72000 : 144000) * kbps[rows][h[2] >> 4] / rate + (h[2] >> 1 & 1);
            if (at > in.size())
                return;
        }
    }
    if (gaps)
        overwrite(path, gaps, text, (size_t)size);
    const HANDLE h = CreateFileW(long_path(path).c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    LARGE_INTEGER to;
    to.QuadPart = (LONGLONG)at;
    if (h != INVALID_HANDLE_VALUE) {
        if (SetFilePointerEx(h, to, nullptr, FILE_BEGIN))
            SetEndOfFile(h);
        CloseHandle(h);
    }
}

HRESULT MediaWriter::finish()
{
    const HRESULT hr = writer_->Finalize();
    writer_.reset();
    file_->Close(); // most sinks have closed it, and then it gives an error
    file_.reset();
    if (FAILED(hr))
        return hr;
    if (mp3_samples_)
        cut_mp3(path_, mp3_samples_, (int64_t)unit_);
    return count((uint64_t)std::max<int64_t>(0, file_size(path_)));
}
