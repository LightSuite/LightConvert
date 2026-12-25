#include "hevc.h"

#include <algorithm>
#include <cstring>

namespace {

struct Bits {
    const uint8_t* p;
    size_t size, at = 0; // in bits
    bool ok = true;

    Bits(const uint8_t* data, size_t bytes) : p(data), size(bytes * 8) {}
    uint32_t bit()
    {
        if (at >= size) {
            ok = false;
            return 0;
        }
        const uint32_t v = p[at >> 3] >> (7 - (at & 7)) & 1;
        at++;
        return v;
    }
    uint32_t get(int n)
    {
        uint32_t v = 0;
        while (n-- > 0)
            v = v << 1 | bit();
        return v;
    }
    bool flag() { return bit() != 0; }
    void skip(size_t n)
    {
        ok = ok && n <= size - at;
        at = ok ? at + n : size;
    }
    uint32_t ue()
    {
        int zeros = 0;
        while (ok && !bit())
            if (++zeros > 31) {
                ok = false;
                return 0;
            }
        return (uint32_t)((1ull << zeros) - 1 + get(zeros));
    }
    // One with a limit: more than it is damage.
    int ue(int most)
    {
        const uint32_t v = ue();
        if (v > (uint32_t)most)
            ok = false;
        return ok ? (int)v : 0;
    }
    int se(int least, int most)
    {
        const int64_t k = ue(), v = k & 1 ? (k + 1) / 2 : -(k / 2);
        if (v < least || v > most)
            ok = false;
        return ok ? (int)v : 0;
    }
};

// The bytes of a piece without the ones that only avoid false start codes.
std::vector<uint8_t> plain(const uint8_t* p, size_t n)
{
    std::vector<uint8_t> out;
    out.reserve(n);
    int zeros = 0;
    for (size_t i = 0; i < n; i++) {
        if (zeros >= 2 && p[i] == 3) {
            zeros = 0;
            continue;
        }
        zeros = p[i] ? 0 : zeros + 1;
        out.push_back(p[i]);
    }
    return out;
}

int bits_for(int values) // to write a number below values
{
    int n = 0;
    while ((1 << n) < values)
        n++;
    return n;
}

const uint8_t kIntra8[64] = {16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 17, 16, 17, 16, 17, 18, 17, 18, 18, 17, 18, 21, 19, 20, 21, 20, 19, 21, 24, 22, 22, 24,
                             24, 22, 22, 24, 25, 25, 27, 30, 27, 25, 25, 29, 31, 35, 35, 31, 29, 36, 41, 44, 41, 36, 47, 54, 54, 47, 65, 70, 65, 88, 88, 115};
const uint8_t kInter8[64] = {16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 17, 17, 17, 17, 17, 18, 18, 18, 18, 18, 18, 20, 20, 20, 20, 20, 20, 20, 24, 24, 24, 24,
                             24, 24, 24, 24, 25, 25, 25, 25, 25, 25, 25, 28, 28, 28, 28, 28, 28, 33, 33, 33, 33, 33, 41, 41, 41, 41, 54, 54, 54, 71, 71, 91};

void usual_lists(HevcScaling* s)
{
    memset(s, 16, sizeof(*s));
    for (int i = 0; i < 6; i++) {
        memcpy(s->s8[i], i < 3 ? kIntra8 : kInter8, 64);
        memcpy(s->s16[i], i < 3 ? kIntra8 : kInter8, 64);
    }
    memcpy(s->s32[0], kIntra8, 64);
    memcpy(s->s32[1], kInter8, 64);
}

void read_lists(Bits& b, HevcScaling* s)
{
    usual_lists(s);
    HevcScaling usual = *s;
    for (int size = 0; size < 4 && b.ok; size++) {
        const int count = size == 3 ? 2 : 6, n = size ? 64 : 16;
        const auto row = [size](HevcScaling& from, int i) { return size == 0 ? from.s4[i] : size == 1 ? from.s8[i] : size == 2 ? from.s16[i] : from.s32[i]; };
        uint8_t* dc = size == 2 ? s->dc16 : size == 3 ? s->dc32 : nullptr;
        for (int i = 0; i < count && b.ok; i++) {
            uint8_t* to = row(*s, i);
            if (!b.flag()) {
                const int back = b.ue(i);
                memcpy(to, back ? row(*s, i - back) : row(usual, i), n);
                if (dc)
                    dc[i] = back ? dc[i - back] : 16;
                continue;
            }
            int next = 8;
            if (dc)
                dc[i] = (uint8_t)(next = b.se(-7, 247) + 8);
            for (int k = 0; k < n; k++) {
                next = (next + b.se(-128, 127) + 256) % 256;
                to[k] = (uint8_t)next;
            }
        }
    }
}

// Set number index of count. The one of a slice has the number count.
void read_set(Bits& b, int index, int count, const std::vector<HevcRefSet>& all, HevcRefSet* s, int* deltas)
{
    *s = HevcRefSet();
    if (index && b.flag()) {
        const int back = index == count ? b.ue(index - 1) + 1 : 1;
        const bool minus = b.flag();
        const int far = b.ue(32767) + 1, shift = minus ? -far : far;
        const HevcRefSet& from = all[index - back];
        const int n = from.count();
        if (deltas)
            *deltas = n;
        bool used[17], keep[17];
        for (int j = 0; j <= n; j++) {
            used[j] = b.flag();
            keep[j] = used[j] || b.flag();
        }
        int made[2] = {};
        // First the ones before, from near to far, and then the ones after.
        for (int side = 0; side < 2; side++) {
            const auto add = [&](int delta, int j) {
                if (!keep[j] || (side ? delta <= 0 : delta >= 0))
                    return;
                if (made[0] + made[1] >= 16) {
                    b.ok = false;
                    return;
                }
                s->delta[made[0] + made[1]] = delta;
                s->used[made[0] + made[1]] = used[j];
                made[side]++;
            };
            // The other side of the first one goes backwards, because its nearest is now the farthest.
            const int other = side ? 0 : from.before, others = side ? from.before : from.after, same = side ? from.before : 0, sames = side ? from.after : from.before;
            for (int j = others - 1; j >= 0; j--)
                add(from.delta[other + j] + shift, other + j);
            add(shift, n);
            for (int j = 0; j < sames; j++)
                add(from.delta[same + j] + shift, same + j);
        }
        s->before = made[0];
        s->after = made[1];
        return;
    }
    s->before = b.ue(16);
    s->after = b.ue(16 - s->before);
    for (int i = 0, delta = 0; i < s->count() && b.ok; i++) {
        if (i == s->before)
            delta = 0;
        delta += b.ue(32767) + 1;
        s->delta[i] = i < s->before ? -delta : delta;
        s->used[i] = b.flag();
    }
}

bool read_level(Bits& b, int layers)
{
    b.skip(3);
    const int profile = (int)b.get(5);
    const uint32_t like = b.get(32);
    b.skip(4 + 43 + 1 + 8);
    bool has[8] = {}, level[8] = {};
    for (int i = 0; i < layers; i++) {
        has[i] = b.flag();
        level[i] = b.flag();
    }
    if (layers)
        b.skip(2 * (8 - layers));
    for (int i = 0; i < layers; i++)
        b.skip((has[i] ? 88 : 0) + (level[i] ? 8 : 0));
    // Main, Main 10 and Main Still Picture. Some writers leave a 0 there. The ones of number 4
    // only add tools with 4:4:4, and what has the size of the usual ones is like them.
    return profile <= 4 || (like & 0x70000000);
}

std::shared_ptr<HevcSps> read_sps(const std::vector<uint8_t>& d)
{
    Bits b(d.data(), d.size());
    const auto made = std::make_shared<HevcSps>();
    HevcSps& s = *made;
    b.skip(16 + 4);
    const int layers = (int)b.get(3);
    b.skip(1);
    if (layers > 6 || !read_level(b, layers))
        return nullptr;
    s.id = b.ue(15);
    s.chroma = b.ue(3);
    s.width = 0;
    if (s.chroma != 1) // 4:2:2 and 4:4:4 belong to profiles of cameras for work
        return nullptr;
    s.width = b.ue(8192);
    s.height = b.ue(8192);
    int right = 0, bottom = 0;
    if (b.flag()) {
        s.left = b.ue(4096) * 2;
        right = b.ue(4096) * 2;
        s.top = b.ue(4096) * 2;
        bottom = b.ue(4096) * 2;
    }
    s.show_width = s.width - s.left - right;
    s.show_height = s.height - s.top - bottom;
    s.luma_bits = 8 + b.ue(2);
    s.chroma_bits = 8 + b.ue(2);
    s.poc_bits = 4 + b.ue(12);
    for (int i = b.flag() ? 0 : layers; i <= layers; i++) { // the last one is for the whole video
        s.buffers = 1 + b.ue(15);
        s.reorder = std::min(b.ue(15), s.buffers - 1);
        b.ue(); // when to show earlier: showing later gives the same
    }
    s.min_block = 3 + b.ue(3);
    s.diff_block = b.ue(3);
    s.min_transform = 2 + b.ue(3);
    s.diff_transform = b.ue(3);
    s.depth_inter = b.ue(4);
    s.depth_intra = b.ue(4);
    const int big = s.min_block + s.diff_block;
    if (!b.ok || s.show_width <= 0 || s.show_height <= 0 || big < 4 || big > 6 || s.min_transform >= s.min_block || s.min_transform + s.diff_transform > std::min(big, 5) ||
        (s.width | s.height) & ((1 << s.min_block) - 1))
        return nullptr;
    usual_lists(&s.lists);
    s.scaling = b.flag();
    if (s.scaling && b.flag())
        read_lists(b, &s.lists);
    s.amp = b.flag();
    s.sao = b.flag();
    s.pcm = b.flag();
    if (s.pcm) {
        s.pcm_luma = 1 + (int)b.get(4);
        s.pcm_chroma = 1 + (int)b.get(4);
        s.pcm_min = 3 + b.ue(2);
        s.pcm_diff = b.ue(2);
        s.pcm_no_filter = b.flag();
        if (s.pcm_luma > s.luma_bits || s.pcm_chroma > s.chroma_bits || s.pcm_min < s.min_block || s.pcm_min + s.pcm_diff > std::min(big, 5))
            return nullptr;
    }
    const int sets = b.ue(64);
    for (int i = 0; i < sets && b.ok; i++) {
        HevcRefSet set;
        read_set(b, i, sets, s.sets, &set, nullptr);
        s.sets.push_back(set);
    }
    s.distant = b.flag();
    if (s.distant) {
        const int n = b.ue(32);
        for (int i = 0; i < n && b.ok; i++) {
            s.distant_poc.push_back((int)b.get(s.poc_bits));
            s.distant_used.push_back(b.flag());
        }
    }
    s.motion = b.flag();
    s.smooth = b.flag();
    if (!b.ok)
        return nullptr;
    if (b.flag()) { // colors, and only until them
        if (b.flag() && b.get(8) == 255)
            b.skip(32);
        if (b.flag())
            b.skip(1);
        if (b.flag()) {
            b.skip(3);
            s.colors = true;
            s.full = b.flag();
            if (b.flag()) {
                s.primaries = (int)b.get(8);
                s.transfer = (int)b.get(8);
                s.matrix = (int)b.get(8);
            }
        }
    }
    return made;
}

std::shared_ptr<HevcPps> read_pps(const std::vector<uint8_t>& d)
{
    Bits b(d.data(), d.size());
    const auto made = std::make_shared<HevcPps>();
    HevcPps& p = *made;
    b.skip(16);
    p.id = b.ue(63);
    p.sps = b.ue(15);
    p.dependent = b.flag();
    p.output_flag = b.flag();
    p.extra_bits = (int)b.get(3);
    p.hide_signs = b.flag();
    p.cabac_init = b.flag();
    p.ref0 = 1 + b.ue(14);
    p.ref1 = 1 + b.ue(14);
    p.qp = b.se(-62, 25);
    p.constrained = b.flag();
    p.skip = b.flag();
    p.qp_delta = b.flag();
    p.qp_depth = p.qp_delta ? b.ue(3) : 0;
    p.cb = b.se(-12, 12);
    p.cr = b.se(-12, 12);
    p.slice_chroma = b.flag();
    p.weighted = b.flag();
    p.biweighted = b.flag();
    p.bypass = b.flag();
    p.tiles = b.flag();
    p.sync = b.flag();
    if (p.tiles) {
        const int columns = b.ue(19), rows = b.ue(21);
        p.columns.resize(columns);
        p.rows.resize(rows);
        p.uniform = b.flag();
        if (!p.uniform)
            for (std::vector<int>* sizes : {&p.columns, &p.rows})
                for (int& v : *sizes)
                    v = 1 + b.ue(8191);
        p.across_tiles = b.flag();
    }
    p.across_slices = b.flag();
    if (b.flag()) {
        p.deblock_override = b.flag();
        p.no_deblock = b.flag();
        if (!p.no_deblock) {
            p.beta = b.se(-6, 6);
            p.tc = b.se(-6, 6);
        }
    }
    p.scaling = b.flag();
    if (p.scaling)
        read_lists(b, &p.lists);
    p.lists_change = b.flag();
    p.merge = b.ue(4);
    p.slice_extension = b.flag();
    return b.ok ? made : nullptr;
}

// The sizes of all the tiles, in blocks. False when they do not fit in the picture.
bool tile_sizes(std::vector<int>* sizes, bool uniform, int blocks)
{
    const int n = (int)sizes->size() + 1;
    if (n > blocks)
        return false;
    int used = 0;
    if (uniform)
        for (int i = 0; i < n - 1; i++)
            (*sizes)[i] = (i + 1) * blocks / n - i * blocks / n;
    for (const int v : *sizes)
        used += v;
    sizes->push_back(blocks - used);
    return used < blocks;
}

} // namespace

// ---- Which pictures are there ----

std::shared_ptr<const HevcSps> HevcReader::any_sps() const
{
    for (const auto& p : pps_)
        if (p && sps_[p->sps])
            return sps_[p->sps];
    for (const auto& s : sps_)
        if (s)
            return s;
    return nullptr;
}

int HevcReader::find(int poc, int mask) const
{
    for (int i = 0; i < kHevcSlots; i++)
        if (slots_[i].used && slots_[i].ref && (slots_[i].poc & mask) == poc)
            return i;
    return -1;
}

bool HevcReader::show_next(std::vector<int>* to)
{
    Slot* first = nullptr;
    for (Slot& s : slots_)
        if (s.used && s.show && (!first || s.poc < first->poc))
            first = &s;
    if (!first)
        return false;
    first->show = false;
    first->used = first->ref;
    to->push_back((int)(first - slots_));
    return true;
}

bool HevcReader::too_many(const HevcSps& sps) const
{
    int waiting = 0;
    for (const Slot& s : slots_)
        waiting += s.used && s.show;
    return waiting > sps.reorder;
}

void HevcReader::end(std::vector<int>* show)
{
    while (show_next(show)) {
    }
    forget();
}

void HevcReader::forget()
{
    for (Slot& s : slots_)
        s = Slot();
    start_ = true;
    drawing_ = false;
}

bool HevcReader::first_slice(const uint8_t* p, size_t n, std::vector<HevcPicture>* out)
{
    const std::vector<uint8_t> head = plain(p, std::min<size_t>(n, 2048));
    Bits b(head.data(), head.size());
    b.skip(1);
    const int type = (int)b.get(6);
    b.skip(6);
    const bool lowest = b.get(3) == 1;
    b.skip(1);
    HevcPicture pic;
    pic.irap = type >= 16 && type <= 23;
    pic.idr = type == 19 || type == 20;
    if (pic.irap)
        b.skip(1); // to lose the pictures that were not shown yet, and nobody wants that
    const auto pps = pps_[b.ue(63)];
    if (!b.ok || !pps || !sps_[pps->sps])
        return false;

    if (start_ && !pic.irap)
        return true; // nothing can be drawn until one that is whole
    const bool fresh = pic.irap && (type <= 20 || start_);
    if (pic.irap)
        skip_leading_ = fresh;
    if ((type == 8 || type == 9) && skip_leading_)
        return true; // it needs pictures of before the start
    if (fresh) {
        while (show_next(&pic.show_first)) {
        }
        for (Slot& s : slots_)
            s = Slot();
        now_ = sps_[pps->sps];
    } else if (pps->sps != now_->id) {
        return false;
    }
    start_ = false;
    const HevcSps& s = *now_;
    pic.sps = now_;
    const auto mine = std::make_shared<HevcPps>(*pps);
    const int big = s.min_block + s.diff_block, unit = (1 << big) - 1;
    if (mine->tiles && (!tile_sizes(&mine->columns, mine->uniform, (s.width + unit) >> big) || !tile_sizes(&mine->rows, mine->uniform, (s.height + unit) >> big)))
        return false;
    pic.pps = mine;

    b.skip(pps->extra_bits);
    b.ue(2);
    const bool show = (!pps->output_flag || b.flag());
    HevcRefSet set;
    std::vector<int> far_poc;
    std::vector<bool> far_used, far_whole;
    if (!pic.idr) {
        const int low = (int)b.get(s.poc_bits), range = 1 << s.poc_bits, before = base_poc_ & (range - 1);
        int high = base_poc_ - before;
        if (fresh)
            high = 0;
        else if (low < before && before - low >= range / 2)
            high += range;
        else if (low > before && low - before > range / 2)
            high -= range;
        pic.poc = high + low;
        if (std::abs(pic.poc) > 1 << 30)
            return false;
        const int sets = (int)s.sets.size();
        if (!b.flag()) {
            const size_t from = b.at;
            read_set(b, sets, sets, s.sets, &set, &pic.set_deltas);
            pic.set_bits = (int)(b.at - from);
        } else {
            const int index = (int)b.get(bits_for(sets));
            if (index >= sets)
                return false;
            set = s.sets[index];
        }
        if (s.distant) {
            const int known = (int)s.distant_poc.size(), listed = known ? b.ue(known) : 0, all = listed + b.ue(16);
            int64_t back = 0;
            for (int i = 0; i < all && b.ok; i++) {
                int poc = 0;
                bool used = false;
                if (i < listed) {
                    const int k = (int)b.get(bits_for(known));
                    if (k >= known)
                        return false;
                    poc = s.distant_poc[k];
                    used = s.distant_used[k];
                } else {
                    poc = (int)b.get(s.poc_bits);
                    used = b.flag();
                }
                const bool whole = b.flag();
                if (i == 0 || i == listed)
                    back = 0;
                if (whole) {
                    back += b.ue();
                    poc = (int)((int64_t)pic.poc - back * range - low + poc);
                }
                far_poc.push_back(poc);
                far_used.push_back(used);
                far_whole.push_back(whole);
            }
        }
    }
    if (!b.ok)
        return false;
    // Only the pictures of the lowest layer that others can need count for the next numbers.
    if (lowest && !(type < 16 && type % 2 == 0) && !(type >= 6 && type <= 9))
        base_poc_ = pic.poc;

    // The pictures that this one and the next ones need. The others are free.
    memset(pic.before, 255, sizeof(pic.before));
    memset(pic.after, 255, sizeof(pic.after));
    memset(pic.distant, 255, sizeof(pic.distant));
    int have[3] = {};
    bool keep[kHevcSlots] = {};
    const auto need = [&](int slot, bool distant, bool used, int side) {
        if (slot < 0) {
            if (!used)
                return true;
            // It is lost. The one that is closest is better than nothing.
            damaged = true;
            for (int i = 0; i < kHevcSlots; i++)
                if (slots_[i].used && slots_[i].ref && (slot < 0 || std::abs(slots_[i].poc - pic.poc) < std::abs(slots_[slot].poc - pic.poc)))
                    slot = i;
            if (slot < 0)
                return false;
        }
        keep[slot] = true;
        size_t at = 0;
        while (at < pic.refs.size() && pic.refs[at].slot != slot)
            at++;
        if (at == pic.refs.size()) {
            if (at == 15)
                return false;
            pic.refs.push_back({slot, slots_[slot].poc, false});
        }
        pic.refs[at].distant |= distant;
        if (!used)
            return true;
        if (have[side] == 8)
            return false;
        (side == 0 ? pic.before : side == 1 ? pic.after : pic.distant)[have[side]++] = (uint8_t)at;
        return true;
    };
    bool good = true;
    if (!fresh) {
        std::vector<int> found; // before anything changes
        for (size_t i = 0; i < far_poc.size(); i++)
            found.push_back(find(far_poc[i], far_whole[i] ? -1 : (1 << s.poc_bits) - 1));
        for (size_t i = 0; i < found.size(); i++) {
            if (found[i] >= 0)
                slots_[found[i]].distant = true;
            good = good && need(found[i], true, far_used[i], 2);
        }
        for (int i = 0; i < set.count(); i++) {
            const int slot = find(pic.poc + set.delta[i], -1);
            good = good && need(slot >= 0 && slots_[slot].distant ? -1 : slot, false, set.used[i], i < set.before ? 0 : 1);
        }
    }
    if (!good) {
        // This one cannot be drawn, but the next ones maybe.
        damaged = true;
        return true;
    }
    for (int i = 0; i < kHevcSlots; i++) {
        slots_[i].ref = slots_[i].used && keep[i];
        slots_[i].used = slots_[i].ref || slots_[i].show;
    }

    // A place for it, showing the ones that wait if there is no other way.
    const auto free_slot = [&] {
        int used = 0, first = -1;
        for (int i = 0; i < kHevcSlots; i++)
            if (slots_[i].used)
                used++;
            else if (first < 0)
                first = i;
        return used < s.buffers ? first : -1;
    };
    while (too_many(s) || free_slot() < 0) {
        if (show_next(&pic.show_first))
            continue;
        if (free_slot() >= 0)
            break;
        // More references than it promised.
        damaged = true;
        return true;
    }
    pic.slot = free_slot();
    Slot& mine_slot = slots_[pic.slot];
    mine_slot = Slot();
    mine_slot.poc = pic.poc;
    mine_slot.used = mine_slot.ref = true;
    mine_slot.show = show;
    while (too_many(s) && show_next(&pic.show)) {
    }
    pic.slices.push_back({p, n});
    out->push_back(std::move(pic));
    drawing_ = true;
    return true;
}

bool HevcReader::piece(const uint8_t* p, size_t n, std::vector<HevcPicture>* out)
{
    while (n && !p[n - 1])
        n--;
    if (n < 3 || p[0] & 0x80)
        return true;
    const int type = p[0] >> 1 & 63, layer = (p[0] & 1) << 5 | p[1] >> 3;
    if (layer || !(p[1] & 7))
        return true;
    if (type <= 9 || (type >= 16 && type <= 21)) {
        if (p[2] & 0x80) {
            drawing_ = false;
            return first_slice(p, n, out);
        }
        if (drawing_ && !out->empty())
            out->back().slices.push_back({p, n});
        return true;
    }
    if (type == 33) {
        if (n > 65536)
            return false;
        const auto s = read_sps(plain(p, n));
        if (!s)
            return false;
        // Many files repeat it, and only another one needs a new decoder.
        s->raw.assign(p, p + n);
        if (!sps_[s->id] || sps_[s->id]->raw != s->raw)
            sps_[s->id] = s;
    } else if (type == 34) {
        if (n > 65536)
            return false;
        const auto q = read_pps(plain(p, n));
        if (!q)
            return false;
        pps_[q->id] = q;
    } else if (type == 36 || type == 37) {
        start_ = true;
        drawing_ = false;
    }
    return true;
}

bool HevcReader::read(const uint8_t* data, size_t size, std::vector<HevcPicture>* out)
{
    drawing_ = false;
    size_t from = 0;
    bool any = false;
    for (size_t i = 0; i + 3 <= size;) {
        const uint8_t* zero = (const uint8_t*)memchr(data + i, 0, size - i - 2);
        if (!zero)
            break;
        i = (size_t)(zero - data);
        if (data[i + 1] || data[i + 2] != 1) {
            i++;
            continue;
        }
        if (any && !piece(data + from, i - from, out))
            return false;
        any = true;
        i = from = i + 3;
    }
    return !any || piece(data + from, size - from, out);
}

bool HevcReader::read_sized(const uint8_t* data, size_t size, int size_bytes, std::vector<HevcPicture>* out)
{
    drawing_ = false;
    for (size_t at = 0; at + (size_t)size_bytes <= size;) {
        size_t n = 0;
        for (int i = 0; i < size_bytes; i++)
            n = n << 8 | data[at++];
        if (n > size - at)
            return false;
        if (!piece(data + at, n, out))
            return false;
        at += n;
    }
    return true;
}

bool hevc_headers(const uint8_t* d, size_t size, std::vector<uint8_t>* out, int* size_bytes)
{
    if (size < 23 || (d[21] & 3) == 2)
        return false;
    *size_bytes = (d[21] & 3) + 1;
    size_t at = 23;
    for (int kinds = d[22]; kinds--;) {
        if (at + 3 > size)
            return false;
        int count = d[at + 1] << 8 | d[at + 2];
        at += 3;
        while (count--) {
            if (at + 2 > size)
                return false;
            const size_t n = (size_t)(d[at] << 8 | d[at + 1]);
            at += 2;
            if (n > size - at)
                return false;
            out->insert(out->end(), {0, 0, 1});
            out->insert(out->end(), d + at, d + at + n);
            at += n;
        }
    }
    return true;
}
