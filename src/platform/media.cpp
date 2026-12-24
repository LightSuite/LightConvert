#include "engines.h"
#include "media_mf.h"

Result engine_media(const Job& job)
{
    const MfSession session;
    const Family from = format_info(job.from).family, to = format_info(job.to).family;
    if (session.ok && from != Family::Image && (job.from != job.to || from == Family::Video) && job.from != Fmt::Wav && job.from != Fmt::Aiff && job.from != Fmt::Ogg && job.from != Fmt::Opus) {
        Result r;
        if (copy_media(job, &r) == CopyStatus::Done)
            return r;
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
