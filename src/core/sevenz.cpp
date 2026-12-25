#include "sevenz.h"

#include <algorithm>
#include <cstring>

#include "deflate.h"
#include "text.h"

enum : uint8_t {
    kEnd = 0, kHeader = 1, kMainStreams = 4, kFiles = 5, kPackInfo = 6, kUnpackInfo = 7, kSubStreams = 8, kSizes = 9, kCrc = 10,
    kFolder = 11, kUnpackSizes = 12, kNumStreams = 13, kEmptyStream = 14, kEmptyFile = 15, kNames = 17, kModified = 20, kAttributes = 21, kPackedHeader = 23
};

static uint32_t get32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t get64(const uint8_t* p) { return get32(p) | (uint64_t)get32(p + 4) << 32; }
static void put_le(std::string& s, uint64_t v, int bytes)
{
    while (bytes--) {
        s += (char)v;
        v >>= 8;
    }
}

static const uint8_t kMagic[6] = {'7', 'z', 0xBC, 0xAF, 0x27, 0x1C};

bool read_7z_start(const uint8_t* p, SevenStart* out)
{
    if (memcmp(p, kMagic, 6) || get32(p + 8) != crc32(0, p + 12, 20))
        return false;
    out->at = get64(p + 12);
    out->size = get64(p + 20);
    out->crc = get32(p + 28);
    return true;
}

std::string make_7z_start(uint64_t header_at, const std::string& header)
{
    std::string tail;
    put_le(tail, header_at, 8);
    put_le(tail, header.size(), 8);
    put_le(tail, crc32(0, header.data(), header.size()), 4);
    std::string s((const char*)kMagic, 6);
    s += '\0';
    s += '\4';
    put_le(s, crc32(0, tail.data(), tail.size()), 4);
    return s + tail;
}

// ---- Reader ----

namespace {

// After any mistake it gives only zeros, and good is false.
struct Cursor {
    const uint8_t* start;
    const uint8_t* p;
    const uint8_t* end;
    bool good = true;

    size_t left() const { return (size_t)(end - p); }
    size_t at() const { return (size_t)(p - start); }
    void fail()
    {
        good = false;
        p = end;
    }
    uint8_t byte()
    {
        if (p < end)
            return *p++;
        good = false;
        return 0;
    }
    void skip(uint64_t n)
    {
        if (n > left())
            fail();
        else
            p += n;
    }
    // The first bits of the first byte tell how many bytes follow.
    uint64_t number()
    {
        const uint8_t first = byte();
        uint64_t v = 0;
        for (int i = 0; i < 8; i++) {
            if (!(first & 0x80 >> i))
                return v | (uint64_t)(first & ((0x80 >> i) - 1)) << (8 * i);
            v |= (uint64_t)byte() << (8 * i);
        }
        return v;
    }
    // A count of things that take at least one byte each.
    size_t count()
    {
        const uint64_t n = number();
        if (n > left())
            fail();
        return good ? (size_t)n : 0;
    }
    uint64_t size()
    {
        const uint64_t v = number();
        if (v >= 1ull << 62)
            fail();
        return good ? v : 0;
    }
    // The checksums that are there, in the order of to.
    void digests(const std::vector<SevenData*>& to)
    {
        const bool all = byte();
        const uint8_t* bits = p;
        skip(all ? 0 : (to.size() + 7) / 8);
        for (size_t i = 0; i < to.size() && good; i++)
            if (all || bits[i / 8] & 0x80 >> i % 8) {
                const uint8_t* v = p;
                skip(4);
                to[i]->crc = good ? get32(v) : 0;
                to[i]->has_crc = good;
            }
    }
};

} // namespace

// Gives the size and the checksum of each stream: one for each file that is not empty.
static bool read_streams(Cursor& c, SevenHeader* h, std::vector<SevenData>* streams)
{
    uint8_t type = c.byte();
    if (type == kPackInfo) {
        h->cut[0] = c.at();
        h->packed_at = c.number();
        h->cut[1] = c.at();
        const size_t n = c.count();
        h->too_many = n > 4 * kMostEntries; // a folder with several coders can have four
        if (h->too_many)
            return false;
        type = c.byte();
        if (type == kSizes) {
            for (size_t i = 0; i < n; i++) {
                h->packed += c.size();
                if (h->packed >= 1ull << 62)
                    return false;
            }
            type = c.byte();
        }
        if (type == kCrc) {
            SevenData nobody;
            c.digests(std::vector<SevenData*>(n, &nobody));
            type = c.byte();
        }
        if (type != kEnd)
            return false;
        type = c.byte();
    }
    std::vector<SevenData> folders; // here a folder is what is compressed together
    std::vector<SevenData*> missing;
    if (type == kUnpackInfo) {
        if (c.byte() != kFolder)
            return false;
        folders.resize(std::min(c.count(), kMostEntries + 1));
        h->too_many = folders.size() > kMostEntries;
        if (h->too_many || c.byte()) // or the folders are in another place
            return false;
        struct Outputs { uint8_t count, main; };
        std::vector<Outputs> outputs;
        for (size_t i = 0; i < folders.size() && c.good; i++) {
            const size_t coders = c.count();
            uint64_t in = 0, out = 0;
            if (coders < 1 || coders > 32)
                return false;
            for (size_t k = 0; k < coders; k++) {
                const uint8_t flags = c.byte(), n = flags & 15;
                static const uint8_t aes[4] = {6, 0xF1, 7, 1};
                if (n > 8 || flags & 0xC0)
                    return false;
                if (n == 4 && c.left() >= 4 && !memcmp(c.p, aes, 4))
                    h->encrypted = true;
                c.skip(n);
                in += flags & 0x10 ? c.count() : 1;
                out += flags & 0x10 ? c.count() : 1;
                if (flags & 0x20)
                    c.skip(c.number());
            }
            if (in > 32 || out < 1 || out > 32 || in + 1 < out)
                return false;
            // The output that no other coder takes is the data.
            uint32_t taken = 0;
            for (uint64_t k = 0; k + 1 < out; k++) {
                c.number();
                const uint64_t o = c.number();
                taken |= o < 32 ? 1u << o : 0;
            }
            const uint64_t packed = in - (out - 1);
            for (uint64_t k = 0; packed > 1 && k < packed; k++)
                c.number();
            uint8_t main = 0;
            while (taken >> main & 1)
                main++;
            outputs.push_back({(uint8_t)out, main});
        }
        if (c.byte() != kUnpackSizes)
            return false;
        for (size_t i = 0; i < outputs.size(); i++) {
            for (uint8_t k = 0; k < outputs[i].count; k++) {
                const uint64_t size = c.size();
                folders[i].size = k == outputs[i].main ? size : folders[i].size;
            }
            h->unpacked += folders[i].size;
            if (h->unpacked >= 1ull << 62)
                return false;
        }
        type = c.byte();
        if (type == kCrc) {
            for (SevenData& f : folders)
                missing.push_back(&f);
            c.digests(missing);
            type = c.byte();
        }
        if (type != kEnd)
            return false;
        h->cut[2] = c.at();
        type = c.byte();
    }
    const bool more = type == kSubStreams;
    std::vector<size_t> counts(folders.size(), 1);
    size_t total = folders.size();
    if (more) {
        type = c.byte();
        if (type == kNumStreams) {
            total = 0;
            for (size_t& n : counts)
                total += n = c.count();
            type = c.byte();
        }
    }
    h->too_many = total > kMostEntries;
    if (h->too_many || !c.good)
        return false;
    streams->reserve(total); // missing points inside
    missing.clear();
    for (size_t i = 0; i < folders.size(); i++) {
        uint64_t left = folders[i].size;
        for (size_t k = 1; k <= counts[i]; k++) {
            streams->push_back(folders[i]);
            SevenData& s = streams->back();
            if (counts[i] > 1) {
                s.has_crc = false;
                // The size of the last one is what is left.
                s.size = k == counts[i] ? left : c.size();
                if (type != kSizes || s.size > left)
                    return false;
                left -= s.size;
            }
            if (!s.has_crc)
                missing.push_back(&s);
        }
    }
    if (more) {
        if (type == kSizes)
            type = c.byte();
        if (type == kCrc) {
            c.digests(missing);
            type = c.byte();
        }
        if (type != kEnd)
            return false;
        type = c.byte();
    }
    return type == kEnd && c.good;
}

bool read_7z_header(const std::string& header, SevenHeader* h)
{
    *h = SevenHeader();
    const uint8_t* p = (const uint8_t*)header.data();
    Cursor c{p, p, p + header.size()};
    std::vector<SevenData> streams;
    uint8_t type = c.byte();
    if (type == kPackedHeader) {
        h->compressed = true;
        if (!read_streams(c, h, &streams) || !h->cut[1] || !h->cut[2] || streams.size() != 1)
            return false;
        h->files.resize(1);
        static_cast<SevenData&>(h->files[0]) = streams[0];
        h->files[0].name = "x";
        return true;
    }
    if (type != kHeader)
        return false;
    type = c.byte();
    if (type == kMainStreams) {
        if (!read_streams(c, h, &streams))
            return false;
        type = c.byte();
    }
    if (type == kEnd)
        return c.good && streams.empty();
    if (type != kFiles)
        return false;
    const size_t files = c.count();
    h->too_many = files > kMostEntries;
    if (h->too_many)
        return false;
    h->files.resize(files);
    Cursor no_data = {}, empty_file = {}, attributes = {};
    while (c.good && (type = c.byte()) != kEnd) {
        const size_t before = c.at();
        const uint64_t size = c.number();
        if (size > c.left())
            return false;
        const uint8_t* stop = c.p + size;
        const Cursor inside{c.p, c.p, stop};
        if (type == kEmptyStream) {
            no_data = inside;
            if (size < (files + 7) / 8)
                return false;
        } else if (type == kEmptyFile) {
            empty_file = inside;
        } else if (type == kAttributes) {
            attributes = inside;
        } else if (type == kNames) {
            if (!size || *c.p || h->cut[3])
                return false;
            h->cut[2] = before;
            h->cut[3] = c.at() + (size_t)size;
            const uint8_t* q = c.p + 1;
            for (SevenFile& f : h->files) {
                const uint8_t* s = q;
                while (stop - q >= 2 && (q[0] | q[1])) {
                    h->plain_names = h->plain_names && !q[1] && q[0] >= 32 && q[0] < 127 && q[0] != '\\';
                    q += 2;
                }
                if (stop - q < 2)
                    return false;
                h->plain_names = h->plain_names && q > s;
                f.name = decode_text(s, (size_t)(q - s), Encoding::Utf16Le);
                q += 2;
            }
        }
        c.p = stop;
    }
    if (!c.good || (files && !h->cut[3]))
        return false;

    // Which files have data, and which are folders.
    size_t next = 0, empty = 0;
    for (size_t i = 0; i < files; i++) {
        SevenFile& f = h->files[i];
        if (no_data.p && no_data.p[i / 8] & 0x80 >> i % 8) {
            f.folder = empty / 8 >= empty_file.left() || !(empty_file.p[empty / 8] & 0x80 >> empty % 8);
            empty++;
        } else {
            if (next == streams.size())
                return false;
            static_cast<SevenData&>(f) = streams[next++];
        }
    }
    if (attributes.p) {
        const bool all = attributes.byte();
        const uint8_t* bits = attributes.p;
        attributes.skip(all ? 0 : (files + 7) / 8);
        if (attributes.byte()) // they are in another place
            return false;
        for (size_t i = 0; i < files && attributes.good; i++)
            if (all || bits[i / 8] & 0x80 >> i % 8) {
                const uint8_t* v = attributes.p;
                attributes.skip(4);
                if (!attributes.good)
                    return false;
                SevenFile& f = h->files[i];
                f.attributes = get32(v);
                // The high half has the Unix mode: 4 is a folder and 8 a file.
                const uint32_t kind = f.attributes & 0x8000 ? f.attributes >> 28 : 0;
                f.folder = f.folder || kind == 4 || (!kind && f.attributes & 0x10);
                f.special = (kind && kind != 4 && kind != 8) || f.attributes & 0x400; // 0x400 is a link of Windows
                f.no_kind = !kind && f.attributes & 0x8000 && !f.folder && !f.size;
            }
    }
    return next == streams.size();
}

// ---- Writer ----

static void put_number(std::string& s, uint64_t v)
{
    int more = 0;
    while (more < 8 && v >> (7 * (more + 1)))
        more++;
    s += (char)((more ? 0xFF00 >> more & 0xFF : 0) | (more < 8 ? v >> (8 * more) : 0));
    put_le(s, v, more);
}

static void put_property(std::string& s, uint8_t type, const std::string& data)
{
    s += (char)type;
    put_number(s, data.size());
    s += data;
}

static void put_text16(std::string& s, const std::string& utf8)
{
    for (const wchar_t c : widen(utf8))
        put_le(s, (uint16_t)c, 2);
    put_le(s, 0, 2);
}

std::string single_7z_header(const std::string& header, const SevenHeader& h)
{
    std::string s = {(char)kHeader, (char)kMainStreams, (char)kPackInfo, 0};
    s.append(header, h.cut[1], h.cut[2] - h.cut[1]);
    s += (char)kSubStreams; // empty, but libarchive wants it
    s.append(2, (char)kEnd);
    s += (char)kFiles;
    s += '\1';
    put_property(s, kNames, std::string("\0x\0\0\0", 5));
    s.append(2, (char)kEnd);
    return s;
}

std::string number_7z_names(const std::string& header, const SevenHeader& h)
{
    std::string names(1, 0);
    for (size_t i = 0; i < h.files.size(); i++)
        put_text16(names, std::to_string(i));
    std::string s = header.substr(0, h.cut[2] - 1);
    put_property(s, kNames, names);
    return s.append(header, h.cut[3], std::string::npos);
}

static void put_streams(std::string& s, const SevenPacked& data)
{
    s += (char)kPackInfo;
    put_number(s, data.at);
    s += '\1';
    s += (char)kSizes;
    put_number(s, data.packed);
    s += (char)kEnd;
    const char folder[] = {(char)kUnpackInfo, (char)kFolder, 1, 0, 1, 0x21, 0x21, 1, (char)data.dictionary, (char)kUnpackSizes}; // 0x21 is LZMA2
    s.append(folder, sizeof folder);
    put_number(s, data.unpacked);
}

std::string make_7z_packed_header(const SevenPacked& header)
{
    std::string s(1, (char)kPackedHeader);
    put_streams(s, header);
    s += (char)kCrc;
    s += '\1';
    put_le(s, header.crc, 4);
    s.append(2, (char)kEnd);
    return s;
}

static std::string bits(const std::string& v)
{
    std::string s((v.size() + 7) / 8, 0);
    for (size_t i = 0; i < v.size(); i++)
        if (v[i])
            s[i / 8] = (char)(s[i / 8] | 0x80 >> (i % 8));
    return s;
}

std::string make_7z_header(const std::vector<SevenFile>& files, const SevenPacked& data)
{
    std::string s(1, (char)kHeader), names(1, 0), times("\1\0", 2), attributes("\1\0", 2), sizes, crcs;
    std::string no_data, empty_file; // zeros and ones
    size_t streams = 0;
    uint64_t last = 0;
    for (const SevenFile& f : files) {
        put_text16(names, f.name);
        put_le(times, f.time, 8);
        put_le(attributes, f.attributes, 4);
        no_data += (char)!f.size;
        if (!f.size) {
            empty_file += (char)!f.folder;
            continue;
        }
        if (streams++) // the size of the last one is what is left
            put_number(sizes, last);
        last = f.size;
        put_le(crcs, f.crc, 4);
    }
    if (streams) {
        s += (char)kMainStreams;
        put_streams(s, data);
        s += (char)kEnd;
        s += (char)kSubStreams;
        s += (char)kNumStreams;
        put_number(s, streams);
        if (!sizes.empty()) {
            s += (char)kSizes;
            s += sizes;
        }
        s += (char)kCrc;
        s += '\1';
        s += crcs;
        s.append(2, (char)kEnd);
    }
    if (!files.empty()) {
        s += (char)kFiles;
        put_number(s, files.size());
        if (!empty_file.empty()) {
            put_property(s, kEmptyStream, bits(no_data));
            put_property(s, kEmptyFile, bits(empty_file));
        }
        put_property(s, kNames, names);
        put_property(s, kModified, times);
        put_property(s, kAttributes, attributes);
        s += (char)kEnd;
    }
    s += (char)kEnd;
    return s;
}
