#include "heif.h"

#include <algorithm>
#include <cstring>
#include <map>

namespace {

// Reads numbers and never goes after the end.
struct Reader {
    const uint8_t* d = nullptr;
    size_t at = 0, end = 0;
    bool ok = true;

    uint64_t get(int bytes)
    {
        uint64_t v = 0;
        if (!ok || end - at < (size_t)bytes) {
            ok = false;
            return 0;
        }
        while (bytes--)
            v = v << 8 | d[at++];
        return v;
    }
    uint32_t u8() { return (uint32_t)get(1); }
    uint32_t u16() { return (uint32_t)get(2); }
    uint32_t u32() { return (uint32_t)get(4); }
    bool more() const { return ok && at < end; }
    void skip(size_t n)
    {
        ok = ok && n <= end - at;
        at = ok ? at + n : end;
    }
    // The next box: its name, and a reader of what it has inside.
    Reader box(uint32_t* name)
    {
        const size_t start = at;
        uint64_t n = u32();
        *name = u32();
        if (n == 1)
            n = get(8);
        else if (n == 0)
            n = end - start;
        Reader in = *this;
        ok = ok && n >= at - start && n <= end - start;
        in.ok = ok;
        in.end = at = ok ? start + (size_t)n : end;
        return in;
    }
};

constexpr uint32_t name(const char (&s)[5])
{
    return (uint32_t)(uint8_t)s[0] << 24 | (uint32_t)(uint8_t)s[1] << 16 | (uint32_t)(uint8_t)s[2] << 8 | (uint8_t)s[3];
}

struct Item {
    uint32_t type = 0;
    bool hidden = false, small = false, extra = false, piece = false; // thumbnail, about another one, tile
    std::vector<HeifPart> parts;
    std::vector<int> properties; // from 1
    std::vector<uint32_t> tiles;
};

struct Property {
    uint32_t type = 0;
    Reader data;
};

} // namespace

static const size_t kMostMeta = 32 << 20;

static void read_places(Reader b, uint64_t file_size, uint64_t inside, uint64_t inside_size, std::map<uint32_t, Item>& items)
{
    const uint32_t version = b.u8();
    b.skip(3);
    const uint32_t sizes = b.u16();
    const int offset = sizes >> 12, length = sizes >> 8 & 15, base = sizes >> 4 & 15, index = version ? sizes & 15 : 0;
    if (version > 2 || offset > 8 || length > 8 || base > 8 || index > 8)
        return;
    const uint32_t count = version < 2 ? b.u16() : b.u32();
    for (uint32_t i = 0; i < count && b.ok; i++) {
        const uint32_t id = version < 2 ? b.u16() : b.u32();
        const uint32_t method = version ? b.u16() & 15 : 0;
        b.skip(2);
        const uint64_t from = b.get(base);
        const uint32_t extents = b.u16();
        const auto item = items.find(id);
        for (uint32_t k = 0; k < extents && b.ok; k++) {
            b.skip((size_t)index);
            const uint64_t at = from + b.get(offset);
            uint64_t n = b.get(length);
            const uint64_t start = method == 1 ? inside : 0, room = method == 1 ? inside_size : file_size;
            if (!b.ok || item == items.end() || method > 1 || at < from)
                continue;
            // What is missing of a file that was cut is seen later, when reading it.
            if (!n && !length && at < room)
                n = room - at;
            if (method == 1 && (at > room || n > room - at))
                continue;
            item->second.parts.push_back({start + at, n});
        }
    }
}

static uint64_t whole(const std::vector<HeifPart>& parts)
{
    uint64_t n = 0;
    for (const HeifPart& p : parts)
        n += std::min<uint64_t>(p.size, 1ull << 40);
    return n;
}

// What is said about an item. False when something important is not known.
static bool describe(const Item& item, const std::vector<Property>& all, HeifPhoto* out, int* headers, int* width, int* height)
{
    int turns = 0;
    bool flip = false, cut = false;
    *headers = -1;
    *width = *height = 0;
    for (const int number : item.properties) {
        if (number < 1 || number > (int)all.size())
            continue;
        const Property& p = all[(size_t)number - 1];
        Reader b = p.data;
        if (p.type == name("hvcC")) {
            *headers = number - 1;
        } else if (p.type == name("ispe")) {
            b.skip(4);
            const uint32_t w = b.u32(), h = b.u32();
            if (!b.ok || !w || !h || w > 1000000 || h > 1000000)
                return false;
            *width = (int)w;
            *height = (int)h;
        } else if (!out) {
            continue;
        } else if (p.type == name("irot")) { // to the left
            const int k = 4 - (int)(b.u8() & 3);
            turns += flip ? -k : k;
        } else if (p.type == name("imir")) { // 0 changes up and down, and 1 left and right
            if (!(b.u8() & 1))
                turns += 2;
            flip = !flip;
        } else if (p.type == name("clap") && !cut && !turns && !flip) {
            int64_t v[8];
            for (int64_t& n : v)
                n = (int32_t)b.u32();
            if (!b.ok || v[0] <= 0 || v[1] <= 0 || v[2] <= 0 || v[3] <= 0 || v[5] <= 0 || v[7] <= 0)
                continue;
            const double w = (double)v[0] / v[1], h = (double)v[2] / v[3], x = (*width - w) / 2 + (double)v[4] / v[5], y = (*height - h) / 2 + (double)v[6] / v[7];
            if (!(w >= 1 && h >= 1 && x > -1 && y > -1 && x + w < *width + 1.0 && y + h < *height + 1.0))
                continue;
            cut = true;
            out->left = std::max(0, (int)(x + 0.5));
            out->top = std::max(0, (int)(y + 0.5));
            out->show_width = std::min(*width - out->left, (int)(w + 0.5));
            out->show_height = std::min(*height - out->top, (int)(h + 0.5));
        } else if (p.type == name("colr")) {
            const uint32_t kind = b.u32();
            if (kind == name("nclx")) {
                out->primaries = (int)b.u16();
                out->transfer = (int)b.u16();
                out->matrix = (int)b.u16();
                out->full = b.u8() >> 7;
                out->colors = b.ok;
            } else if ((kind == name("prof") || kind == name("rICC")) && b.ok) {
                out->icc.assign((const char*)b.d + b.at, b.end - b.at);
            }
        }
    }
    if (out) {
        static const int plain[4] = {1, 6, 3, 8}, flipped[4] = {2, 5, 4, 7};
        out->turn = (flip ? flipped : plain)[turns & 3];
        if (!cut) {
            out->show_width = *width;
            out->show_height = *height;
        }
    }
    return *width > 0;
}

bool read_heif(const ReadAt& read, uint64_t size, HeifPhoto* out)
{
    *out = HeifPhoto();
    // Finds the box that describes everything.
    std::vector<uint8_t> d;
    uint64_t meta_at = 0;
    int left = 1000;
    for (uint64_t at = 0; size - at >= 16 && left--;) {
        uint8_t h[16];
        if (!read(at, h, 16))
            return false;
        Reader b;
        b.d = h;
        b.end = 16;
        uint64_t n = b.u32(), head = 8;
        const uint32_t type = b.u32();
        if (n == 1) {
            n = b.get(8);
            head = 16;
        } else if (n == 0) {
            n = size - at;
        }
        if (n < head)
            return false;
        if (type == name("meta")) {
            if (n > size - at || n > kMostMeta)
                return false;
            d.resize((size_t)(n - head));
            meta_at = at + head;
            if (!read(meta_at, d.data(), d.size()))
                return false;
            break;
        }
        if (n > size - at)
            return false;
        at += n;
    }
    if (d.size() < 4)
        return false;

    std::map<uint32_t, Item> items;
    std::vector<Property> properties;
    Reader all, places;
    all.d = places.d = d.data();
    all.at = 4;
    all.end = d.size();
    uint32_t main = 0, type = 0;
    uint64_t inside = 0, inside_size = 0;
    std::vector<Reader> references, kinds;
    while (all.more()) {
        Reader b = all.box(&type);
        if (!b.ok)
            break;
        if (type == name("pitm")) {
            const uint32_t version = b.u8();
            b.skip(3);
            main = version ? b.u32() : b.u16();
        } else if (type == name("iinf")) {
            const uint32_t version = b.u8();
            b.skip(3);
            b.skip(version ? 4 : 2);
            while (b.more()) {
                Reader e = b.box(&type);
                const uint32_t v = e.u8(), flags = (uint32_t)e.get(3);
                if (type != name("infe") || v < 2)
                    continue;
                const uint32_t id = v == 2 ? e.u16() : e.u32();
                e.skip(2);
                const uint32_t kind = e.u32();
                if (e.ok) {
                    items[id].type = kind;
                    items[id].hidden = flags & 1;
                }
            }
        } else if (type == name("iloc")) {
            places = b;
        } else if (type == name("idat")) {
            inside = meta_at + b.at;
            inside_size = b.end - b.at;
        } else if (type == name("iref")) {
            references.push_back(b);
        } else if (type == name("iprp")) {
            while (b.more()) {
                Reader p = b.box(&type);
                if (type == name("ipma")) {
                    kinds.push_back(p);
                } else if (type == name("ipco")) {
                    while (p.more()) {
                        Property one;
                        one.data = p.box(&one.type);
                        if (one.data.ok)
                            properties.push_back(one);
                    }
                }
            }
        }
    }
    if (places.end)
        read_places(places, size, inside, inside_size, items);
    for (Reader b : kinds) {
        const uint32_t version = b.u8(), flags = (uint32_t)b.get(3), count = b.u32();
        for (uint32_t i = 0; i < count && b.ok; i++) {
            const uint32_t id = version ? b.u32() : b.u16(), n = b.u8();
            const auto item = items.find(id);
            for (uint32_t k = 0; k < n && b.ok; k++) {
                const int number = flags & 1 ? (int)(b.u16() & 0x7FFF) : (int)(b.u8() & 0x7F);
                if (item != items.end())
                    item->second.properties.push_back(number);
            }
        }
    }
    std::vector<uint32_t> about; // the pictures that belong to the main one
    uint32_t exif = 0;
    for (const auto& i : items)
        if (i.second.type == name("Exif") && !exif)
            exif = i.first;
    for (Reader b : references) {
        const uint32_t version = b.u8();
        b.skip(3);
        while (b.more()) {
            Reader r = b.box(&type);
            const uint32_t id = version ? r.u32() : r.u16(), n = r.u16();
            const auto from = items.find(id);
            if (from == items.end())
                continue;
            for (uint32_t k = 0; k < n && r.ok; k++) {
                const uint32_t to = version ? r.u32() : r.u16();
                const auto item = items.find(to);
                if (!r.ok || item == items.end())
                    continue;
                if (type == name("thmb"))
                    from->second.small = true;
                else if (type == name("auxl"))
                    from->second.extra = true;
                if (type == name("auxl") && to == main)
                    about.push_back(id);
                if (type == name("cdsc") && to == main && from->second.type == name("Exif"))
                    exif = id;
                if (type == name("dimg")) {
                    from->second.tiles.push_back(to);
                    item->second.piece = true;
                }
            }
        }
    }

    const auto found = items.find(main);
    if (found == items.end())
        return false;
    const Item& photo = found->second;
    for (const auto& i : items) {
        const Item& o = i.second;
        out->photos += (o.type == name("hvc1") || o.type == name("grid")) && (i.first == main || (!o.hidden && !o.small && !o.extra && !o.piece));
    }
    int headers = -1;
    if (!describe(photo, properties, out, &headers, &out->width, &out->height))
        return false;
    std::vector<int> used;
    const auto add = [&](const Item& i, int which) {
        if (i.type != name("hvc1") || which < 0 || i.parts.empty())
            return false;
        size_t k = 0;
        while (k < used.size() && used[k] != which)
            k++;
        if (k == used.size()) {
            const Reader& b = properties[(size_t)which].data;
            used.push_back(which);
            out->headers.emplace_back(b.d + b.at, b.d + b.end);
        }
        HeifPhoto::Tile t;
        t.parts = i.parts;
        t.headers = (int)k;
        out->tiles.push_back(std::move(t));
        return true;
    };
    if (photo.type == name("grid")) {
        uint8_t g[12] = {};
        const uint64_t n = whole(photo.parts);
        if (n < 8 || n > 12 || photo.parts.size() != 1 || photo.parts[0].at > size || n > size - photo.parts[0].at || !read(photo.parts[0].at, g, (size_t)n))
            return false;
        Reader b;
        b.d = g;
        b.end = (size_t)n;
        b.skip(1);
        const int bytes = b.u8() & 1 ? 4 : 2;
        out->rows = (int)b.u8() + 1;
        out->columns = (int)b.u8() + 1;
        const uint64_t w = b.get(bytes), h = b.get(bytes);
        if (!b.ok || w != (uint64_t)out->width || h != (uint64_t)out->height || photo.tiles.size() != (size_t)out->rows * out->columns)
            return false;
        for (const uint32_t id : photo.tiles) {
            int which = -1, tw = 0, th = 0;
            const Item& tile = items[id];
            HeifPhoto colors; // some writers say them only in the tiles
            if (!describe(tile, properties, out->tiles.empty() ? &colors : nullptr, &which, &tw, &th) || !add(tile, which))
                return false;
            if (colors.colors && !out->colors) {
                out->colors = true;
                out->primaries = colors.primaries;
                out->transfer = colors.transfer;
                out->matrix = colors.matrix;
                out->full = colors.full;
            }
            if (out->icc.empty())
                out->icc = colors.icc;
        }
    } else if (!add(photo, headers)) {
        return false;
    }

    for (const uint32_t id : about)
        for (const int number : items[id].properties)
            if (number >= 1 && number <= (int)properties.size() && properties[(size_t)number - 1].type == name("auxC")) {
                const Reader& b = properties[(size_t)number - 1].data;
                const std::string kind((const char*)b.d + b.at, b.end - b.at);
                out->transparent = out->transparent || kind.find("auxid:1") != std::string::npos || kind.find("alpha") != std::string::npos;
            }
    if (exif)
        out->exif = items[exif].parts;
    return true;
}
