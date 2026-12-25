#include "text.h"

#include <cstring>

// Windows-1252 from 0x80 to 0x9F. The rest is the same as Unicode.
static const uint16_t kCp1252[32] = {
    0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008D, 0x017D, 0x008F,
    0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178};

void append_utf8(std::string& out, uint32_t cp)
{
    if (cp > 0x10FFFF || (cp >= 0xD800 && cp < 0xE000))
        cp = 0xFFFD;
    if (cp < 0x80) {
        out += (char)cp;
    } else if (cp < 0x800) {
        out += (char)(0xC0 | cp >> 6);
        out += (char)(0x80 | (cp & 63));
    } else if (cp < 0x10000) {
        out += (char)(0xE0 | cp >> 12);
        out += (char)(0x80 | (cp >> 6 & 63));
        out += (char)(0x80 | (cp & 63));
    } else {
        out += (char)(0xF0 | cp >> 18);
        out += (char)(0x80 | (cp >> 12 & 63));
        out += (char)(0x80 | (cp >> 6 & 63));
        out += (char)(0x80 | (cp & 63));
    }
}

uint32_t next_utf8(const char*& p, const char* end)
{
    const uint8_t c = (uint8_t)*p++;
    if (c < 0x80)
        return c;
    const int more = c >= 0xF0 && c < 0xF5 ? 3 : c >= 0xE0 && c < 0xF0 ? 2 : c >= 0xC2 && c < 0xE0 ? 1 : 0;
    if (!more || end - p < more)
        return 0xFFFD;
    uint32_t cp = c & (0x3F >> more);
    for (int i = 0; i < more; i++) {
        if (((uint8_t)p[i] & 0xC0) != 0x80)
            return 0xFFFD;
        cp = cp << 6 | ((uint8_t)p[i] & 63);
    }
    if ((more == 2 && (cp < 0x800 || (cp >= 0xD800 && cp < 0xE000))) || (more == 3 && (cp < 0x10000 || cp > 0x10FFFF)))
        return 0xFFFD;
    p += more;
    return cp;
}

std::wstring widen(const char* s, size_t n)
{
    std::wstring out;
    out.reserve(n);
    const char* end = s + n;
    while (s < end) {
        const uint32_t cp = next_utf8(s, end);
        if (cp >= 0x10000) {
            out += (wchar_t)(0xD800 + ((cp - 0x10000) >> 10));
            out += (wchar_t)(0xDC00 + ((cp - 0x10000) & 0x3FF));
        } else {
            out += (wchar_t)cp;
        }
    }
    return out;
}

std::string narrow(const std::wstring& s)
{
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); i++) {
        uint32_t cp = (uint16_t)s[i];
        if (cp >= 0xD800 && cp < 0xDC00 && i + 1 < s.size() && (uint16_t)s[i + 1] >= 0xDC00 && (uint16_t)s[i + 1] < 0xE000)
            cp = 0x10000 + ((cp - 0xD800) << 10) + ((uint16_t)s[++i] - 0xDC00);
        append_utf8(out, cp);
    }
    return out;
}

// Share of zero bytes at even and odd positions: UTF-16 text without a mark has many of them.
static Encoding guess_utf16(const uint8_t* d, size_t size)
{
    if (size < 4)
        return Encoding::Auto;
    const size_t n = size < 4096 ? size & ~(size_t)1 : 4096;
    size_t even = 0, odd = 0;
    for (size_t i = 0; i < n; i += 2) {
        even += d[i] == 0;
        odd += d[i + 1] == 0;
    }
    if (odd > n / 5 && even <= n / 50)
        return Encoding::Utf16Le;
    if (even > n / 5 && odd <= n / 50)
        return Encoding::Utf16Be;
    return Encoding::Auto;
}

bool looks_like_text(const uint8_t* d, size_t size)
{
    if (size >= 2 && ((d[0] == 0xFF && d[1] == 0xFE) || (d[0] == 0xFE && d[1] == 0xFF)))
        return true;
    if (guess_utf16(d, size) != Encoding::Auto)
        return true;
    size_t odd = 0;
    for (size_t i = 0; i < size; i++) {
        if (d[i] == 0)
            return false;
        odd += d[i] < 32 && d[i] != '\t' && d[i] != '\n' && d[i] != '\r' && d[i] != '\f' && d[i] != 0x1B;
    }
    return odd <= size / 100;
}

static bool valid_utf8(const uint8_t* d, size_t size, bool cut)
{
    size_t i = 0;
    while (i < size) {
        // Plain ASCII, eight bytes at a time.
        uint64_t word;
        while (i + 8 <= size && (memcpy(&word, d + i, 8), !(word & 0x8080808080808080ull)))
            i += 8;
        if (i >= size)
            break;
        if (d[i] < 0x80) {
            i++;
            continue;
        }
        const char* p = (const char*)d + i;
        const char* before = p;
        if (next_utf8(p, (const char*)d + size) == 0xFFFD && p - before == 1)
            return cut && size - i < 4;
        i += (size_t)(p - before);
    }
    return true;
}

bool valid_utf8(const char* data, size_t size) { return valid_utf8((const uint8_t*)data, size, false); }

Encoding detect_encoding(const uint8_t* d, size_t size, bool cut)
{
    if (size >= 3 && d[0] == 0xEF && d[1] == 0xBB && d[2] == 0xBF)
        return Encoding::Utf8;
    if (size >= 2 && d[0] == 0xFF && d[1] == 0xFE)
        return Encoding::Utf16Le;
    if (size >= 2 && d[0] == 0xFE && d[1] == 0xFF)
        return Encoding::Utf16Be;
    const Encoding wide = guess_utf16(d, size);
    if (wide != Encoding::Auto)
        return wide;
    return valid_utf8(d, size, cut) ? Encoding::Utf8 : Encoding::Windows1252;
}

std::string decode_text(const uint8_t* d, size_t size, Encoding encoding, Encoding* used, bool cut, bool* damaged)
{
    if (encoding == Encoding::Auto)
        encoding = detect_encoding(d, size, cut);
    if (used)
        *used = encoding;
    if (damaged)
        *damaged = false;
    std::string out;
    if (encoding == Encoding::Utf8) {
        const size_t skip = size >= 3 && d[0] == 0xEF && d[1] == 0xBB && d[2] == 0xBF ? 3 : 0;
        if (valid_utf8(d + skip, size - skip, false)) {
            out.assign((const char*)d + skip, size - skip);
            return out;
        }
        const char* p = (const char*)d + skip;
        const char* end = (const char*)d + size;
        out.reserve(size);
        while (p < end)
            append_utf8(out, next_utf8(p, end));
        if (damaged)
            *damaged = true;
    } else if (encoding == Encoding::Windows1252) {
        out.reserve(size + size / 8);
        for (size_t i = 0; i < size; i++)
            append_utf8(out, d[i] >= 0x80 && d[i] < 0xA0 ? kCp1252[d[i] - 0x80] : d[i]);
    } else {
        const int hi = encoding == Encoding::Utf16Le ? 1 : 0;
        size_t i = size >= 2 && d[hi] == 0xFE && d[1 - hi] == 0xFF ? 2 : 0;
        out.reserve(size / 2 + size / 8);
        for (; i + 1 < size; i += 2) {
            uint32_t cp = (uint32_t)d[i + hi] << 8 | d[i + 1 - hi];
            if (cp >= 0xD800 && cp < 0xDC00 && i + 3 < size) {
                const uint32_t low = (uint32_t)d[i + 2 + hi] << 8 | d[i + 3 - hi];
                if (low >= 0xDC00 && low < 0xE000) {
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                    i += 2;
                }
            }
            if (damaged && cp >= 0xD800 && cp < 0xE000)
                *damaged = true;
            append_utf8(out, cp);
        }
        if (damaged && i < size)
            *damaged = true; // half of a character at the end
    }
    return out;
}

void append_xml(std::string& out, const char* s, size_t n, bool attribute)
{
    size_t from = 0;
    for (size_t i = 0; i < n; i++) {
        const char* to = nullptr;
        size_t used = 1;
        switch (s[i]) {
        case '\xEF': // U+FFFE and U+FFFF, that XML does not accept
            if (n - i > 2 && s[i + 1] == '\xBF' && (uint8_t)s[i + 2] >= 0xBE) {
                to = "\xEF\xBF\xBD";
                used = 3;
            }
            break;
        case '&': to = "&amp;"; break;
        case '<': to = "&lt;"; break;
        case '>': to = "&gt;"; break;
        case '"': to = attribute ? "&quot;" : nullptr; break;
        default:
            // XML has no way to write the other control characters.
            if ((uint8_t)s[i] < 32 && s[i] != '\t' && s[i] != '\n' && s[i] != '\r')
                to = "";
        }
        if (to) {
            out.append(s + from, i - from);
            out += to;
            from = i + used;
            i = from - 1;
        }
    }
    out.append(s + from, n - from);
}

void append_json(std::string& out, const char* s, size_t n)
{
    out += '"';
    size_t from = 0;
    for (size_t i = 0; i < n; i++) {
        const uint8_t c = (uint8_t)s[i];
        if (c >= 32 && c != '"' && c != '\\')
            continue;
        out.append(s + from, i - from);
        from = i + 1;
        const char* short_form = c == '"' ? "\\\"" : c == '\\' ? "\\\\" : c == '\n' ? "\\n" : c == '\r' ? "\\r" : c == '\t' ? "\\t" : nullptr;
        if (short_form) {
            out += short_form;
        } else {
            static const char hex[] = "0123456789abcdef";
            out += "\\u00";
            out += hex[c >> 4];
            out += hex[c & 15];
        }
    }
    out.append(s + from, n - from);
    out += '"';
}
