#include <new>

#include "engines.h"
#include "image.h"
#include "media_mf.h"

static Result convert_media(const Job& job)
{
    // These need nothing of Windows. Opus and strange WAV files start Media Foundation later.
    if (job.to == Fmt::Wav && (job.from == Fmt::Wav || job.from == Fmt::Aiff || job.from == Fmt::Ogg || job.from == Fmt::Opus))
        return convert_audio(job);
    const MfSession session;
    const Family from = format_info(job.from).family, to = format_info(job.to).family;
    if (session.ok && from != Family::Image && (job.from != job.to || from == Family::Video) && job.from != Fmt::Wav && job.from != Fmt::Aiff && job.from != Fmt::Ogg && job.from != Fmt::Opus) {
        Result r;
        if (copy_media(job, &r) == CopyStatus::Done)
            return r;
        if (job.cancelled())
            return stopped();
    }
    if (to == Family::Audio)
        return convert_audio(job);
    if (!session.ok)
        return fail(need_text(Need::MediaFoundation));
    if (from == Family::Image)
        return gif_to_video(job);
    if (job.to == Fmt::Gif)
        return video_to_gif(job);
    return to == Family::Image ? video_to_picture(job) : convert_video(job);
}

static Result run(const Job& job)
{
    Result r = convert_media(job);
    if (!r.cancelled && !job.cancelled() && facts_of(job).cut) {
        if (r.ok)
            r.note(kCutNote);
        else
            r.error = std::wstring(kCutNote) + L". " + r.error;
    }
    if (r.ok && edits_of(job).parts)
        r.note(L"The file has cuts made with an editor, and Windows does not apply them. The result can have parts that the original does not show");
    return r;
}

// A conversion in its own thread. It has a copy of everything, because it can last longer than
// the one who asked for it.
struct MediaWork : Job {
    OutputCount written;
    std::atomic<bool> stop{false};
    std::atomic<double> done{0};
    Result result;
    bool failed = false, no_memory = false;
    const HANDLE ended = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::atomic<PixelMemory*> memory{nullptr};
    std::atomic<int> owners{2};
    void release()
    {
        delete memory.exchange(nullptr); // a thread that is left behind keeps no turn of the others
        if (!--owners) {
            CloseHandle(ended);
            delete this;
        }
    }

    static DWORD WINAPI thread(void* p)
    {
        MediaWork* w = static_cast<MediaWork*>(p);
        {
            const ComThread com;
            try {
                w->result = run(*w);
            } catch (const std::bad_alloc&) {
                w->no_memory = true;
            } catch (const std::exception&) {
                w->failed = true;
            }
        }
        SetEvent(w->ended);
        w->release();
        return 0;
    }
};

void reserve_video(const Job& job, uint64_t decoded, uint64_t encoded)
{
    MediaWork& w = const_cast<MediaWork&>(static_cast<const MediaWork&>(job));
    delete w.memory.exchange(nullptr);
    delete w.memory.exchange(new PixelMemory(job, decoded * 16 + encoded * 450, encoded > 0));
}

// Any call to Windows can stay for ever with a damaged file or a bad driver. Nobody can end it
// from outside, so after a stop it gets a moment to clean and then it is left behind.
Result engine_media(const Job& job)
{
    MediaWork* const w = new MediaWork;
    static_cast<Job&>(*w) = job;
    w->cancel = &w->stop;
    w->output = &w->written;
    w->progress = [w](double done) { w->done.store(done, std::memory_order_relaxed); };
    const HANDLE h = CreateThread(nullptr, 0, MediaWork::thread, w, CREATE_SUSPENDED, nullptr);
    if (!h) {
        w->owners = 1;
        w->release();
        throw std::bad_alloc(); // nothing else stops a thread from starting
    }
    SetThreadPriority(h, GetThreadPriority(GetCurrentThread()));
    ResumeThread(h);
    CloseHandle(h);
    double told = 0;
    int left = 24; // 1.5 seconds
    while (WaitForSingleObject(w->ended, 50) == WAIT_TIMEOUT) {
        if (job.cancelled()) {
            w->stop = true;
            if (!left--) {
                w->release();
                return stopped();
            }
        }
        const double done = w->done.load(std::memory_order_relaxed);
        if (done != told)
            job.report(told = done);
    }
    const Result r = std::move(w->result);
    if (job.output)
        job.output->refused = w->written.refused.load();
    const bool failed = w->failed, no_memory = w->no_memory;
    w->release();
    if (no_memory) // convert() has the words for these
        throw std::bad_alloc();
    if (failed)
        throw std::exception();
    return r;
}
