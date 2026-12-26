#pragma once

// The GUIDs of Media Foundation live in each object that uses them: no import library needed.
#include <initguid.h>

#include "win.h"

#include <codecapi.h>
#include <icodecapi.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mftransform.h>

#include <memory>
#include <string>
#include <vector>

#include "files.h"
#include "media_facts.h"
#include "mp4_edits.h"
#include "song_tags.h"

// Media Foundation, loaded the first time that something needs it.
struct MfApi {
    HRESULT(WINAPI* startup)(ULONG, DWORD);
    HRESULT(WINAPI* shutdown)();
    HRESULT(WINAPI* create_type)(IMFMediaType**);
    HRESULT(WINAPI* create_attributes)(IMFAttributes**, UINT32);
    HRESULT(WINAPI* create_buffer)(DWORD, IMFMediaBuffer**);
    HRESULT(WINAPI* create_sample)(IMFSample**);
    HRESULT(WINAPI* create_file)(MF_FILE_ACCESSMODE, MF_FILE_OPENMODE, MF_FILE_FLAGS, LPCWSTR, IMFByteStream**);
    HRESULT(WINAPI* enum_transforms)(GUID, UINT32, const MFT_REGISTER_TYPE_INFO*, const MFT_REGISTER_TYPE_INFO*, IMFActivate***, UINT32*);
    HRESULT(WINAPI* audio_types)(REFGUID, DWORD, IMFAttributes*, IMFCollection**); // in mf.dll
    HRESULT(WINAPI* create_reader)(IMFByteStream*, IMFAttributes*, IMFSourceReader**);
    HRESULT(WINAPI* create_writer)(LPCWSTR, IMFByteStream*, IMFAttributes*, IMFSinkWriter**);
};
const MfApi* mf(); // nullptr when this Windows does not have it

// Media Foundation started for one conversion.
struct MfSession {
    MfSession() : ok(mf() && SUCCEEDED(mf()->startup(MF_VERSION, MFSTARTUP_LITE))) {}
    ~MfSession()
    {
        if (ok)
            mf()->shutdown();
    }
    MfSession(const MfSession&) = delete;
    MfSession& operator=(const MfSession&) = delete;
    const bool ok;
};

// Text for the user, also for the errors of Media Foundation.
std::wstring media_error(HRESULT hr);
std::wstring writer_error(HRESULT hr); // of the encoders
// What is missing to read a kind of sound or picture of a file.
std::wstring codec_error(Fmt from, const GUID& subtype, HRESULT hr);

Com<IMFMediaType> new_type(const GUID& major, const GUID& subtype);
inline UINT32 get_u32(IMFAttributes* a, REFGUID key, UINT32 none = 0)
{
    UINT32 v = 0;
    return SUCCEEDED(a->GetUINT32(key, &v)) ? v : none;
}
inline void get_pair(IMFAttributes* a, REFGUID key, UINT32* x, UINT32* y)
{
    UINT64 v = 0;
    if (SUCCEEDED(a->GetUINT64(key, &v))) {
        *x = (UINT32)(v >> 32);
        *y = (UINT32)v;
    }
}
inline void set_pair(IMFAttributes* a, REFGUID key, UINT32 x, UINT32 y) { a->SetUINT64(key, (UINT64)x << 32 | y); }

// Reads the samples of a file. With a damaged one Windows may never answer, so it answers in
// its own thread, and here the user can stop and the wait has an end.
class MediaReader {
public:
    MediaReader();
    ~MediaReader();
    HRESULT open(const Job& job, bool video);
    // E_ABORT when the user stops. After that, or without an answer, only opening again works.
    HRESULT read(DWORD stream, DWORD* flags, LONGLONG* time, Com<IMFSample>* s);
    double seconds() const; // length; 0 when it does not say
    bool seek(double seconds);
    IMFSourceReader* operator->() const { return reader_.get(); }

private:
    const Job* job_ = nullptr;
    Com<IMFSourceReader> reader_;
    Com<IMFByteStream> file_;
    Com<class ReadAnswer> answer_;
    int64_t start_ = 0; // the times of the file begin here
    bool lost_ = false;
};
static const HRESULT kNoAnswer = HRESULT_FROM_WIN32(ERROR_TIMEOUT);
// In the samples of our decoder, when something before was missing or wrong.
static const GUID kDamagedPicture = {0x4c8f2f0e, 0x7c0b, 0x4d8e, {0x9a, 0x51, 0x3e, 0x0d, 0x62, 0x7b, 0x11, 0xc4}};

MediaFacts facts_of(const Job& job);
static const wchar_t kCutNote[] = L"The file is incomplete: its end is missing";

// What MP4 and MOV files say about the start of each track, that Windows does not apply.
Mp4Edits edits_of(const Job& job);

// The sample with n bytes, and its memory.
Com<IMFSample> new_sample(DWORD bytes, Com<IMFMediaBuffer>* buffer, BYTE** data);

// ---- Sound ----

// Something that gives sound as numbers from -1 to 1, channels together.
class AudioSource {
public:
    virtual ~AudioSource() {}
    int rate = 0, channels = 0;
    uint32_t mask = 0;      // speakers; 0 for the usual ones
    int bits = 16;          // worth keeping: 16 or 24
    double seconds = 0;     // 0 when it is not known
    bool guess = false;     // seconds can be far from the truth
    std::wstring error;     // set when it fails
    Result lost;            // only its notes
    Tags tags;              // only of the formats that LightConvert reads by itself
    bool has_tags = false;  // it was one of those

    // The next block, and the position of its first frame. False at the end or on errors.
    virtual bool next(std::vector<float>* block, int64_t* at) = 0;
    // Goes near a frame, never after it. Without it everything is read from the start.
    virtual void seek(int64_t) {}
};

// nullptr with a reason if there is no sound or it cannot be read. missing says that the file
// is right but has no sound.
std::unique_ptr<AudioSource> open_audio(const Job& job, std::wstring* error, bool* missing);

// From a source to the rate, channels and times of the output.
class AudioTrack {
public:
    // With the times that the job asks for.
    AudioTrack(const Job& job, std::unique_ptr<AudioSource> source, int rate, int channels);
    ~AudioTrack();
    bool read(std::vector<float>* block); // false at the end, on errors, or when the user stops
    const std::wstring& error() const { return source_->error; }
    AudioSource& source() const { return *source_; }
    int rate() const { return rate_; }
    int channels() const { return channels_; }

private:
    const Job& job_;
    std::unique_ptr<AudioSource> source_;
    std::unique_ptr<class Resampler> resampler_;
    int rate_, channels_;
    int64_t first_, last_; // of the source
    bool done_ = false;
    std::vector<float> raw_, mixed_;
};

// What an encoder will do. It chooses the closest thing that Windows supports.
struct AudioPlan {
    Com<IMFMediaType> type;
    int rate = 0, channels = 0, bits = 16, kbps = 0;
};
bool plan_audio(Fmt to, const AudioSource& in, const Options& o, AudioPlan* out, Result* r);

// ---- Writing ----

// A file written by Media Foundation.
// The library writes the file, so this looks at how much it grows for the limit of the job.
class MediaWriter {
public:
    explicit MediaWriter(const Job& job) : job_(job) {}
    ~MediaWriter();
    HRESULT open(const std::wstring& path, REFGUID container, bool only_sound, bool hardware = false);
    HRESULT add_audio(const AudioPlan& plan);
    HRESULT write_audio(const std::vector<float>& block);
    HRESULT write(DWORD stream, IMFSample* s);
    HRESULT finish();
    IMFSinkWriter* get() const { return writer_.get(); }
    int64_t audio_time() const { return audio_rate_ ? audio_frames_ * 10000000 / audio_rate_ : 0; }
    HRESULT end_audio();

private:
    HRESULT send_audio(const std::vector<float>& block);
    HRESULT count(uint64_t size);

    const Job& job_;
    uint64_t counted_ = 0, asked_ = 0;
    Com<IMFSinkWriter> writer_;
    Com<IMFByteStream> file_;
    DWORD audio_ = 0;
    int64_t audio_frames_ = 0;
    int audio_rate_ = 0, audio_channels_ = 0, audio_bits_ = 16;
    // The MP3 and WMA encoders of Windows lose the end of the sound when it is not whole frames.
    bool flac_ = false, only_sound_ = false;
    size_t unit_ = 1, spare_ = 0;
    int64_t mp3_samples_ = 0; // without the silence of the end
    std::wstring path_;
    std::vector<float> waiting_;
};

// ---- Titles and covers ----

// Writes over a part of a closed file, or after its end.
bool overwrite(const std::wstring& path, uint64_t at, const void* data, size_t size);

// They cannot be read when the path is too long for Windows, and a note says it.
Tags read_tags(const Job& job, Result* r);
bool write_tags(const std::wstring& path, Fmt format, const Tags& tags);

// ---- Engines ----

// No when the file has to be converted: nothing has been written then.
enum class CopyStatus { No, Done };
CopyStatus copy_media(const Job& job, Result* r);

// Waits until there is memory, and keeps it until the conversion ends or asks again. A decoder
// takes near 16 bytes for each pixel, and an encoder 450: 1 GB for 1080p and 3 GB for 4K. The job
// must be the one that the engine got, and not a copy.
void reserve_video(const Job& job, uint64_t decoded, uint64_t encoded);
static const uint64_t kMostVideoPixels = 64 << 20; // 8192 x 8192

Result convert_audio(const Job& job);
Result convert_video(const Job& job);
Result video_to_gif(const Job& job);
Result video_to_picture(const Job& job);
Result gif_to_video(const Job& job);
