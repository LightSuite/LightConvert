#include "pcm.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

static uint32_t be16(const uint8_t* p) { return (uint32_t)p[0] << 8 | p[1]; }
static uint32_t be32(const uint8_t* p) { return be16(p) << 16 | be16(p + 2); }
static uint32_t le16(const uint8_t* p) { return (uint32_t)p[1] << 8 | p[0]; }
static uint32_t le32(const uint8_t* p) { return le16(p + 2) << 16 | le16(p); }

static const int kMaxChannels = 32;

static PcmStatus finish(PcmLayout* l, uint64_t frames, uint64_t bytes)
{
    if (l->channels < 1 || l->channels > kMaxChannels || l->rate < 1 || l->rate > 1536000)
        return PcmStatus::Bad;
    const bool sized = l->kind == PcmLayout::Float ? l->bits == 32 || l->bits == 64
                       : l->kind == PcmLayout::Ulaw || l->kind == PcmLayout::Alaw ? l->bits == 8
                                                                                  : l->bits == 8 || l->bits == 16 || l->bits == 24 || l->bits == 32;
    if (!sized)
        return PcmStatus::Unsupported;
    l->frames = std::min(frames, bytes / l->frame_bytes()); // a cut file keeps what it has
    return PcmStatus::Ok;
}

PcmStatus parse_aiff(const ReadAt& read, uint64_t size, PcmLayout* out)
{
    PcmLayout l;
    uint8_t h[26];
    if (size < 12 || !read(0, h, 12) || memcmp(h, "FORM", 4) || memcmp(h + 8, "AIF", 3))
        return PcmStatus::Bad;
    const bool aifc = h[11] == 'C';
    bool common = false, sound = false;
    uint64_t frames = 0, bytes = 0;
    l.big_endian = true;
    for (uint64_t at = 12; at + 8 <= size && !(common && sound);) {
        if (!read(at, h, 8))
            break;
        const uint64_t n = be32(h + 4), body = at + 8;
        if (!memcmp(h, "COMM", 4)) {
            const size_t need = aifc ? 22 : 18;
            if (n < need || !read(body, h, need))
                return PcmStatus::Bad;
            l.channels = (int)be16(h);
            frames = be32(h + 2);
            l.bits = ((int)be16(h + 6) + 7) / 8 * 8; // 12 bits take 16
            // The rate is a number of 80 bits.
            const double rate = std::ldexp((double)be32(h + 10), (int)(be16(h + 8) & 0x7FFF) - 16383 - 31);
            l.rate = rate >= 1 && rate <= 1536000 ? (int)std::lround(rate) : 0;
            if (aifc) {
                const uint8_t* c = h + 18;
                const auto is = [&](const char* a, const char* b) { return !memcmp(c, a, 4) || !memcmp(c, b, 4); };
                if (is("sowt", "sowt")) {
                    l.big_endian = false;
                } else if (is("raw ", "raw ")) {
                    l.kind = PcmLayout::Unsigned;
                } else if (is("fl32", "FL32") || is("fl64", "FL64")) {
                    l.kind = PcmLayout::Float;
                    l.bits = c[2] == '3' ? 32 : 64;
                } else if (is("ulaw", "ULAW") || is("alaw", "ALAW")) {
                    l.kind = (c[0] | 32) == 'u' ? PcmLayout::Ulaw : PcmLayout::Alaw;
                    l.bits = 8;
                } else if (is("in24", "in32")) {
                    l.bits = c[2] == '2' ? 24 : 32;
                } else if (!is("NONE", "twos")) {
                    return PcmStatus::Unsupported;
                }
            }
            common = true;
        } else if (!memcmp(h, "SSND", 4)) {
            if (n < 8 || !read(body, h, 8))
                return PcmStatus::Bad;
            const uint64_t skip = 8 + (uint64_t)be32(h);
            if (skip > n || body + skip > size)
                return PcmStatus::Bad;
            l.data = body + skip;
            bytes = std::min(n - skip, size - l.data);
            sound = true;
        }
        at = body + n + (n & 1);
    }
    if (!common || (!sound && frames))
        return PcmStatus::Bad;
    *out = l;
    return finish(out, frames, bytes);
}

PcmStatus parse_wav(const ReadAt& read, uint64_t size, PcmLayout* out)
{
    PcmLayout l;
    uint8_t h[40] = {};
    if (size < 12 || !read(0, h, 12) || (memcmp(h, "RIFF", 4) && memcmp(h, "RF64", 4)) || memcmp(h + 8, "WAVE", 4))
        return PcmStatus::Bad;
    uint64_t long_size = 0;
    bool format = false;
    for (uint64_t at = 12; at + 8 <= size;) {
        if (!read(at, h, 8))
            break;
        const uint64_t n = le32(h + 4), body = at + 8;
        if (!memcmp(h, "ds64", 4)) {
            if (n < 24 || !read(body, h, 24))
                return PcmStatus::Bad;
            long_size = (uint64_t)le32(h + 12) << 32 | le32(h + 8);
        } else if (!memcmp(h, "fmt ", 4)) {
            const size_t have = (size_t)std::min<uint64_t>(n, 40);
            if (have < 16 || !read(body, h, have))
                return PcmStatus::Bad;
            uint32_t tag = le16(h);
            l.channels = (int)le16(h + 2);
            l.rate = (int)std::min<uint32_t>(le32(h + 4), 0x7FFFFFFF);
            l.bits = l.channels ? (int)(le16(h + 12) * 8 / l.channels) : 0;
            if (tag == 0xFFFE && have == 40) {
                l.mask = le32(h + 20);
                tag = le16(h + 24);
            }
            if (tag == 1)
                l.kind = l.bits == 8 ? PcmLayout::Unsigned : PcmLayout::Int;
            else if (tag == 3)
                l.kind = PcmLayout::Float;
            else if (tag == 6 || tag == 7)
                l.kind = tag == 6 ? PcmLayout::Alaw : PcmLayout::Ulaw;
            else
                return PcmStatus::Unsupported;
            format = true;
        } else if (!memcmp(h, "data", 4)) {
            if (!format)
                return PcmStatus::Bad;
            l.data = body;
            // A recording that was cut leaves 0 or the maximum: then everything until the end.
            uint64_t bytes = n == 0xFFFFFFFF && long_size ? long_size : n;
            if (!bytes || bytes > size - body)
                bytes = size - body;
            *out = l;
            return finish(out, ~0ull, bytes);
        }
        at = body + n + (n & 1);
    }
    return PcmStatus::Bad;
}

static float from_law(uint8_t v, bool alaw)
{
    v = alaw ? v ^ 0x55 : (uint8_t)~v;
    const int e = v >> 4 & 7, m = v & 15;
    const int x = alaw ? (e ? (m * 2 + 33) << (e - 1) : m * 2 + 1) * 8 : ((m * 2 + 33) << e) * 4 - 132;
    return ((v & 0x80) != 0) == alaw ? x / 32768.f : -x / 32768.f;
}

void pcm_to_float(const PcmLayout& l, const uint8_t* in, size_t samples, float* out)
{
    const int bytes = l.bits / 8;
    if (l.kind == PcmLayout::Ulaw || l.kind == PcmLayout::Alaw) {
        for (size_t i = 0; i < samples; i++)
            out[i] = from_law(in[i], l.kind == PcmLayout::Alaw);
        return;
    }
    if (!l.big_endian && l.kind == PcmLayout::Int && bytes == 2) { // nearly every file
        for (size_t i = 0; i < samples; i++)
            out[i] = (int16_t)le16(in + i * 2) * (1 / 32768.f);
        return;
    }
    for (size_t i = 0; i < samples; i++, in += bytes) {
        uint64_t v = 0;
        for (int k = 0; k < bytes; k++)
            v = v << 8 | in[l.big_endian ? k : bytes - 1 - k];
        double d = 0;
        if (l.kind == PcmLayout::Float && bytes == 8) {
            memcpy(&d, &v, 8);
        } else if (l.kind == PcmLayout::Float) {
            float f;
            const uint32_t u = (uint32_t)v;
            memcpy(&f, &u, 4);
            d = f;
        } else {
            uint32_t u = (uint32_t)v << (32 - l.bits);
            if (l.kind == PcmLayout::Unsigned)
                u ^= 0x80000000u;
            d = (int32_t)u * (1 / 2147483648.0);
        }
        out[i] = d > -64 && d < 64 ? (float)d : 0.f; // also false for "not a number"
    }
}

void float_to_pcm(const float* in, size_t samples, int bits, uint8_t* out)
{
    if (bits == 16) {
        int16_t* o = (int16_t*)out;
        for (size_t i = 0; i < samples; i++) {
            const float v = in[i] * 32768.f;
            o[i] = (int16_t)std::lrintf(v > 32767.f ? 32767.f : v > -32768.f ? v : -32768.f);
        }
        return;
    }
    for (size_t i = 0; i < samples; i++, out += 3) {
        const float v = in[i] * 8388608.f;
        const int32_t n = (int32_t)std::lrintf(v > 8388607.f ? 8388607.f : v > -8388608.f ? v : -8388608.f);
        out[0] = (uint8_t)n;
        out[1] = (uint8_t)(n >> 8);
        out[2] = (uint8_t)(n >> 16);
    }
}

Mp3Gaps read_mp3_gaps(const ReadAt& read, uint64_t size)
{
    uint8_t b[256];
    uint64_t at = 0;
    if (size < 512 || !read(0, b, 10))
        return {};
    if (!memcmp(b, "ID3", 3))
        at = 10 + ((uint64_t)(b[6] & 127) << 21 | (b[7] & 127) << 14 | (b[8] & 127) << 7 | (b[9] & 127)) + (b[5] & 16 ? 10 : 0);
    if (at + sizeof(b) > size || !read(at, b, sizeof(b)))
        return {};
    // Layer 3 of any version. The table is after the side information.
    if (b[0] != 0xFF || (b[1] & 0xE6) != 0xE2)
        return {};
    const bool v1 = (b[1] & 0x18) == 0x18, mono = (b[3] & 0xC0) == 0xC0;
    const uint8_t* x = b + 4 + (v1 ? (mono ? 17 : 32) : (mono ? 9 : 17));
    if (memcmp(x, "Xing", 4) && memcmp(x, "Info", 4))
        return {};
    const uint32_t frames = (x[7] & 1) ? (uint32_t)x[8] << 24 | x[9] << 16 | x[10] << 8 | x[11] : 0;
    const uint64_t bytes = (x[7] & 3) == 3 ? be32(x + 12) : 0;
    const uint8_t* encoder = x + 8 + (x[7] & 1 ? 4 : 0) + (x[7] & 2 ? 4 : 0) + (x[7] & 4 ? 100 : 0) + (x[7] & 8 ? 4 : 0);
    Mp3Gaps g;
    if (!frames || (memcmp(encoder, "LAME", 4) && memcmp(encoder, "Lav", 3)))
        return {};
    g.before = encoder[21] << 4 | encoder[22] >> 4;
    g.after = (encoder[22] & 15) << 8 | encoder[23];
    g.frame = v1 ? 1152 : 576;
    g.samples = (int64_t)frames * g.frame - g.before - g.after;
    if (g.samples <= 0)
        return {};
    // Files put one after another: past the sound that the table counts there is another start,
    // or frames like the first one.
    std::vector<uint8_t> more((size_t)std::min<uint64_t>(8192, size - std::min(size, at + bytes)));
    if (bytes && !more.empty() && read(at + bytes, more.data(), more.size())) {
        int frames_after = 0;
        for (size_t i = 0; i + 4 <= more.size(); i++) {
            g.joined = g.joined || !memcmp(&more[i], "ID3", 3);
            frames_after += i > 3000 && more[i] == 0xFF && (more[i + 1] & 0xFE) == (b[1] & 0xFE) && (more[i + 2] & 0x0C) == (b[2] & 0x0C);
        }
        g.joined = g.joined || frames_after > 1;
        if (g.joined)
            g.samples = (int64_t)((double)g.samples * (double)(size - at) / (double)bytes);
    }
    return g;
}
