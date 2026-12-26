#include "video_plan.h"

#include <algorithm>
#include <cmath>

double video_bitrate(int width, int height, double fps, int quality, bool wmv)
{
    // 8 Mbps for 1080p at 30 with the usual quality. Bigger pictures need less for each pixel.
    const double size = std::pow(width * (double)height / (1920 * 1080), 0.8), speed = std::pow(std::max(1.0, fps) / 30, 0.6);
    return std::max(100e3, 8e6 * size * speed * std::pow(2, (quality - 90) / 18.0) * (wmv ? 1.4 : 1));
}

double size_limit(const Options& o)
{
    // WhatsApp takes 64 MB as a video in any phone and connection. A megabyte is a million here,
    // so the file also fits where it is a bit more.
    return o.size_for == SizeFor::WhatsApp ? 64e6 : o.size_for == SizeFor::Chosen ? o.size_mb * 1e6 : 0;
}

bool plan_size(const SizeAsk& ask, const Options& o, SizePlan* p)
{
    // With less than this part of what it needs a smaller picture looks better (measured with
    // VMAF), and with less than the second one nothing looks good. Who asks for a height knows it.
    const double enough = 0.3, lowest = o.video_height ? 0.05 : 0.12;
    static const int kSides[] = {1080, 720, 540, 480, 360, 240};
    const double fps = ask.fps > 0 ? ask.fps : 30, seconds = std::max(0.1, ask.seconds);
    // The index of the file: some bytes for each picture and each piece of sound.
    const double index = 8 * (12 * (o.fps && o.fps < fps ? o.fps : fps) + (ask.channels ? 47 * 8 : 0));
    const double all = (ask.bytes * 0.985 - 4096) * 8 / seconds - index;

    p->kbps = 0;
    p->least = 0;
    p->channels = std::min(ask.channels, o.channels ? o.channels : 2);
    if (p->channels) {
        // The encoder of Windows needs 96 for two channels.
        for (const int k : {192, 160, 128, 96, 64})
            if (!p->kbps && k * 1000 <= all * (k > 96 ? 0.15 : 0.25))
                p->kbps = k;
        p->kbps = o.audio_kbps ? o.audio_kbps : std::max(64, p->kbps);
        if (p->kbps < 96 && !o.channels)
            p->channels = 1;
    }
    p->video = all - p->kbps * 1000;

    const int side = std::min(ask.width, ask.height);
    const auto needs = [&](double height, double speed) {
        const double scale = height / ask.height;
        const double usual = video_bitrate((int)(ask.width * scale), (int)height, speed, o.quality, false);
        const double as_now = ask.bitrate * std::pow(std::min(1.0, scale), 1.6) * std::pow(speed / fps, 0.6) * std::pow(2, (std::min(90, o.quality) - 90) / 18.0);
        return ask.bitrate > 0 ? std::min(usual, as_now) : usual;
    };
    double least = 0;
    for (int i = -1; i < (int)(sizeof(kSides) / sizeof(*kSides)); i++) {
        if (i >= 0 && (o.video_height || kSides[i] >= side))
            continue;
        const double height = o.video_height ? o.video_height : i < 0 ? ask.height : (double)ask.height * kSides[i] / side;
        if (ask.below && !o.video_height && std::lround(height) >= ask.below)
            continue;
        for (const double speed : {fps, fps / 2}) {
            const double f = o.fps && o.fps < fps ? o.fps : speed;
            if (speed != fps && (fps < 40 || f != speed))
                continue;
            p->height = (int)std::lround(height);
            p->fps = f;
            least = std::max(24e3, needs(height, f) * lowest);
            if (p->video >= std::max(24e3, needs(height, f) * enough)) {
                p->video = std::min(p->video, needs(height, f));
                return true;
            }
        }
    }
    if (!(least > 0)) // the smallest one was also too much
        return false;
    p->least = ((least + p->kbps * 1000 + index) * seconds / 8 + 4096) / 0.985;
    return p->video >= least;
}
