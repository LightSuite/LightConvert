#include "jpeg_info.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <memory>

static int be16(const uint8_t* p) { return p[0] << 8 | p[1]; }

bool read_exif(const uint8_t* t, size_t size, JpegInfo* out)
{
    if (size < 8)
        return false;
    const bool little = t[0] == 'I';
    auto u16 = [&](size_t at) -> uint32_t { return at + 2 <= size ? (little ? t[at] | t[at + 1] << 8 : t[at] << 8 | t[at + 1]) : 0; };
    auto u32 = [&](size_t at) -> uint32_t { return little ? u16(at) | u16(at + 2) << 16 : u16(at) << 16 | u16(at + 2); };
    const size_t dir = u32(4);
    const uint32_t count = u16(dir);
    double x = 0, y = 0;
    uint32_t unit = 2;
    bool more = false;
    for (uint32_t i = 0; i < count && dir + 14 + i * 12 <= size; i++) {
        const size_t e = dir + 2 + i * 12;
        const uint32_t tag = u16(e);
        // Description, maker, model, program, date, author, copyright, camera and place.
        for (const uint32_t t : {270, 271, 272, 305, 306, 315, 33432, 34665, 34853})
            more = more || tag == t;
        if (tag == 0x0112 && u16(e + 8) >= 1 && u16(e + 8) <= 8)
            out->orientation = (int)u16(e + 8);
        else if (tag == 0x0128)
            unit = u16(e + 8);
        else if (tag == 0x011A || tag == 0x011B) {
            const size_t v = u32(e + 8);
            const double bottom = v < size ? u32(v + 4) : 0;
            (tag == 0x011A ? x : y) = bottom > 0 ? u32(v) / bottom : 0;
        }
    }
    if (!out->dpi_x && x > 0 && y > 0) {
        out->dpi_x = unit == 3 ? x * 2.54 : x;
        out->dpi_y = unit == 3 ? y * 2.54 : y;
    }
    return more;
}

// Calls part(marker, from, to) for each segment, and for the pixels that follow one. Gives where
// the picture ends, or 0.
template <class F> static size_t walk_jpeg(const uint8_t* d, size_t size, F part)
{
    if (size < 4 || d[0] != 0xFF || d[1] != 0xD8)
        return 0;
    for (size_t at = 2; at + 2 <= size;) {
        const size_t from = at;
        if (d[at] != 0xFF) { // some programs leave a few bytes between the parts
            at++;
            continue;
        }
        const uint8_t m = d[at + 1];
        if (m == 0xFF) { // padding
            at++;
            continue;
        }
        if (m == 0xD9)
            return at + 2;
        const size_t n = at + 4 <= size ? (size_t)be16(d + at + 2) : 0;
        if (n < 2 || at + 2 + n > size)
            return 0;
        at += 2 + n;
        while (m == 0xDA && at < size) { // the pixels: until a mark that is not a restart
            const uint8_t* ff = static_cast<const uint8_t*>(memchr(d + at, 0xFF, size - at));
            at = ff && ff + 1 < d + size ? (size_t)(ff - d) : size;
            if (at < size && d[at + 1] && (d[at + 1] < 0xD0 || d[at + 1] > 0xD7))
                break;
            at = std::min(at + 1, size);
        }
        part(m, from, at);
    }
    return 0;
}

size_t jpeg_end(const uint8_t* d, size_t size)
{
    return walk_jpeg(d, size, [](uint8_t, size_t, size_t) {});
}

std::string strip_jpeg(const uint8_t* d, size_t size, bool* whole)
{
    std::string out("\xFF\xD8", 2);
    out.reserve(size);
    const size_t end = walk_jpeg(d, size, [&](uint8_t m, size_t from, size_t to) {
        const char* s = (const char*)d + from;
        const size_t n = to - from;
        // Only what is needed to show it: JFIF without its thumbnail, the color profile and the
        // mark of Adobe.
        if (m == 0xE0 && n >= 18 && !memcmp(s + 4, "JFIF", 5)) {
            out.append("\xFF\xE0\0\x10", 4).append(s + 4, 12).append(2, '\0');
            return;
        }
        const bool keep = (m == 0xE2 && n > 16 && !memcmp(s + 4, "ICC_PROFILE", 12)) || (m == 0xEE && n > 9 && !memcmp(s + 4, "Adobe", 5));
        if (keep || !((m >= 0xE0 && m <= 0xEF) || m == 0xFE))
            out.append(s, n);
    });
    if (whole)
        *whole = end;
    return out += "\xFF\xD9";
}

bool read_jpeg_info(const uint8_t* d, size_t size, JpegInfo* out)
{
    if (size < 4 || d[0] != 0xFF || d[1] != 0xD8)
        return false;
    std::map<int, std::string> icc;
    size_t at = 2;
    while (at + 4 <= size) {
        if (d[at] != 0xFF)
            return false;
        const uint8_t m = d[at + 1];
        if (m == 0xFF) { // padding
            at++;
            continue;
        }
        if (m == 0xDA || m == 0xD9)
            break;
        const size_t n = (size_t)be16(d + at + 2);
        if (n < 2 || at + 2 + n > size)
            return false;
        const uint8_t* s = d + at + 4;
        const size_t len = n - 2;
        if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC && len >= 6) {
            out->bits = m <= 0xC2 ? s[0] : 0;
            out->height = be16(s + 1);
            out->width = be16(s + 3);
            out->components = s[5];
        } else if (m == 0xE0 && len >= 12 && !memcmp(s, "JFIF", 5) && s[7]) {
            out->dpi_x = be16(s + 8) * (s[7] == 2 ? 2.54 : 1.0);
            out->dpi_y = be16(s + 10) * (s[7] == 2 ? 2.54 : 1.0);
        } else if (m == 0xE1 && len > 14 && !memcmp(s, "Exif\0", 6)) {
            out->camera = read_exif(s + 6, len - 6, out) || out->camera;
        } else if (m == 0xE2 && len > 14 && !memcmp(s, "ICC_PROFILE", 12)) {
            icc[s[12]].assign((const char*)s + 14, len - 14);
        } else if (m == 0xEE && len >= 12 && !memcmp(s, "Adobe", 5)) {
            out->adobe = true;
        }
        at += 2 + n;
    }
    for (const auto& part : icc)
        out->icc += part.second;
    return out->width > 0 && out->height > 0;
}

// ---- Damaged pixels ----

namespace {

struct Codes { // a Huffman table
    uint16_t fast[1024] = {};             // for the codes of up to 10 bits: the value, and the bits with the number that follows
    int32_t end[17] = {}, first[17] = {}; // for the longer ones
    uint8_t values[256] = {};
    bool ready = false;

    bool make(const uint8_t* counts, const uint8_t* v, size_t n)
    {
        *this = Codes();
        memcpy(values, v, n);
        int32_t code = 0;
        int32_t k = 0;
        for (int bits = 1; bits <= 16; bits++, code <<= 1) {
            first[bits] = k - code;
            for (int i = 0; i < counts[bits - 1]; i++, k++, code++) {
                if (code >> bits)
                    return false;
                for (int32_t x = code << 10 >> bits; bits <= 10 && x < (code + 1) << 10 >> bits; x++)
                    fast[x] = (uint16_t)(v[k] << 8 | (bits + (v[k] & 15)));
            }
            end[bits] = code;
        }
        return ready = true;
    }
};

// The functions go inside of the loop, so that it keeps this in registers.
struct Bits {
    const uint8_t *p, *end;
    uint64_t hold = 0;
    int have = 0, extra = 0; // bits, and the ones that are not in the file

    // At least 32 bits, that are enough for a code and its number.
    __attribute__((always_inline)) void fill()
    {
        if (have >= 32)
            return;
        if (end - p >= 4) {
            const uint32_t x = (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
            if (!((x & ~(x + 0x01010101u)) & 0x80808080u)) { // no byte is FF, or it looks so
                hold = hold << 32 | x;
                have += 32;
                p += 4;
                return;
            }
        }
        while (have < 32) {
            uint8_t b = 0;
            if (p < end && *p != 0xFF)
                b = *p++;
            else if (end - p >= 2 && !p[1]) {
                b = 0xFF;
                p += 2;
            } else {
                extra += 8;
            }
            hold = hold << 8 | b;
            have += 8;
        }
    }
    // The next value of the table, or -1. It also skips the number that follows.
    __attribute__((always_inline)) int next(const Codes& c)
    {
        const int x = c.fast[hold >> (have - 10) & 1023];
        if (x) {
            have -= x & 255;
            return x >> 8;
        }
        const int32_t y = (int32_t)(hold >> (have - 16) & 0xFFFF);
        for (int bits = 11; bits <= 16; bits++)
            if (y >> (16 - bits) < c.end[bits]) {
                const int v = c.values[(c.first[bits] + (y >> (16 - bits))) & 255];
                have -= bits + (v & 15);
                return v;
            }
        return -1;
    }
};

} // namespace

bool jpeg_damaged(const uint8_t* d, size_t size, const std::function<bool()>& stop)
{
    struct Part { int id, across, down; } parts[4] = {};
    const std::unique_ptr<Codes[]> codes(new Codes[8]);
    int count = 0, width = 0, height = 0, most_across = 1, most_down = 1, restart = 0;
    for (size_t at = 2; at + 2 <= size;) {
        if (d[at] != 0xFF)
            return false; // some cameras leave a few bytes between the parts
        const uint8_t m = d[at + 1];
        if (m == 0xFF) {
            at++;
            continue;
        }
        if (m == 0xD9)
            return false;
        const size_t n = at + 4 <= size ? (size_t)be16(d + at + 2) : 0;
        if (n < 2 || at + 2 + n > size)
            return true;
        const uint8_t *s = d + at + 4, *e = d + at + 2 + n;
        at += 2 + n;
        if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) {
            if (m > 0xC1 || e - s < 6 || s[5] < 1 || s[5] > 4 || e - s < 6 + s[5] * 3)
                return false; // of a kind that this does not read
            height = be16(s + 1);
            width = be16(s + 3);
            count = s[5];
            for (int i = 0; i < count; i++) {
                parts[i] = {s[6 + i * 3], s[7 + i * 3] >> 4, s[7 + i * 3] & 15};
                if (parts[i].across < 1 || parts[i].across > 4 || parts[i].down < 1 || parts[i].down > 4)
                    return false;
                most_across = std::max(most_across, parts[i].across);
                most_down = std::max(most_down, parts[i].down);
            }
        } else if (m == 0xC4) {
            while (e - s > 17) {
                size_t values = 0;
                for (int i = 1; i <= 16; i++)
                    values += s[i];
                if (values > 256 || (size_t)(e - s) < 17 + values || (s[0] & 0xEC) || !codes[(size_t)(s[0] >> 2 | (s[0] & 3))].make(s + 1, s + 17, values))
                    return true;
                s += 17 + values;
            }
        } else if (m == 0xDD && e - s >= 2) {
            restart = be16(s);
        } else if (m == 0xDA) {
            // Which blocks go together, and with which tables.
            struct Block { const Codes *dc, *ac; } blocks[64];
            int each = 0, across = 0, down = 0;
            const int used = e > s ? s[0] : 0;
            if (!count || !width || !height || used < 1 || used > count || e - s < 1 + used * 2)
                return false;
            for (int i = 0; i < used; i++) {
                const Part* p = std::find_if(parts, parts + count, [&](const Part& x) { return x.id == s[1 + i * 2]; });
                const uint8_t t = s[2 + i * 2];
                if (p == parts + count || most_across % p->across || most_down % p->down || (t & 0xCC) || !codes[t >> 4].ready || !codes[4 + (t & 3)].ready)
                    return false;
                const int w = used > 1 ? 8 * most_across : 8 * most_across / p->across, h = used > 1 ? 8 * most_down : 8 * most_down / p->down;
                across = (width + w - 1) / w;
                down = (height + h - 1) / h;
                for (int k = used > 1 ? p->across * p->down : 1; k--;)
                    blocks[each++] = {&codes[t >> 4], &codes[4 + (t & 3)]};
            }
            Bits all{d + at, d + size};
            int left = restart;
            for (int y = 0; y < down; y++) {
                if (stop && stop())
                    return false;
                Bits b = all;
                for (int x = 0; x < across; x++) {
                    if (restart && !left--) {
                        left = restart - 1;
                        while (b.p < b.end && (*b.p != 0xFF || (b.end - b.p >= 2 && !b.p[1])))
                            b.p++;
                        if (b.end - b.p < 2 || b.p[1] < 0xD0 || b.p[1] > 0xD7)
                            return true;
                        b = Bits{b.p + 2, b.end};
                    }
                    for (int i = 0; i < each; i++) {
                        b.fill();
                        const int dc = b.next(*blocks[i].dc);
                        if (dc < 0 || dc > 15)
                            return true;
                        for (int k = 1; k < 64; k++) {
                            b.fill();
                            const int ac = b.next(*blocks[i].ac);
                            if (ac < 0)
                                return true;
                            if (!(ac & 15) && ac != 0xF0)
                                break;
                            k += ac >> 4;
                            if (k > 63)
                                return true;
                        }
                        if (b.have < b.extra) // it used bits that are not there
                            return true;
                    }
                }
                all = b;
            }
            at = (size_t)(all.p - d);
            while (at + 1 < size && (d[at] != 0xFF || !d[at + 1] || d[at + 1] == 0xFF || (d[at + 1] >= 0xD0 && d[at + 1] <= 0xD7)))
                at++;
        }
    }
    return true;
}
