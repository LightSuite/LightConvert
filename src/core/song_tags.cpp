#include "song_tags.h"

#include <algorithm>
#include <cstring>

#include "text.h"

static uint32_t le32(const uint8_t* p) { return (uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0]; }
static uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static std::string from_base64(const uint8_t* s, size_t n)
{
    std::string out;
    uint32_t bits = 0;
    int have = 0;
    for (size_t i = 0; i < n; i++) {
        const uint8_t c = s[i];
        const int v = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1;
        if (v < 0)
            continue;
        bits = bits << 6 | (uint32_t)v;
        if ((have += 6) >= 8)
            out += (char)(bits >> (have -= 8));
    }
    return out;
}

// The picture block of FLAC: type, kind, description, sizes and data.
static std::string picture_of(const std::string& block)
{
    const uint8_t* d = (const uint8_t*)block.data();
    size_t at = 4;
    for (int i = 0; i < 2; i++) {
        if (at + 4 > block.size())
            return {};
        const uint32_t n = be32(d + at);
        if (n > block.size() - at - 4)
            return {};
        at += 4 + n;
    }
    if (block.size() - at < 20)
        return {};
    const uint32_t n = be32(d + at + 16);
    return n > block.size() - at - 20 ? std::string() : block.substr(at + 20, n);
}

bool parse_vorbis_comment(const uint8_t* d, size_t size, Tags* out)
{
    size_t at = 0;
    const auto take = [&](uint32_t* n) {
        if (size - at < 4)
            return false;
        *n = le32(d + at);
        at += 4;
        return true;
    };
    uint32_t n = 0, count = 0;
    if (!take(&n) || n > size - at)
        return false;
    at += n;
    if (!take(&count))
        return false;
    static const struct { const char* key; std::string Tags::*to; } keys[] = {
        {"TITLE", &Tags::title}, {"ARTIST", &Tags::artist}, {"ALBUM", &Tags::album}, {"ALBUMARTIST", &Tags::album_artist}, {"GENRE", &Tags::genre},
        {"DATE", &Tags::year}, {"TRACKNUMBER", &Tags::track}, {"COMMENT", &Tags::comment}, {"DESCRIPTION", &Tags::comment}, {"METADATA_BLOCK_PICTURE", &Tags::cover}};
    for (uint32_t i = 0; i < count; i++) {
        if (!take(&n) || n > size - at)
            return false;
        const uint8_t* text = d + at;
        at += n;
        const uint8_t* equal = (const uint8_t*)memchr(text, '=', n);
        if (!equal)
            continue;
        const size_t name = (size_t)(equal - text);
        for (const auto& k : keys) {
            size_t j = 0;
            while (k.key[j] && j < name && (text[j] & ~32) == (k.key[j] & ~32))
                j++;
            std::string& to = out->*k.to;
            if (k.key[j] || j != name || !to.empty())
                continue;
            if (k.to == &Tags::cover)
                to = picture_only(picture_of(from_base64(equal + 1, n - name - 1)));
            else
                to.assign((const char*)equal + 1, n - name - 1);
        }
    }
    return true;
}

// ---- ID3 ----

std::string picture_only(const std::string& data)
{
    // The description may be longer or shorter than its reader thinks.
    for (size_t i = 0; i + 4 < data.size() && i < 512; i++)
        if (!data.compare(i, 3, "\xFF\xD8\xFF") || !data.compare(i, 4, "\x89PNG"))
            return i ? data.substr(i) : data;
    return {};
}

static std::string id3_text(const uint8_t* d, size_t n)
{
    if (!n)
        return {};
    static const Encoding kinds[] = {Encoding::Windows1252, Encoding::Utf16Le, Encoding::Utf16Be, Encoding::Utf8};
    const uint8_t kind = *d++;
    n--;
    if (kind > 3)
        return {};
    const bool big = kind == 1 && n >= 2 && d[0] == 0xFE && d[1] == 0xFF;
    std::string s = decode_text(d, n, big ? Encoding::Utf16Be : kinds[kind]);
    s.resize(std::min(s.size(), s.find('\0'))); // only the first of several
    return s;
}

bool parse_id3(const uint8_t* d, size_t size, Tags* out)
{
    if (size < 10 || memcmp(d, "ID3", 3) || d[3] < 3 || d[3] > 4 || (d[5] & 0xC0)) // 2.3 and 2.4, without extras
        return false;
    const auto seven = [](const uint8_t* p) { return (size_t)(p[0] & 127) << 21 | (size_t)(p[1] & 127) << 14 | (size_t)(p[2] & 127) << 7 | (p[3] & 127); };
    const size_t end = std::min(size, 10 + seven(d + 6));
    static const struct { char id[5]; std::string Tags::*to; } frames[] = {
        {"TIT2", &Tags::title}, {"TPE1", &Tags::artist}, {"TALB", &Tags::album}, {"TPE2", &Tags::album_artist}, {"TCON", &Tags::genre},
        {"TYER", &Tags::year}, {"TDRC", &Tags::year}, {"TRCK", &Tags::track}, {"APIC", &Tags::cover}};
    for (size_t at = 10; at + 10 <= end && d[at];) {
        const size_t n = d[3] == 4 ? seven(d + at + 4) : be32(d + at + 4);
        const uint8_t* body = d + at + 10;
        if (n > end - at - 10)
            return false;
        for (const auto& f : frames)
            if (!memcmp(d + at, f.id, 4) && (out->*f.to).empty())
                out->*f.to = f.to == &Tags::cover ? picture_only(std::string((const char*)body, n)) : id3_text(body, n);
        at += 10 + n;
    }
    return true;
}

// ---- WAV and AIFF ----

void read_chunk_tags(const ReadAt& read, uint64_t size, bool aiff, Tags* out)
{
    static const struct { char id[5]; std::string Tags::*to; } names[] = {
        {"NAME", &Tags::title}, {"AUTH", &Tags::artist}, {"INAM", &Tags::title}, {"IART", &Tags::artist}, {"IPRD", &Tags::album},
        {"IGNR", &Tags::genre}, {"ICRD", &Tags::year}, {"IPRT", &Tags::track}, {"ITRK", &Tags::track}, {"ICMT", &Tags::comment}};
    uint8_t h[12];
    std::string body;
    int left = 1000; // chunks: a damaged file could have millions of empty ones
    for (uint64_t at = 12; at + 8 <= size && left-- && read(at, h, 8);) {
        const uint64_t n = aiff ? be32(h + 4) : le32(h + 4);
        if (!memcmp(h, "LIST", 4) && !aiff && read(at + 8, h + 8, 4) && !memcmp(h + 8, "INFO", 4)) {
            at += 12; // its chunks are like the others
            continue;
        }
        const bool id3 = (h[0] | 32) == 'i' && (h[1] | 32) == 'd' && h[2] == '3';
        for (const auto& k : names)
            if ((id3 || !memcmp(h, k.id, 4)) && n && n <= (id3 ? 32u << 20 : 4096u) && at + 8 + n <= size) {
                body.resize((size_t)n);
                if (!read(at + 8, &body[0], body.size()))
                    return;
                const uint8_t* d = (const uint8_t*)body.data();
                if (id3) {
                    parse_id3(d, body.size(), out);
                    break;
                }
                // Without the zeros of the end, that would look like UTF-16 in a short text.
                if ((out->*k.to).empty())
                    out->*k.to = decode_text(d, std::min(body.size(), body.find('\0')));
            }
        at += 8 + n + (n & 1);
    }
}

std::string wav_info(const Tags& t)
{
    static const struct { char id[5]; std::string Tags::*from; } names[] = {
        {"INAM", &Tags::title}, {"IART", &Tags::artist}, {"IPRD", &Tags::album}, {"IGNR", &Tags::genre}, {"ICRD", &Tags::year}, {"ITRK", &Tags::track}, {"ICMT", &Tags::comment}};
    const auto le = [](size_t n) { return std::string{(char)n, (char)(n >> 8), (char)(n >> 16), (char)(n >> 24)}; };
    std::string all;
    for (const auto& k : names) {
        const std::string& s = t.*k.from;
        if (s.empty() || s.size() >= 4096)
            continue;
        all += k.id + le(s.size() + 1) + s + '\0';
        if (all.size() & 1)
            all += '\0';
    }
    return all.empty() ? all : "LIST" + le(all.size() + 4) + "INFO" + all;
}

std::string flac_picture(const std::string& cover)
{
    const auto be = [](size_t n) { return std::string{(char)(n >> 24), (char)(n >> 16), (char)(n >> 8), (char)n}; };
    const std::string mime = cover[0] == '\x89' ? "image/png" : "image/jpeg";
    const std::string body = be(3) + be(mime.size()) + mime + be(0) + be(0) + be(0) + be(0) + be(0) + be(cover.size()) + cover;
    return body.size() >> 24 ? std::string() : be(6u << 24 | body.size()) + body;
}
