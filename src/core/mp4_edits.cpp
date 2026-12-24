#include "mp4_edits.h"

#include <cmath>
#include <cstring>

static uint32_t be32(const char* s)
{
    const uint8_t* p = (const uint8_t*)s;
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}
static uint64_t be64(const char* s) { return (uint64_t)be32(s) << 32 | be32(s + 4); }

static std::string number(uint32_t v)
{
    const char b[4] = {(char)(v >> 24), (char)(v >> 16), (char)(v >> 8), (char)v};
    return std::string(b, 4);
}

// A piece of the data of a box, without its header.
struct Span {
    size_t at = 0, end = 0;
    explicit operator bool() const { return end > at; }
    size_t size() const { return end - at; }
};

// The box number n with a name inside another one.
static Span child(const std::string& d, Span in, const char* name, int n = 0)
{
    for (size_t at = in.at; in.end - at >= 8;) {
        const size_t size = be32(&d[at]);
        if (size < 8 || size > in.end - at)
            break;
        if (!memcmp(&d[at + 4], name, 4) && !n--)
            return {at + 8, at + size};
        at += size;
    }
    return {};
}

struct Track {
    Span box, media;
    bool video = false, audio = false;
    uint32_t scale = 0;    // units for each second
    uint64_t duration = 0; // in those units
};

static bool read_time(const std::string& d, Span s, uint32_t* scale, uint64_t* duration)
{
    const bool wide = s.size() >= 32 && d[s.at];
    if (s.size() < 20)
        return false;
    *scale = be32(&d[s.at + (wide ? 20 : 12)]);
    *duration = wide ? be64(&d[s.at + 24]) : be32(&d[s.at + 16]);
    return *scale > 0;
}

static bool track(const std::string& d, int n, Track* t)
{
    t->box = child(d, {8, d.size()}, "trak", n);
    if (!t->box)
        return false;
    t->media = child(d, t->box, "mdia");
    const Span handler = child(d, t->media, "hdlr");
    if (handler.size() >= 12) {
        t->video = !memcmp(&d[handler.at + 8], "vide", 4);
        t->audio = !memcmp(&d[handler.at + 8], "soun", 4);
    }
    if (!read_time(d, child(d, t->media, "mdhd"), &t->scale, &t->duration))
        t->video = t->audio = false;
    return true;
}

bool find_moov(const ReadAt& read, uint64_t size, uint64_t* at, uint64_t* bytes)
{
    char h[16];
    int left = 10000;
    for (uint64_t p = 0; p + 8 <= size && left-- && read(p, h, 8);) {
        uint64_t n = be32(h);
        if (n == 1 && p + 16 <= size && read(p + 8, h + 8, 8))
            n = be64(h + 8);
        else if (n == 0)
            n = size - p;
        if (n < 8 || n > size - p)
            return false;
        if (!memcmp(h + 4, "moov", 4)) {
            *at = p;
            *bytes = n;
            return n <= 256u << 20 && be32(h) == n;
        }
        p += n;
    }
    return false;
}

Mp4Edits read_mp4_edits(const ReadAt& read, uint64_t size)
{
    Mp4Edits e;
    uint64_t at = 0, bytes = 0;
    if (!find_moov(read, size, &at, &bytes))
        return e;
    std::string d((size_t)bytes, '\0');
    uint32_t scale = 0;
    uint64_t length = 0;
    if (!read(at, &d[0], d.size()) || !read_time(d, child(d, {8, d.size()}, "mvhd"), &scale, &length))
        return e;
    bool video = false, audio = false;
    Track t;
    for (int n = 0; n < 1000 && track(d, n, &t); n++) {
        const Span list = child(d, child(d, t.box, "edts"), "elst");
        if ((!t.video || video) && (!t.audio || audio))
            continue;
        double skip = 0;
        int pieces = 0;
        if (list.size() >= 8) {
            const bool wide = d[list.at];
            const size_t each = wide ? 20 : 12;
            uint32_t count = be32(&d[list.at + 4]);
            for (size_t p = list.at + 8; count-- && list.end - p >= each; p += each) {
                const uint64_t lasts = wide ? be64(&d[p]) : be32(&d[p]);
                const int64_t from = wide ? (int64_t)be64(&d[p + 8]) : (int32_t)be32(&d[p + 4]);
                if (from >= 0 && !pieces++) {
                    // After a wait, Windows does apply this part.
                    if (!skip)
                        skip = (double)from / t.scale;
                } else if (from < 0 && !pieces) {
                    skip -= (double)lasts / scale; // nothing for a while
                }
            }
        }
        e.parts = e.parts || pieces > 1;
        if (std::fabs(skip) > 3600) // damaged, or something that only an editor understands
            skip = 0;
        (t.video ? e.video : e.audio) = skip;
        (t.video ? video : audio) = true;
    }
    return e;
}

bool add_mp4_edits(std::string* moov, const Mp4Edits& edits)
{
    std::string d = *moov;
    uint32_t scale = 0;
    uint64_t length = 0;
    if (d.size() < 16 || !read_time(d, child(d, {8, d.size()}, "mvhd"), &scale, &length))
        return false;
    Track t;
    for (int n = 0; n < 10 && track(d, n, &t); n++) {
        if (!t.video && !t.audio)
            continue;
        double skip = t.video ? edits.video : edits.audio;
        if (std::fabs(skip) < 0.0005)
            skip = 0;
        // B frames move every picture later, and the length of the track does not count it.
        uint32_t base = 0;
        const Span delays = child(d, child(d, child(d, t.media, "minf"), "stbl"), "ctts");
        if (delays.size() >= 16)
            base = be32(&d[delays.at + 12]);
        if ((!skip && !base) || child(d, t.box, "edts"))
            continue;
        const uint32_t cut = skip > 0 ? (uint32_t)std::llround(skip * t.scale) : 0;
        if (t.duration <= cut || t.duration > 0x7FFFFFFFFFFFull || base > 0x7FFFFFFF)
            return false;
        std::string list = "elst" + number(0) + number(skip < 0 ? 2 : 1);
        if (skip < 0)
            list += number((uint32_t)std::llround(-skip * scale)) + number(0xFFFFFFFF) + number(0x10000);
        list += number((uint32_t)std::llround((double)(t.duration - cut) / t.scale * scale)) + number(base + cut) + number(0x10000);
        list = number((uint32_t)list.size() + 4) + list;
        list = number((uint32_t)list.size() + 8) + "edts" + list;
        d.insert(t.media.at - 8, list);
        d.replace(t.box.at - 8, 4, number((uint32_t)(t.box.size() + 8 + list.size())));
        d.replace(0, 4, number((uint32_t)d.size()));
    }
    moov->swap(d);
    return true;
}
