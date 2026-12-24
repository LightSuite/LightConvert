#include "ogg.h"

#include <algorithm>
#include <cstring>

static uint32_t le32(const uint8_t* p) { return (uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0]; }

static const size_t kMaxPacket = 32 << 20; // comments with a cover are big

bool OggReader::page_at(size_t* at, Page* p) const
{
    size_t i = *at;
    while (i + 27 <= size_) {
        const uint8_t* h = data_ + i;
        if (memcmp(h, "OggS", 4) || h[4]) {
            // Damaged or unknown data: look for the next page.
            const void* next = memchr(h + 1, 'O', size_ - i - 1);
            if (!next)
                return false;
            i = (size_t)((const uint8_t*)next - data_);
            continue;
        }
        const int n = h[26];
        if (i + 27 + n > size_)
            return false;
        p->flags = h[5];
        p->granule = (int64_t)((uint64_t)le32(h + 10) << 32 | le32(h + 6));
        p->serial = le32(h + 14);
        p->segments = n;
        p->lacing = h + 27;
        p->body = p->end = i + 27 + n;
        for (int k = 0; k < n; k++)
            p->end += h[27 + k];
        if (p->end > size_)
            return false;
        *at = i;
        return true;
    }
    return false;
}

bool OggReader::next_page()
{
    Page p;
    while (page_at(&at_, &p)) {
        at_ = p.end;
        if (!started_) {
            started_ = true;
            serial_ = p.serial;
        } else if (p.serial != serial_) {
            continue;
        }
        page_ = p;
        body_ = p.body;
        segment_ = 0;
        // The start of a packet that continues here may be lost.
        joined_ = p.flags & 1;
        if (!joined_)
            partial_.clear();
        else if (partial_.empty())
            while (segment_ < p.segments) {
                const int n = p.lacing[segment_++];
                body_ += n;
                if (n < 255)
                    break;
            }
        return true;
    }
    return false;
}

bool OggReader::next(OggPacket* out)
{
    for (;;) {
        while (segment_ >= page_.segments)
            if (!next_page())
                return false;
        bool whole = false;
        const size_t from = body_;
        while (segment_ < page_.segments && !whole) {
            const int n = page_.lacing[segment_++];
            body_ += n;
            whole = n < 255;
        }
        if (partial_.size() + (body_ - from) > kMaxPacket)
            return false;
        partial_.insert(partial_.end(), data_ + from, data_ + body_);
        if (!whole)
            continue;
        out->data.swap(partial_);
        partial_.clear();
        // Is there another packet that ends in this page?
        bool more = false;
        for (int k = segment_; k < page_.segments; k++)
            more = more || page_.lacing[k] < 255;
        out->granule = more ? -1 : page_.granule;
        out->last = !more && (page_.flags & 4);
        return true;
    }
}

bool OggReader::skip_to(int64_t granule, int64_t* start)
{
    size_t at = at_;
    int64_t before = -1;
    size_t found = 0;
    Page p;
    while (page_at(&at, &p)) {
        if (p.serial == serial_ && p.granule >= 0) {
            if (p.granule >= granule)
                break;
            // Only a page that ends with a whole packet is a good place to continue.
            if (p.segments && p.lacing[p.segments - 1] < 255) {
                before = p.granule;
                found = p.end;
            }
        }
        at = p.end;
    }
    if (before < 0)
        return false;
    at_ = found;
    page_ = Page();
    segment_ = 0;
    partial_.clear();
    *start = before;
    return true;
}

int64_t OggReader::last_granule() const
{
    int64_t last = -1;
    size_t at = 0;
    bool first = true;
    uint32_t serial = 0;
    Page p;
    while (page_at(&at, &p)) {
        if (first)
            serial = p.serial;
        first = false;
        if (p.serial == serial && p.granule >= 0)
            last = p.granule;
        at = p.end;
    }
    return last;
}

bool OggReader::chained() const
{
    size_t at = 0;
    bool first = true, ended = false;
    uint32_t serial = 0;
    Page p;
    while (page_at(&at, &p)) {
        if (first)
            serial = p.serial;
        first = false;
        if (ended && (p.flags & 2))
            return true;
        ended = ended || (p.serial == serial && (p.flags & 4));
        at = p.end;
    }
    return false;
}

bool parse_opus_header(const uint8_t* d, size_t size, OpusHeader* out)
{
    if (size < 19 || memcmp(d, "OpusHead", 8) || (d[8] & 0xF0) || !d[9])
        return false;
    OpusHeader h;
    h.channels = d[9];
    h.skip = d[11] << 8 | d[10];
    h.gain = (int16_t)(d[17] << 8 | d[16]);
    h.family = d[18];
    if (h.family == 0) {
        if (h.channels > 2)
            return false;
        h.coupled = h.channels - 1;
        h.map[1] = 1;
    } else {
        if (size < 21u + h.channels)
            return false;
        h.streams = d[19];
        h.coupled = d[20];
        if (!h.streams || h.coupled > h.streams || h.streams + h.coupled > 255)
            return false;
        for (int i = 0; i < h.channels; i++) {
            h.map[i] = d[21 + i];
            if (h.map[i] != 255 && h.map[i] >= h.streams + h.coupled)
                return false;
        }
    }
    *out = h;
    return true;
}

int opus_packet_samples(const uint8_t* d, size_t size)
{
    if (!size)
        return 0;
    const int config = d[0] >> 3;
    static const int silk[] = {480, 960, 1920, 2880};
    const int frame = config < 12 ? silk[config & 3] : config < 16 ? 480 << (config & 1) : 120 << (config & 3);
    const int code = d[0] & 3;
    const int count = code == 0 ? 1 : code < 3 ? 2 : size < 2 ? 0 : d[1] & 63;
    return frame * count <= 5760 ? frame * count : 0;
}
