#include "media_facts.h"

#include <algorithm>
#include <cstring>

static uint64_t big(const uint8_t* p, int n)
{
    uint64_t v = 0;
    for (; n--; p++)
        v = v << 8 | *p;
    return v;
}
static uint64_t little(const uint8_t* p, int n)
{
    uint64_t v = 0;
    while (n--)
        v = v << 8 | p[n];
    return v;
}

// ---- Matroska: numbers that say their own length, one inside another ----

struct Element {
    uint32_t id = 0;
    uint64_t at = 0, end = 0; // of its data
    bool known = true;        // a live recording does not say how long it is
};

static bool element(const ReadAt& read, uint64_t at, uint64_t end, Element* e)
{
    uint8_t b[12] = {};
    if (at >= end || !read(at, b, (size_t)std::min<uint64_t>(sizeof(b), end - at)))
        return false;
    int n = 1, k = 1;
    while (n < 5 && !(b[0] >> (8 - n) & 1))
        n++;
    while (k < 9 && !(b[n] >> (8 - k) & 1))
        k++;
    if (n > 4 || k > 8)
        return false;
    e->id = (uint32_t)big(b, n);
    const uint64_t most = (1ull << (7 * k)) - 1, size = big(b + n, k) & most;
    e->at = at + n + k;
    e->known = size != most;
    e->end = e->known ? e->at + size : end;
    return e->at <= end && e->end >= e->at;
}

static uint64_t number(const ReadAt& read, const Element& e)
{
    uint8_t b[8];
    const uint64_t n = e.end - e.at;
    return n <= 8 && read(e.at, b, (size_t)n) ? big(b, (int)n) : 0;
}

struct Matroska {
    const ReadAt& read;
    uint64_t scale = 1000000, time = 0;
    uint64_t sizes[4] = {}; // pixels, and how they are shown
    int left = 5000;        // elements to look at
    bool video = false, done = false;

    void walk(uint64_t at, uint64_t end)
    {
        Element e;
        for (; !done && left-- > 0 && element(read, at, end, &e); at = e.end) {
            const uint64_t stop = std::min(e.end, end);
            switch (e.id) {
            case 0x1549A966: // the information, the tracks and the groups of packets
            case 0x1654AE6B:
            case 0x1F43B675: walk(e.at, stop); break;
            case 0xAE:
                if (!video)
                    walk(e.at, stop);
                break;
            case 0xE0:
                video = true;
                walk(e.at, stop);
                break;
            case 0x2AD7B1: scale = number(read, e); break;
            case 0xB0: sizes[0] = number(read, e); break;
            case 0xBA: sizes[1] = number(read, e); break;
            case 0x54B0: sizes[2] = number(read, e); break;
            case 0x54BA: sizes[3] = number(read, e); break;
            case 0xE7: // the time of the first group: nothing else matters
                time = number(read, e);
                done = true;
                break;
            }
        }
    }
};

static MediaFacts matroska(const ReadAt& read, uint64_t size)
{
    MediaFacts f;
    Element head, all;
    if (!element(read, 0, size, &head) || !element(read, head.end, size, &all) || all.id != 0x18538067)
        return f;
    f.cut = all.known && all.end > size;
    Matroska m{read};
    m.walk(all.at, std::min(all.end, size));
    f.start = (double)m.time * (double)m.scale / 1e9;
    const uint64_t* s = m.sizes;
    if (s[0] && s[1] && s[2] && s[3])
        f.aspect = (double)s[2] / (double)s[3] * (double)s[1] / (double)s[0];
    if (!(f.aspect > 0.1 && f.aspect < 10))
        f.aspect = 1;
    return f;
}

// ---- The others only say their size ----

MediaFacts read_media_facts(const ReadAt& read, uint64_t size)
{
    MediaFacts f;
    uint8_t h[104] = {};
    if (size < 64 || !read(0, h, 16))
        return f;
    const uint64_t slack = 1024; // some programs count a few bytes badly
    if (!memcmp(h, "\x1A\x45\xDF\xA3", 4)) {
        f = matroska(read, size);
    } else if (!memcmp(h, "RIFF", 4) || !memcmp(h, "FORM", 4)) {
        const uint64_t n = h[0] == 'R' ? little(h + 4, 4) : big(h + 4, 4);
        f.cut = n < 0x7FFF0000 && n > size + slack; // the biggest ones mean "not known"
    } else if (!memcmp(h + 4, "ftyp", 4)) {
        uint64_t at = 0;
        for (int left = 1000; left-- && at + 8 <= size && read(at, h, 8);) {
            uint64_t n = big(h, 4);
            if (n == 1 && at + 16 <= size && read(at + 8, h, 8))
                n = big(h, 8);
            if (n < 8)
                break; // 0 is until the end
            f.cut = n > size - at;
            at += std::min(n, size - at);
        }
    } else if (!memcmp(h, "\x30\x26\xB2\x75\x8E\x66\xCF\x11", 8)) {
        uint64_t at = 30;
        for (int left = 100; left-- && at + sizeof(h) <= size && read(at, h, sizeof(h));) {
            const uint64_t n = little(h + 16, 8);
            if (!memcmp(h, "\xA1\xDC\xAB\x8C\x47\xA9\xCF\x11", 8)) {
                f.cut = !(h[88] & 1) && little(h + 40, 8) > size + slack; // not in a live recording
                break;
            }
            if (n < 24 || n > size)
                break;
            at += n;
        }
    }
    return f;
}
