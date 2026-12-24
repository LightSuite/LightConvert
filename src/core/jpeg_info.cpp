#include "jpeg_info.h"

#include <cstring>
#include <map>

static int be16(const uint8_t* p) { return p[0] << 8 | p[1]; }

// Orientation and resolution from the first directory of the EXIF data.
static void read_exif(const uint8_t* t, size_t size, JpegInfo* out)
{
    if (size < 8)
        return;
    const bool little = t[0] == 'I';
    auto u16 = [&](size_t at) -> uint32_t { return at + 2 <= size ? (little ? t[at] | t[at + 1] << 8 : t[at] << 8 | t[at + 1]) : 0; };
    auto u32 = [&](size_t at) -> uint32_t { return little ? u16(at) | u16(at + 2) << 16 : u16(at) << 16 | u16(at + 2); };
    const size_t dir = u32(4);
    const uint32_t count = u16(dir);
    double x = 0, y = 0;
    uint32_t unit = 2;
    for (uint32_t i = 0; i < count && dir + 14 + i * 12 <= size; i++) {
        const size_t e = dir + 2 + i * 12;
        const uint32_t tag = u16(e);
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
            out->bits = s[0];
            out->height = be16(s + 1);
            out->width = be16(s + 3);
            out->components = s[5];
        } else if (m == 0xE0 && len >= 12 && !memcmp(s, "JFIF", 5) && s[7]) {
            out->dpi_x = be16(s + 8) * (s[7] == 2 ? 2.54 : 1.0);
            out->dpi_y = be16(s + 10) * (s[7] == 2 ? 2.54 : 1.0);
        } else if (m == 0xE1 && len > 14 && !memcmp(s, "Exif\0", 6)) {
            read_exif(s + 6, len - 6, out);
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
