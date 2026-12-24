#include "engines.h"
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
    if (r.ok && facts_of(job).cut)
        r.note(kCutNote);
    if (r.ok && edits_of(job).parts)
        r.note(L"The file has cuts made with an editor, and Windows does not apply them. The result can have parts that the original does not show");
    return r;
}

// A conversion in its own thread. It has a copy of everything, because it can last longer than
// the one who asked for it.
struct MediaWork {
    Job job;
    std::atomic<bool> stop{false};
    std::atomic<double> progress{0};
    Result result;
    std::exception_ptr failure;
    const HANDLE ended = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    ~MediaWork() { CloseHandle(ended); }

    static DWORD WINAPI thread(void* p)
    {
        const std::unique_ptr<std::shared_ptr<MediaWork>> hold(static_cast<std::shared_ptr<MediaWork>*>(p));
        MediaWork& w = **hold;
        {
            const ComThread com;
            try {
                w.result = run(w.job);
            } catch (...) {
                w.failure = std::current_exception();
            }
        }
        SetEvent(w.ended);
        return 0;
    }
};

// Any call to Windows can stay for ever with a damaged file or a bad driver. Nobody can end it
// from outside, so after a stop it gets a moment to clean and then it is left behind.
Result engine_media(const Job& job)
{
    const auto w = std::make_shared<MediaWork>();
    w->job = job;
    w->job.cancel = &w->stop;
    w->job.progress = [p = w.get()](double done) { p->progress.store(done, std::memory_order_relaxed); };
    auto hold = std::make_unique<std::shared_ptr<MediaWork>>(w);
    const HANDLE h = CreateThread(nullptr, 0, MediaWork::thread, hold.get(), CREATE_SUSPENDED, nullptr);
    if (!h)
        return fail(last_error_text());
    hold.release();
    SetThreadPriority(h, GetThreadPriority(GetCurrentThread()));
    ResumeThread(h);
    CloseHandle(h);
    double told = 0;
    int left = 24; // 1.5 seconds
    while (WaitForSingleObject(w->ended, 50) == WAIT_TIMEOUT) {
        if (job.cancelled()) {
            w->stop = true;
            if (!left--)
                return stopped();
        }
        const double done = w->progress.load(std::memory_order_relaxed);
        if (done != told)
            job.report(told = done);
    }
    if (w->failure)
        std::rethrow_exception(w->failure);
    return std::move(w->result);
}
