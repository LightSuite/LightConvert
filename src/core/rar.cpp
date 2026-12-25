#include "rar.h"

#include <algorithm>
#include <cstring>
#include <map>

#include "sevenz.h"
#include "text.h"

static const size_t kMostHeader = 2 << 20;
static const size_t kMostNames = 512 << 20; // bytes of all the names

static uint32_t u16(const uint8_t* p) { return (uint32_t)(p[0] | p[1] << 8); }
static uint32_t u32(const uint8_t* p) { return u16(p) | u16(p + 2) << 16; }

namespace {

// Looks at pieces of the file, because the headers are far from each other.
class Window {
public:
    Window(const ReadAt& read, uint64_t size) : read_(read), size_(size) {}
    // nullptr when they are not there
    const uint8_t* get(uint64_t at, size_t n)
    {
        if (at > size_ || n > size_ - at)
            return nullptr;
        if (at < at_ || at + n > at_ + data_.size()) {
            data_.resize((size_t)std::min<uint64_t>(size_ - at, std::max<size_t>(n, 4096)));
            at_ = at;
            if (!read_(at, &data_[0], data_.size())) {
                data_.clear();
                return nullptr;
            }
        }
        return (const uint8_t*)data_.data() + (at - at_);
    }

private:
    const ReadAt& read_;
    uint64_t size_, at_ = 0;
    std::string data_;
};

// The numbers of a header. Going over the end gives zeros and makes good false.
struct Fields {
    const uint8_t *p, *end;
    bool good = true;

    size_t left() const { return (size_t)(end - p); }
    uint64_t number() // 7 bits in each byte
    {
        uint64_t v = 0;
        for (int shift = 0; shift < 70 && p < end; shift += 7) {
            const uint8_t c = *p++;
            if (shift < 63 || c < 2)
                v |= (uint64_t)(c & 127) << shift;
            else
                break;
            if (c < 128)
                return v;
        }
        good = false;
        return 0;
    }
    const uint8_t* bytes(uint64_t n)
    {
        if (n > left()) {
            good = false;
            return nullptr;
        }
        p += n;
        return p - n;
    }
    uint32_t dword()
    {
        const uint8_t* d = bytes(4);
        return d ? u32(d) : 0;
    }
    uint64_t qword()
    {
        const uint64_t low = dword();
        return low | (uint64_t)dword() << 32;
    }
};

void put_time(RarFile& f, uint64_t filetime)
{
    if (filetime < 116444736000000000ull)
        return;
    f.time = (int64_t)(filetime / 10000000 - 11644473600ull);
    f.nanos = (uint32_t)(filetime % 10000000 * 100);
}

bool is_plain(const std::string& name)
{
    return !name.empty() && std::all_of(name.begin(), name.end(), [](char c) { return c >= ' ' && c < 127 && c != '\\'; });
}

// A list is good until something says that it is not.
bool add(RarList* out, RarFile&& f, size_t* names)
{
    *names += f.name.size() + f.target.size();
    if (out->files.size() >= kMostEntries || *names > kMostNames) {
        out->too_many = true;
        return false;
    }
    out->plain = out->plain && !f.link && is_plain(f.name);
    out->files.push_back(std::move(f));
    return true;
}

// ---- Version 5 ----

bool read_file(Fields h, uint64_t extra, uint64_t at, uint64_t packed, RarList* out, size_t* names)
{
    Fields more = h;
    const uint8_t* start = extra <= h.left() ? h.end - extra : nullptr;
    if (!start)
        return false;
    h.end = start;
    more.p = start;
    RarFile f;
    f.at = at;
    f.packed = packed;
    const uint64_t flags = h.number();
    f.size = h.number();
    const uint64_t attributes = h.number();
    if (flags & 2)
        f.time = h.dword();
    if (flags & 4) {
        f.crc = h.dword();
        f.has_crc = true;
    }
    f.method = h.number();
    const uint64_t system = h.number(), size = h.number();
    const uint8_t* name = h.bytes(size);
    if (!h.good)
        return false;
    f.name = decode_text(name, (size_t)size, Encoding::Utf8);
    f.folder = flags & 1;
    f.mode = system == 1 ? (uint32_t)(attributes & 0777) : f.folder ? 0755 : 0644;
    while (more.p < more.end && more.good) {
        const uint8_t* from = more.p;
        const uint64_t n = more.number();
        Fields r = more;
        if (!more.bytes(n))
            return false;
        r.end = more.p;
        switch (r.number()) {
        case 1: out->encrypted = true; return false;
        case 2: f.hash.assign((const char*)from, (size_t)(more.p - from)); break;
        case 3: {
            const uint64_t kind = r.number();
            if (!(kind & 2))
                break;
            if (!(kind & 1)) {
                put_time(f, r.qword());
                break;
            }
            f.time = r.dword();
            r.bytes((kind & 4 ? 4 : 0) + (kind & 8 ? 4 : 0));
            if (kind & 16)
                f.nanos = r.dword() % 1000000000;
            break;
        }
        case 5: {
            const uint64_t kind = r.number();
            f.link = true;
            f.copy = kind == 4 || kind == 5;
            if (!f.copy)
                break;
            r.number();
            const uint64_t length = r.number();
            if (const uint8_t* target = r.bytes(length))
                f.target = decode_text(target, (size_t)length, Encoding::Utf8);
            break;
        }
        }
        if (!r.good)
            return false;
    }
    if (flags & 8) {
        out->unknown = true;
        return false;
    }
    return more.good && add(out, std::move(f), names);
}

bool read_new(Window& in, uint64_t size, RarList* out)
{
    size_t names = 0;
    bool first = true;
    for (uint64_t at = 8; at < size;) {
        const uint8_t* p = in.get(at, (size_t)std::min<uint64_t>(size - at, 7));
        if (!p || size - at < 7)
            return false;
        Fields start = {p + 4, p + 7};
        const uint32_t crc = u32(p);
        const uint64_t n = start.number();
        const size_t head = (size_t)(start.p - p);
        if (!start.good || !n || n > kMostHeader || !(p = in.get(at, head + (size_t)n)) || crc32(0, p + 4, head - 4 + (size_t)n) != crc)
            return false;
        Fields h = {p + head, p + head + n};
        const uint64_t type = h.number(), flags = h.number();
        const uint64_t extra = flags & 1 ? h.number() : 0, data = flags & 2 ? h.number() : 0;
        at += head + n;
        if (!h.good || extra > h.left() || (first && type != 1 && type != 4))
            return false;
        first = false;
        if (type == 4)
            out->encrypted = true;
        // The next data is in the next file, or this is not where it starts.
        out->part = out->part || (type == 2 && flags & 24);
        if (type == 1) {
            const uint64_t kind = h.number();
            out->part = out->part || kind & 1;
            out->solid = kind & 4;
        }
        if (out->encrypted || out->part)
            return false;
        if (data > size - at || (type == 2 && !read_file(h, extra, at, data, out, &names)))
            return false;
        at += data;
        if (type == 5) {
            out->end = true;
            out->extra = at < size;
            return h.good;
        }
    }
    return true;
}

// The copies get the place of the data that they repeat. Not when it is solid, because then the
// data needs everything that goes before it.
void find_copies(RarList* out)
{
    if (out->solid || std::none_of(out->files.begin(), out->files.end(), [](const RarFile& f) { return f.copy; }))
        return;
    std::map<std::string, size_t> places;
    for (size_t i = 0; i < out->files.size(); i++) {
        RarFile& f = out->files[i];
        if (f.copy) {
            const auto found = places.find(f.target);
            if (found == places.end())
                continue;
            const RarFile& from = out->files[found->second];
            f.at = from.at;
            f.packed = from.packed;
            f.size = from.size;
            f.crc = from.crc;
            f.has_crc = from.has_crc;
            f.method = from.method;
            f.hash = from.hash;
            f.link = false;
        }
        if (!f.link && !f.folder)
            places[f.name] = i;
    }
}

// ---- Before version 5 ----

// A name in two alphabets at the same time: the letters of the second one take what they can from
// the first.
std::string old_name(const uint8_t* p, size_t size)
{
    const size_t n = (size_t)(std::find(p, p + size, 0) - p);
    std::u16string wide;
    if (n == size)
        return decode_text(p, n);
    const uint8_t *q = p + n + 1, *end = p + size;
    const uint32_t high = q < end ? (uint32_t)*q++ << 8 : 0;
    uint32_t flags = 0;
    for (int bits = 0; q < end; bits -= 2, flags <<= 2) {
        if (!bits) {
            flags = *q++;
            bits = 8;
        }
        const int kind = flags >> 6 & 3;
        const size_t need = kind == 2 ? 2 : 1;
        if ((size_t)(end - q) < need)
            break;
        if (kind < 2) {
            wide += (char16_t)(*q++ + (kind ? high : 0));
        } else if (kind == 2) {
            wide += (char16_t)u16(q);
            q += 2;
        } else {
            const uint32_t many = *q++;
            const uint32_t change = many & 128 && q < end ? *q++ : 0;
            for (uint32_t i = (many & 127) + 2; i && wide.size() < n; i--) {
                const uint32_t c = p[wide.size()];
                wide += (char16_t)(many & 128 ? ((c + change) & 255) + high : c);
            }
        }
        if (wide.size() > 32768)
            break;
    }
    std::string bytes((const char*)wide.data(), wide.size() * 2);
    return decode_text((const uint8_t*)bytes.data(), bytes.size(), Encoding::Utf16Le);
}

bool read_before(Window& in, uint64_t size, RarList* out)
{
    size_t names = 0;
    bool first = true;
    for (uint64_t at = 7; at < size;) {
        const uint8_t* p = in.get(at, 7);
        if (!p)
            return false;
        const uint32_t type = p[2], flags = u16(p + 3), n = u16(p + 5), crc = u16(p);
        if (n < 7 || !(p = in.get(at, n)))
            return false;
        const bool file = type == 0x74 || type == 0x7A;
        if (!(file && flags & 8) && (crc32(0, p + 2, n - 2) & 0xFFFF) != crc)
            return false;
        if (first != (type == 0x73))
            return false;
        first = false;
        at += n;
        if (type == 0x73) {
            out->part = flags & 1;
            out->solid = flags & 8;
            out->encrypted = flags & 0x80;
        }
        if (type == 0x74 && flags & 3)
            out->part = true;
        if (type == 0x74 && flags & 4)
            out->encrypted = true;
        if (out->part || out->encrypted)
            return false;
        Fields h = {p + 7, p + n};
        uint64_t data = file || flags & 0x8000 ? h.dword() : 0;
        if (file) {
            RarFile f;
            f.size = h.dword();
            const uint8_t* b = h.bytes(17);
            if (!b)
                return false;
            const uint32_t system = b[0], attributes = u32(b + 13);
            f.crc = u32(b + 1);
            f.has_crc = true;
            f.dos.time = (uint16_t)u16(b + 5);
            f.dos.date = (uint16_t)u16(b + 7);
            f.method = b[9] | (uint32_t)b[10] << 8 | (flags & 0xF0) << 16;
            const uint32_t name_size = u16(b + 11);
            if (flags & 0x100) {
                data |= (uint64_t)h.dword() << 32;
                f.size |= (uint64_t)h.dword() << 32;
            }
            const uint8_t* name = h.bytes(name_size);
            if (!name)
                return false;
            f.name = old_name(name, name_size);
            std::replace(f.name.begin(), f.name.end(), '\\', '/');
            f.at = at;
            f.packed = data;
            f.folder = (flags & 0xE0) == 0xE0 || (system < 3 && attributes & 16);
            f.link = system == 3 && (attributes & 0170000) == 0120000;
            f.mode = system == 3 ? attributes & 0777 : f.folder ? 0755 : 0644;
            if (type == 0x74 && f.size == UINT32_MAX && !(flags & 0x100)) {
                out->unknown = true;
                return false;
            }
            if (type == 0x74 && !add(out, std::move(f), &names))
                return false;
        }
        if (!h.good || data > size - at)
            return false;
        at += data;
        if (type == 0x7B) {
            out->end = true;
            out->extra = at < size;
            return true;
        }
    }
    return !first;
}

std::string number(uint64_t v)
{
    std::string out;
    for (; v > 127; v >>= 7)
        out += (char)(v | 128);
    return out + (char)v;
}

std::string word(uint32_t v, int bytes)
{
    std::string out;
    for (int i = 0; i < bytes; i++)
        out += (char)(v >> (8 * i));
    return out;
}

std::string header(const std::string& body)
{
    const std::string all = number(body.size()) + body;
    return word(crc32(0, all.data(), all.size()), 4) + all;
}

std::string old_header(const std::string& body)
{
    return word(crc32(0, body.data(), body.size()), 2) + body;
}

} // namespace

bool read_rar_list(const ReadAt& read, uint64_t size, RarList* out)
{
    *out = RarList();
    Window in(read, size);
    const uint8_t* p = in.get(0, 8);
    if (!p || memcmp(p, "Rar!\x1A\7", 6))
        return false;
    out->old = !p[6];
    if (!out->old && (p[6] != 1 || p[7])) {
        out->unknown = true;
        return false;
    }
    if (out->old)
        return read_before(in, size, out);
    if (!read_new(in, size, out))
        return false;
    find_copies(out);
    return true;
}

std::string rar_start(const RarList& l)
{
    if (l.old)
        return std::string("Rar!\x1A\7\0", 7) + old_header(word(0x73, 1) + word(l.solid ? 8 : 0, 2) + word(13, 2) + std::string(6, 0));
    return std::string("Rar!\x1A\7\1\0", 8) + header(number(1) + number(0) + number(l.solid ? 4 : 0));
}

std::string rar_file(const RarList& l, const RarFile& f, size_t count)
{
    const std::string name = std::to_string(count);
    if (l.old) {
        const uint32_t flags = (uint32_t)(f.method >> 16) | 0x8100;
        const std::string body = word((uint32_t)f.packed, 4) + word((uint32_t)f.size, 4) + word(3, 1) + word(f.crc, 4) + word(0x5A210000, 4) + word((uint32_t)f.method, 2) + word((uint32_t)name.size(), 2) + word(0100644, 4) +
                                 word((uint32_t)(f.packed >> 32), 4) + word((uint32_t)(f.size >> 32), 4) + name;
        return old_header(word(0x74, 1) + word(flags, 2) + word((uint32_t)body.size() + 7, 2) + body);
    }
    return header(number(2) + number(f.hash.empty() ? 2 : 3) + (f.hash.empty() ? "" : number(f.hash.size())) + number(f.packed) + number(f.has_crc ? 4 : 0) + number(f.size) + number(0100644) + (f.has_crc ? word(f.crc, 4) : "") + number(f.method) +
                  number(1) + number(name.size()) + name + f.hash);
}

std::string rar_end(const RarList& l)
{
    return l.old ? old_header(word(0x7B, 1) + word(0x4000, 2) + word(7, 2)) : header(number(5) + number(0) + number(0));
}
