#include "tar.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "text.h"

// Places in a header block.
enum { kName = 0, kMode = 100, kUid = 108, kGid = 116, kSize = 124, kTime = 136, kSum = 148, kType = 156, kMagic = 257, kUser = 265, kGroup = 297, kPrefix = 345 };

static const uint64_t kMostSize = 1ull << 62;
static const size_t kMostName = 65536, kMostPax = 1 << 20;

// Octal text, or base 256 when the first bit is set. False when it is neither.
static bool number(const uint8_t* p, size_t n, int64_t* out)
{
    if (*p & 0x80) {
        int64_t v = *p & 0x40 ? -1 : 0;
        for (size_t i = 0; i < n; i++) {
            const uint8_t c = i ? p[i] : (uint8_t)(*p & 0x40 ? *p : *p & 0x7F);
            if (v > (INT64_MAX >> 8) || v < (INT64_MIN >> 8))
                return false;
            v = (int64_t)((uint64_t)v << 8 | c);
        }
        *out = v;
        return true;
    }
    size_t i = 0;
    while (i < n && p[i] == ' ')
        i++;
    int64_t v = 0;
    for (; i < n && p[i] >= '0' && p[i] <= '7'; i++)
        v = v * 8 + (p[i] - '0');
    *out = v;
    return i == n || p[i] == 0 || p[i] == ' ';
}

static std::string field(const uint8_t* p, size_t n)
{
    return std::string((const char*)p, strnlen((const char*)p, n));
}

static std::string decode_name(const std::string& s)
{
    return decode_text((const uint8_t*)s.data(), s.size());
}

static bool all_zero(const uint8_t* b)
{
    for (int i = 0; i < 512; i++)
        if (b[i])
            return false;
    return true;
}

static bool good_sum(const uint8_t* b)
{
    // Some old programs added the bytes with sign.
    int64_t sum = 0;
    int plain = 0, with_sign = 0;
    for (int i = 0; i < 512; i++) {
        const uint8_t c = i >= kSum && i < kSum + 8 ? ' ' : b[i];
        plain += c;
        with_sign += (int8_t)c;
    }
    return number(b + kSum, 8, &sum) && (sum == plain || sum == with_sign);
}

bool is_tar_header(const uint8_t* b)
{
    return all_zero(b) || good_sum(b);
}

bool TarReader::bad()
{
    damaged_ = true;
    return false;
}

// Records like "25 path=some/name.txt\n".
bool TarReader::read_pax()
{
    const char *p = meta_.data(), *end = p + meta_.size();
    while (p < end && *p) {
        const char* start = p;
        size_t n = 0;
        while (p < end && *p >= '0' && *p <= '9' && n < kMostPax)
            n = n * 10 + (size_t)(*p++ - '0');
        if (p >= end || *p != ' ' || n > (size_t)(end - start) || n < (size_t)(p - start) + 3 || start[n - 1] != '\n')
            return bad();
        p++;
        const char *stop = start + n - 1, *equal = (const char*)memchr(p, '=', (size_t)(stop - p));
        if (!equal)
            return bad();
        const std::string key(p, equal), value(equal + 1, stop);
        p = stop + 1;
        if (key == "path") {
            has_name_ = !value.empty();
            name_ = value;
        } else if (key == "size") {
            char* rest;
            size_ = strtoull(value.c_str(), &rest, 10);
            has_size_ = true;
            if (value.empty() || *rest || value[0] == '-' || size_ > kMostSize)
                return bad();
        } else if (key == "mtime") {
            char* rest;
            time_ = strtoll(value.c_str(), &rest, 10);
            has_time_ = rest != value.c_str();
            nanos_ = 0;
            if (*rest == '.' && value[0] != '-')
                for (uint32_t unit = 100000000; unit && *++rest >= '0' && *rest <= '9'; unit /= 10)
                    nanos_ += (uint32_t)(*rest - '0') * unit;
        } else if (key == "uid" || key == "gid") {
            has_owner_ = true; // too big for the header, so what it says is not true
        } else if (key.compare(0, 11, "GNU.sparse.") == 0) {
            sparse_ = true;
            if (key == "GNU.sparse.name") {
                has_name_ = true;
                name_ = value;
            }
        } else if (key.compare(0, 13, "SCHILY.xattr.") == 0 || key.compare(0, 17, "LIBARCHIVE.xattr.") == 0 || key.compare(0, 11, "SCHILY.acl.") == 0) {
            lost_attributes = true;
        }
    }
    return true;
}

bool TarReader::header()
{
    const uint8_t* b = block_;
    if (map_) {
        map_ = b[504];
        if (!map_) {
            left_ = after_map_;
            pad_ = (size_t)(-left_ & 511);
        }
        return true;
    }
    if (all_zero(b)) {
        zeros_++;
        return !extended_ || bad();
    }
    zeros_ = 0;
    if (!good_sum(b))
        return bad();
    int64_t size, mode = 0, time = 0, uid = 0, gid = 0;
    if (!number(b + kSize, 12, &size) || size < 0 || (uint64_t)size > kMostSize)
        return bad();
    left_ = (uint64_t)size;

    const char type = (char)b[kType];
    if (type == 'L' || type == 'x' || type == 'X' || type == 'K' || type == 'g') {
        part_ = type == 'L' ? Part::LongName : type == 'x' || type == 'X' ? Part::Pax : Part::Skip;
        if (part_ != Part::Skip) {
            if (left_ > (type == 'L' ? kMostName : kMostPax))
                return bad();
            extended_ = true;
        }
    } else {
        ArchiveEntry e;
        const bool ustar = !memcmp(b + kMagic, "ustar", 5);
        e.name = field(b + kName, 100);
        // GNU files have other things in the place of the prefix.
        if (ustar && b[kMagic + 5] == 0 && b[kPrefix])
            e.name = field(b + kPrefix, 155) + "/" + e.name;
        if (has_name_)
            e.name = name_;
        e.name = decode_name(e.name);
        number(b + kMode, 8, &mode);
        number(b + kTime, 12, &time);
        number(b + kUid, 8, &uid);
        number(b + kGid, 8, &gid);
        e.mode = (uint32_t)mode & 0777;
        e.time = has_time_ ? time_ : time;
        e.nanos = has_time_ ? nanos_ : 0;
        if (ustar && !has_owner_ && uid >= 0 && uid < 1 << 21 && gid >= 0 && gid < 1 << 21) {
            e.uid = (uint32_t)uid;
            e.gid = (uint32_t)gid;
            e.user = field(b + kUser, 32);
            e.group = field(b + kGroup, 32);
        }
        if (has_size_)
            left_ = size_;
        bool map = false;
        const bool slash = !e.name.empty() && e.name.back() == '/';
        bool has_data = true;
        if (type == '5' || type == 'D') {
            e.kind = ArchiveEntry::Folder;
            has_data = type == 'D'; // GNU puts there the list of its files
        } else if (type == '1' || type == '2') {
            e.kind = ArchiveEntry::Link;
            has_data = false;
        } else if (type == '3' || type == '4' || type == '6') {
            e.kind = ArchiveEntry::Other;
            has_data = false;
        } else if ((type == '0' || type == 0) && slash) {
            e.kind = ArchiveEntry::Folder; // before ustar
        } else if ((type >= 'A' && type <= 'Z') || sparse_) {
            e.kind = ArchiveEntry::Other;
            map = type == 'S' && b[482];
        }
        if (!has_data)
            left_ = 0;
        e.size = e.kind == ArchiveEntry::File ? left_ : 0;
        extended_ = has_name_ = has_size_ = has_time_ = has_owner_ = sparse_ = false;
        const bool file = e.kind == ArchiveEntry::File;
        if (!on_entry(e))
            return false;
        part_ = file ? Part::Data : Part::Skip;
        if (map) {
            map_ = true;
            after_map_ = left_;
            left_ = 0;
            return true;
        }
    }
    pad_ = (size_t)(-left_ & 511);
    return left_ || finish_part();
}

bool TarReader::finish_part()
{
    const Part done = part_;
    part_ = Part::None;
    if (done == Part::Data)
        return on_end();
    if (done == Part::LongName) {
        name_ = meta_.c_str(); // it ends with a zero
        has_name_ = true;
    }
    const bool ok = done != Part::Pax || read_pax();
    meta_.clear();
    return ok;
}

bool TarReader::feed(const uint8_t* p, size_t size)
{
    if (damaged_)
        return false;
    while (size && zeros_ < 2) {
        size_t n;
        if (left_) {
            n = left_ < size ? (size_t)left_ : size;
            if (part_ == Part::Data && !on_data(p, n))
                return false;
            if (part_ == Part::LongName || part_ == Part::Pax)
                meta_.append((const char*)p, n);
            left_ -= n;
            if (!left_ && !finish_part())
                return false;
        } else if (pad_) {
            n = pad_ < size ? pad_ : size;
            pad_ -= n;
        } else {
            n = 512 - used_ < size ? 512 - used_ : size;
            memcpy(block_ + used_, p, n);
            used_ += n;
            if (used_ == 512) {
                used_ = 0;
                if (!header())
                    return false;
            }
        }
        p += n;
        size -= n;
    }
    for (; size && !extra; size--)
        extra = *p++;
    return true;
}

// ---- Writer ----

bool TarWriter::put(const void* data, size_t size)
{
    at_ += size;
    return out_((const uint8_t*)data, size);
}

static void octal(uint8_t* b, int width, uint64_t v)
{
    char s[24];
    snprintf(s, sizeof s, "%0*llo", width - 1, (unsigned long long)v);
    memcpy(b, s, (size_t)width);
}

static void seal(uint8_t* b)
{
    memcpy(b + kMagic, "ustar\0" "00", 8);
    memset(b + kSum, ' ', 8);
    uint32_t sum = 0;
    for (int i = 0; i < 512; i++)
        sum += b[i];
    octal(b + kSum, 7, sum);
}

// The length of the record counts its own digits.
static void pax_record(std::string& out, const std::string& key_value)
{
    size_t n = key_value.size() + 2, digits = 1;
    while (std::to_string(n + digits).size() != digits)
        digits++;
    out += std::to_string(n + digits) + " " + key_value + "\n";
}

static bool plain(const std::string& s)
{
    for (const char c : s)
        if ((uint8_t)c < 32 || (uint8_t)c > 126)
            return false;
    return true;
}

bool TarWriter::begin(const ArchiveEntry& e)
{
    const bool folder = e.kind == ArchiveEntry::Folder;
    const std::string name = folder ? e.name + "/" : e.name;
    uint8_t b[512] = {};
    std::string pax;

    size_t cut = 0; // the prefix ends at this slash
    if (name.size() > 100)
        cut = name.find('/', name.size() - 101);
    if (plain(name) && cut != std::string::npos && cut <= 155 && (!cut || cut + 1 < name.size())) {
        memcpy(b + kPrefix, name.data(), cut);
        cut += cut ? 1 : 0;
        memcpy(b + kName, name.data() + cut, name.size() - cut);
    } else {
        pax_record(pax, "path=" + name);
        // For programs that do not know pax.
        for (size_t i = 0; i < name.size() && i < 99; i++)
            b[kName + i] = (uint8_t)name[i] < 127 ? (uint8_t)name[i] : '_';
    }
    const uint64_t most = 077777777777ull;
    if (e.size > most)
        pax_record(pax, "size=" + std::to_string(e.size));
    const bool old = e.time < 0 || (uint64_t)e.time > most;
    if (old || e.nanos) {
        char s[48];
        snprintf(s, sizeof s, e.nanos ? "mtime=%lld.%09u" : "mtime=%lld", (long long)e.time, e.nanos);
        pax_record(pax, s);
    }
    octal(b + kMode, 8, e.mode);
    octal(b + kUid, 8, e.uid);
    octal(b + kGid, 8, e.gid);
    octal(b + kSize, 12, e.size > most ? 0 : e.size);
    octal(b + kTime, 12, old ? 0 : (uint64_t)e.time);
    b[kType] = folder ? '5' : '0';
    if (e.user.size() < 32 && e.group.size() < 32) {
        memcpy(b + kUser, e.user.data(), e.user.size());
        memcpy(b + kGroup, e.group.data(), e.group.size());
    }
    seal(b);

    if (!pax.empty()) {
        uint8_t x[512] = {};
        memcpy(x, "PaxHeader", 9);
        octal(x + kMode, 8, 0644);
        octal(x + kUid, 8, 0);
        octal(x + kGid, 8, 0);
        octal(x + kSize, 12, pax.size());
        octal(x + kTime, 12, old ? 0 : (uint64_t)e.time);
        x[kType] = 'x';
        seal(x);
        pax.resize((pax.size() + 511) & ~(size_t)511);
        if (!put(x, 512) || !put(pax.data(), pax.size()))
            return false;
    }
    left_ = folder ? 0 : e.size;
    return put(b, 512);
}

bool TarWriter::write(const void* data, size_t size)
{
    if (size > left_)
        return false;
    left_ -= size;
    return put(data, size);
}

bool TarWriter::end()
{
    static const uint8_t zero[512] = {};
    return !left_ && put(zero, (size_t)(-at_ & 511));
}

bool TarWriter::finish()
{
    // Two empty blocks, and up to a multiple of 10 KB as every tar does.
    const std::string zero((size_t)(10240 - (at_ + 1024) % 10240) % 10240 + 1024, 0);
    return put(zero.data(), zero.size());
}
