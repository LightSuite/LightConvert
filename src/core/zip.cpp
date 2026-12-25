#include "zip.h"

#include <cstring>

#include "text.h"

static uint16_t u16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t u32(const uint8_t* p) { return u16(p) | (uint32_t)u16(p + 2) << 16; }
static uint64_t u64(const uint8_t* p) { return u32(p) | (uint64_t)u32(p + 4) << 32; }

const wchar_t* zip_error(ZipStatus s)
{
    switch (s) {
    case ZipStatus::Damaged: return L"The file is damaged or incomplete";
    case ZipStatus::TooBig: return L"The file expands to too much data, so it was not opened";
    case ZipStatus::Encrypted: return L"The file has a password. Remove the password and try again";
    case ZipStatus::Unsupported: return L"The file uses a compression method that LightConvert does not know";
    case ZipStatus::Stopped: return L"Stopped";
    default: return L"";
    }
}

// ---- Reader ----

// Names without the UTF-8 mark come from old programs.
static std::string entry_name(const uint8_t* p, size_t n, bool utf8)
{
    std::string name = decode_text(p, n, utf8 ? Encoding::Utf8 : Encoding::Auto);
    for (char& c : name)
        if (c == '\\')
            c = '/';
    return name;
}

ZipStatus ZipReader::open(const void* data, size_t size)
{
    const uint8_t* p = (const uint8_t*)data;
    return open(
        [p, size](uint64_t at, void* to, size_t n) {
            if (at > size || n > size - at)
                return false;
            memcpy(to, p + at, n);
            return true;
        },
        size);
}

ZipStatus ZipReader::open(ReadAt read, uint64_t size)
{
    read_ = std::move(read);
    size_ = size;
    entries_.clear();
    if (size < 22)
        return ZipStatus::Damaged;

    // The end record is in the last bytes, before a comment of up to 64 KB.
    const size_t tail = (size_t)(size < 65557 + 20 ? size : 65557 + 20);
    std::string buf(tail, 0);
    if (!read_(size - tail, &buf[0], tail))
        return ZipStatus::Damaged;
    const uint8_t* b = (const uint8_t*)buf.data();
    size_t at = tail - 22;
    while (u32(b + at) != 0x06054B50 || at + 22 + u16(b + at + 20) > tail)
        if (at-- == 0)
            return ZipStatus::Damaged;
    const uint64_t end_pos = size - tail + at;
    uint64_t count = u16(b + at + 10), dir_size = u32(b + at + 12), dir_at = u32(b + at + 16);
    if (at >= 20 && u32(b + at - 20) == 0x07064B50) {
        uint8_t e[56];
        const uint64_t where = u64(b + at - 12);
        if (!read_(where, e, 56) || u32(e) != 0x06064B50)
            return ZipStatus::Damaged;
        count = u64(e + 32);
        dir_size = u64(e + 40);
        dir_at = u64(e + 48);
    }
    if (dir_size > end_pos || count > dir_size / 46)
        return ZipStatus::Damaged;
    // Some files have something before the ZIP data, and their positions do not count it.
    uint64_t shift = 0;
    if (dir_at > end_pos - dir_size)
        return ZipStatus::Damaged;
    uint8_t sig[4];
    if (count && (!read_(dir_at, sig, 4) || u32(sig) != 0x02014B50)) {
        shift = end_pos - dir_size - dir_at;
        if (!read_(dir_at + shift, sig, 4) || u32(sig) != 0x02014B50)
            return ZipStatus::Damaged;
    }
    if (dir_size > (256u << 20))
        return ZipStatus::TooBig;

    std::string dir((size_t)dir_size, 0);
    if (dir_size && !read_(dir_at + shift, &dir[0], dir.size()))
        return ZipStatus::Damaged;
    const uint8_t* p = (const uint8_t*)dir.data();
    const uint8_t* end = p + dir.size();
    entries_.reserve((size_t)count);
    for (uint64_t i = 0; i < count; i++) {
        if (end - p < 46 || u32(p) != 0x02014B50)
            return ZipStatus::Damaged;
        const size_t name = u16(p + 28), extra = u16(p + 30), comment = u16(p + 32);
        if ((size_t)(end - p) < 46 + name + extra + comment)
            return ZipStatus::Damaged;
        ZipEntry e;
        const uint16_t flags = u16(p + 8);
        e.encrypted = flags & 1;
        e.method = u16(p + 10);
        e.time.time = u16(p + 12);
        e.time.date = u16(p + 14);
        e.crc = u32(p + 16);
        e.packed = u32(p + 20);
        e.size = u32(p + 24);
        e.offset = u32(p + 42);
        const uint32_t attributes = u32(p + 38);
        if (p[5] == 3) // made in Unix
            e.link = (attributes >> 16 & 0xF000) == 0xA000;
        e.name = entry_name(p + 46, name, flags & 0x800);
        const uint8_t* x = p + 46 + name;
        const uint8_t* x_end = x + extra;
        while (x_end - x >= 4) {
            const size_t n = u16(x + 2);
            if ((size_t)(x_end - x) < 4 + n)
                break;
            if (u16(x) == 1) {
                const uint8_t* v = x + 4;
                const uint8_t* v_end = v + n;
                for (uint64_t* field : {&e.size, &e.packed, &e.offset})
                    if (*field == 0xFFFFFFFF && v_end - v >= 8) {
                        *field = u64(v);
                        v += 8;
                    }
            }
            x += 4 + n;
        }
        // What says that it is a folder but has data is a file, or the data would be lost.
        e.folder = !e.size && ((!e.name.empty() && e.name.back() == '/') || (attributes & 0x10));
        e.offset += shift;
        if (e.offset >= size || e.packed > size)
            return ZipStatus::Damaged;
        entries_.push_back(std::move(e));
        p += 46 + name + extra + comment;
    }
    return ZipStatus::Ok;
}

static bool same_ignoring_case(const std::string& x, const std::string& y)
{
    if (x.size() != y.size())
        return false;
    for (size_t i = 0; i < x.size(); i++) {
        char a = x[i], b = y[i];
        a = a >= 'A' && a <= 'Z' ? (char)(a + 32) : a;
        b = b >= 'A' && b <= 'Z' ? (char)(b + 32) : b;
        if (a != b)
            return false;
    }
    return true;
}

const ZipEntry* ZipReader::find(const std::string& name, bool* again) const
{
    const ZipEntry* first = nullptr;
    for (const ZipEntry& e : entries_)
        if (same_ignoring_case(e.name, name)) {
            if (first)
                *again = true;
            else
                first = &e;
            if (!again || *again)
                break;
        }
    return first;
}

bool ZipReader::agrees(const ZipEntry& e) const
{
    std::string h(30 + e.name.size(), 0); // almost always with the name
    if (!read_(e.offset, &h[0], h.size()))
        return false;
    const uint8_t* p = (const uint8_t*)h.data();
    const size_t n = u16(p + 26);
    const bool utf8 = u16(p + 6) & 0x800;
    if (u16(p + 8) != e.method)
        return false;
    if (n > e.name.size()) {
        h.resize(30 + n);
        if (!read_(e.offset + 30, &h[30], n))
            return false;
    }
    return same_ignoring_case(entry_name((const uint8_t*)h.data() + 30, n, utf8), e.name);
}

ZipStatus ZipReader::extract(const ZipEntry& e, const ByteSink& out, uint64_t limit) const
{
    if (e.encrypted)
        return ZipStatus::Encrypted;
    if (e.method != 0 && e.method != 8)
        return ZipStatus::Unsupported;
    if (e.size > limit)
        return ZipStatus::TooBig;
    uint8_t h[30];
    if (!read_(e.offset, h, 30) || u32(h) != 0x04034B50)
        return ZipStatus::Damaged;
    uint64_t at = e.offset + 30 + u16(h + 26) + u16(h + 28);
    if (at > size_ || e.packed > size_ - at)
        return ZipStatus::Damaged;

    uint32_t crc = 0;
    uint64_t got = 0, left = e.packed;
    auto check = [&](const uint8_t* d, size_t n) {
        crc = crc32(crc, d, n);
        got += n;
        return out(d, n);
    };
    auto source = [&](uint8_t* to, size_t n) -> size_t {
        n = n < left ? n : (size_t)left;
        if (n && !read_(at, to, n))
            return 0;
        at += n;
        left -= n;
        return n;
    };
    if (e.method == 0) {
        std::unique_ptr<uint8_t[]> buf(new uint8_t[65536]);
        while (left) {
            const size_t n = source(buf.get(), 65536);
            if (!n)
                return ZipStatus::Damaged;
            if (got + n > limit)
                return ZipStatus::TooBig;
            if (!check(buf.get(), n))
                return ZipStatus::Stopped;
        }
    } else {
        // An entry that gives more than it says is an attack or is damaged.
        switch (inflate(source, check, e.size)) {
        case InflateStatus::Ok: break;
        case InflateStatus::Stopped: return ZipStatus::Stopped;
        default: return ZipStatus::Damaged;
        }
    }
    return got == e.size && crc == e.crc ? ZipStatus::Ok : ZipStatus::Damaged;
}

ZipStatus ZipReader::extract(const ZipEntry& e, std::string* out, uint64_t limit) const
{
    out->clear();
    // Reserve what the entry says only if it is possible for its packed size.
    if (e.size <= limit && e.size / 1032 <= e.packed)
        out->reserve((size_t)e.size);
    return extract(
        e,
        [out](const uint8_t* d, size_t n) {
            out->append((const char*)d, n);
            return true;
        },
        limit);
}

// ---- Writer ----

static void w16(std::string& s, uint32_t v)
{
    s += (char)v;
    s += (char)(v >> 8);
}
static void w32(std::string& s, uint32_t v)
{
    w16(s, v & 0xFFFF);
    w16(s, v >> 16);
}
static void w64(std::string& s, uint64_t v)
{
    w32(s, (uint32_t)v);
    w32(s, (uint32_t)(v >> 32));
}

bool ZipWriter::put(const void* data, size_t size)
{
    at_ += size;
    return out_((const uint8_t*)data, size);
}

bool ZipWriter::header(const std::string& name, uint16_t method, bool big)
{
    big_ = big;
    now_ = ZipEntry();
    now_.name = name;
    now_.offset = at_;
    now_.method = method;
    now_.time = time_;
    std::string h;
    w32(h, 0x04034B50);
    w16(h, big ? 45 : 20);
    w16(h, 0x800);
    w16(h, method);
    w16(h, time_.time);
    w16(h, time_.date);
    h.append(12, 0); // checksum and sizes, completed by end()
    w16(h, (uint32_t)name.size());
    w16(h, big ? 20 : 0);
    h += name;
    if (big) {
        w16(h, 1);
        w16(h, 16);
        h.append(16, 0);
    }
    return put(h.data(), h.size());
}

bool ZipWriter::begin(const std::string& name, int effort, bool big)
{
    const bool folder = !name.empty() && name.back() == '/';
    if (!header(name, effort && !folder ? 8 : 0, big))
        return false;
    if (effort && !folder)
        deflater_.reset(new Deflater(
            [this](const uint8_t* d, size_t n) {
                now_.packed += n;
                return put(d, n);
            },
            effort));
    return true;
}

bool ZipWriter::write(const void* data, size_t size)
{
    now_.crc = crc32(now_.crc, data, size);
    now_.size += size;
    if (deflater_)
        return deflater_->write(data, size);
    now_.packed += size;
    return put(data, size);
}

bool ZipWriter::end()
{
    if (deflater_) {
        const bool ok = deflater_->finish();
        deflater_.reset();
        if (!ok)
            return false;
    }
    const bool over = now_.size >= 0xFFFFFFFF || now_.packed >= 0xFFFFFFFF;
    if (over && !big_)
        return false;
    std::string h;
    w32(h, now_.crc);
    w32(h, big_ ? 0xFFFFFFFF : (uint32_t)now_.packed);
    w32(h, big_ ? 0xFFFFFFFF : (uint32_t)now_.size);
    if (!patch_(now_.offset + 14, h.data(), h.size()))
        return false;
    if (big_) {
        h.clear();
        w64(h, now_.size);
        w64(h, now_.packed);
        if (!patch_(now_.offset + 30 + now_.name.size() + 4, h.data(), h.size()))
            return false;
    }

    const bool far = now_.offset >= 0xFFFFFFFF, folder = !now_.name.empty() && now_.name.back() == '/';
    std::string x;
    if (over) {
        w64(x, now_.size);
        w64(x, now_.packed);
    }
    if (far)
        w64(x, now_.offset);
    std::string& c = central_;
    w32(c, 0x02014B50);
    w16(c, x.empty() ? 20 : 45);
    w16(c, x.empty() && !big_ ? 20 : 45);
    w16(c, 0x800);
    w16(c, now_.method);
    w16(c, now_.time.time);
    w16(c, now_.time.date);
    w32(c, now_.crc);
    w32(c, over ? 0xFFFFFFFF : (uint32_t)now_.packed);
    w32(c, over ? 0xFFFFFFFF : (uint32_t)now_.size);
    w16(c, (uint32_t)now_.name.size());
    w16(c, x.empty() ? 0 : (uint32_t)x.size() + 4);
    w16(c, 0);
    w16(c, 0);
    w16(c, 0);
    w32(c, folder ? 0x10 : 0x20);
    w32(c, far ? 0xFFFFFFFF : (uint32_t)now_.offset);
    c += now_.name;
    if (!x.empty()) {
        w16(c, 1);
        w16(c, (uint32_t)x.size());
        c += x;
    }
    count_++;
    return true;
}

bool ZipWriter::add_packed(const std::string& name, const std::string& packed, uint16_t method, uint64_t size, uint32_t crc)
{
    if (!header(name, method, size >= 0xFFFFFFFF || packed.size() >= 0xFFFFFFFF) || !put(packed.data(), packed.size()))
        return false;
    now_.crc = crc;
    now_.size = size;
    now_.packed = packed.size();
    return end();
}

bool ZipWriter::finish()
{
    const uint64_t dir = at_, dir_size = central_.size();
    if (!put(central_.data(), central_.size()))
        return false;
    std::string e;
    if (dir >= 0xFFFFFFFF || dir_size >= 0xFFFFFFFF || count_ >= 0xFFFF) {
        const uint64_t where = at_;
        w32(e, 0x06064B50);
        w64(e, 44);
        w16(e, 45);
        w16(e, 45);
        w32(e, 0);
        w32(e, 0);
        w64(e, count_);
        w64(e, count_);
        w64(e, dir_size);
        w64(e, dir);
        w32(e, 0x07064B50);
        w32(e, 0);
        w64(e, where);
        w32(e, 1);
    }
    w32(e, 0x06054B50);
    w16(e, 0);
    w16(e, 0);
    w16(e, count_ >= 0xFFFF ? 0xFFFF : (uint32_t)count_);
    w16(e, count_ >= 0xFFFF ? 0xFFFF : (uint32_t)count_);
    w32(e, dir_size >= 0xFFFFFFFF ? 0xFFFFFFFF : (uint32_t)dir_size);
    w32(e, dir >= 0xFFFFFFFF ? 0xFFFFFFFF : (uint32_t)dir);
    w16(e, 0);
    return put(e.data(), e.size());
}
