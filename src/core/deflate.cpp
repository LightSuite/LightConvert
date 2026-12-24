#include "deflate.h"

#include <algorithm>
#include <cstring>
#include <vector>

// ---- Checksums ----

static uint32_t g_crc[8][256];

static bool make_crc_tables()
{
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++)
            c = c & 1 ? 0xEDB88320u ^ c >> 1 : c >> 1;
        g_crc[0][i] = c;
    }
    for (int t = 1; t < 8; t++)
        for (uint32_t i = 0; i < 256; i++)
            g_crc[t][i] = g_crc[t - 1][i] >> 8 ^ g_crc[0][g_crc[t - 1][i] & 255];
    return true;
}

uint32_t crc32(uint32_t crc, const void* data, size_t size)
{
    static const bool ready = make_crc_tables();
    (void)ready;
    const uint8_t* p = (const uint8_t*)data;
    uint32_t c = ~crc;
    for (; size >= 8; size -= 8, p += 8) {
        uint32_t a, b;
        memcpy(&a, p, 4);
        memcpy(&b, p + 4, 4);
        a ^= c;
        c = g_crc[7][a & 255] ^ g_crc[6][a >> 8 & 255] ^ g_crc[5][a >> 16 & 255] ^ g_crc[4][a >> 24] ^
            g_crc[3][b & 255] ^ g_crc[2][b >> 8 & 255] ^ g_crc[1][b >> 16 & 255] ^ g_crc[0][b >> 24];
    }
    while (size--)
        c = g_crc[0][(c ^ *p++) & 255] ^ c >> 8;
    return ~c;
}

uint32_t adler32(uint32_t adler, const void* data, size_t size)
{
    const uint8_t* p = (const uint8_t*)data;
    uint32_t a = adler & 0xFFFF, b = adler >> 16;
    while (size) {
        const size_t n = size < 5552 ? size : 5552;
        for (size_t i = 0; i < n; i++) {
            a += p[i];
            b += a;
        }
        a %= 65521;
        b %= 65521;
        p += n;
        size -= n;
    }
    return b << 16 | a;
}

uint32_t adler32_join(uint32_t a, uint32_t b, uint64_t size)
{
    const uint64_t m = 65521, a1 = a & 0xFFFF, b1 = a >> 16, a2 = b & 0xFFFF, b2 = b >> 16;
    const uint64_t s = (a1 + a2 + m - 1) % m;
    return (uint32_t)((b1 + b2 + size % m * (a1 + m - 1)) % m << 16 | s);
}

// ---- Tables of the format ----

static const uint16_t kLenBase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const uint8_t kLenExtra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const uint16_t kDistBase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
static const uint8_t kDistExtra[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
static const uint8_t kClOrder[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};

static uint32_t reverse_bits(uint32_t v, int n)
{
    uint32_t r = 0;
    while (n--) {
        r = r << 1 | (v & 1);
        v >>= 1;
    }
    return r;
}

// ---- Inflate ----

namespace {

const int kFastBits = 10;

// Codes up to kFastBits come from a table. Longer ones are rare and go bit by bit.
struct Huffman {
    uint16_t fast[1 << kFastBits]; // symbol << 4 | length
    uint16_t count[16];
    uint16_t symbol[288];

    // False when the lengths do not describe a usable code.
    bool build(const uint8_t* length, int n)
    {
        memset(count, 0, sizeof count);
        memset(fast, 0, sizeof fast);
        for (int i = 0; i < n; i++)
            count[length[i]]++;
        const int used = n - count[0];
        count[0] = 0;
        int left = 1;
        for (int i = 1; i < 16; i++) {
            left = left * 2 - count[i];
            if (left < 0)
                return false;
        }
        // Incomplete codes are only valid with a single code.
        if (left > 0 && used > 1)
            return false;
        uint16_t offset[16], next[16];
        offset[1] = 0;
        next[1] = 0;
        for (int i = 1; i < 15; i++) {
            offset[i + 1] = (uint16_t)(offset[i] + count[i]);
            next[i + 1] = (uint16_t)((next[i] + count[i]) << 1);
        }
        for (int i = 0; i < n; i++) {
            const int len = length[i];
            if (!len)
                continue;
            symbol[offset[len]++] = (uint16_t)i;
            const uint32_t code = next[len]++;
            if (len <= kFastBits)
                for (uint32_t k = reverse_bits(code, len); k < (1u << kFastBits); k += 1u << len)
                    fast[k] = (uint16_t)(i << 4 | len);
        }
        return true;
    }
};

struct Inflater {
    const ByteSource& in;
    const ByteSink& out;
    uint64_t limit;
    uint64_t bits = 0;
    int nbits = 0;
    int fake = 0; // zero bytes added after the end of the input
    uint8_t ibuf[16384];
    size_t ipos = 0, iend = 0;
    uint64_t taken = 0;
    bool eof = false;
    std::unique_ptr<uint8_t[]> win;
    size_t opos = 0, flushed = 0;
    uint64_t total = 0;
    Huffman lit, dist;

    static const size_t kKeep = 32768, kRoom = 131072;

    Inflater(const ByteSource& i, const ByteSink& o, uint64_t l) : in(i), out(o), limit(l), win(new uint8_t[kKeep + kRoom + 258]) {}

    void more()
    {
        ipos = 0;
        iend = eof ? 0 : in(ibuf, sizeof ibuf);
        eof = eof || iend == 0;
        taken += iend;
    }

    // At least 48 bits, with zeros after the end of the input.
    void refill()
    {
        if (iend - ipos >= 8) {
            uint64_t w;
            memcpy(&w, ibuf + ipos, 8);
            bits |= w << nbits;
            const int n = (63 - nbits) >> 3;
            ipos += n;
            nbits += n * 8;
            return;
        }
        while (nbits <= 48) {
            if (ipos == iend)
                more();
            if (ipos < iend)
                bits |= (uint64_t)ibuf[ipos++] << nbits;
            else
                fake++;
            nbits += 8;
        }
    }
    uint32_t take(int n)
    {
        const uint32_t v = (uint32_t)(bits & ((1ull << n) - 1));
        bits >>= n;
        nbits -= n;
        return v;
    }
    int decode(const Huffman& h)
    {
        const uint16_t e = h.fast[bits & ((1 << kFastBits) - 1)];
        if (e) {
            bits >>= e & 15;
            nbits -= e & 15;
            return e >> 4;
        }
        int code = 0, first = 0, index = 0;
        uint64_t b = bits;
        for (int len = 1; len < 16; len++) {
            code |= (int)(b & 1);
            b >>= 1;
            const int n = h.count[len];
            if (code - n < first) {
                bits >>= len;
                nbits -= len;
                return h.symbol[index + (code - first)];
            }
            index += n;
            first = (first + n) << 1;
            code <<= 1;
        }
        return -1;
    }

    InflateStatus flush()
    {
        total += opos - flushed;
        if (total > limit)
            return InflateStatus::TooBig;
        if (opos > flushed && !out(win.get() + flushed, opos - flushed))
            return InflateStatus::Stopped;
        if (opos > kKeep) {
            memmove(win.get(), win.get() + opos - kKeep, kKeep);
            opos = kKeep;
        }
        flushed = opos;
        return InflateStatus::Ok;
    }

    InflateStatus stored()
    {
        take(nbits & 7);
        refill();
        const uint32_t len = take(16), inv = take(16);
        if ((len ^ inv) != 0xFFFF)
            return InflateStatus::Bad;
        for (uint32_t left = len; left;) {
            if (opos >= kKeep + kRoom) {
                const InflateStatus s = flush();
                if (s != InflateStatus::Ok)
                    return s;
            }
            if (nbits >= 8) {
                win[opos++] = (uint8_t)take(8);
                left--;
                continue;
            }
            bits = 0; // less than a byte is left, and it was aligned
            nbits = 0;
            if (ipos == iend)
                more();
            if (eof || fake)
                return InflateStatus::Bad;
            const size_t n = std::min({(size_t)left, iend - ipos, kKeep + kRoom - opos});
            memcpy(win.get() + opos, ibuf + ipos, n);
            opos += n;
            ipos += n;
            left -= (uint32_t)n;
        }
        return fake * 8 > nbits ? InflateStatus::Bad : InflateStatus::Ok;
    }

    bool read_codes()
    {
        refill();
        const int nlit = (int)take(5) + 257, ndist = (int)take(5) + 1, ncl = (int)take(4) + 4;
        if (nlit > 286 || ndist > 30)
            return false;
        uint8_t len[320] = {};
        for (int i = 0; i < ncl; i++) {
            refill();
            len[kClOrder[i]] = (uint8_t)take(3);
        }
        if (!lit.build(len, 19))
            return false;
        memset(len, 0, sizeof len);
        for (int i = 0; i < nlit + ndist;) {
            refill();
            const int s = decode(lit);
            if (s < 0 || fake * 8 > nbits)
                return false;
            if (s < 16) {
                len[i++] = (uint8_t)s;
                continue;
            }
            if (s == 16 && i == 0)
                return false;
            const uint8_t v = s == 16 ? len[i - 1] : 0;
            int n = s == 16 ? 3 + (int)take(2) : s == 17 ? 3 + (int)take(3) : 11 + (int)take(7);
            if (i + n > nlit + ndist)
                return false;
            while (n--)
                len[i++] = v;
        }
        if (!len[256])
            return false;
        uint8_t dlen[30] = {};
        memcpy(dlen, len + nlit, ndist);
        return lit.build(len, nlit) && dist.build(dlen, ndist);
    }

    InflateStatus codes()
    {
        for (;;) {
            if (opos >= kKeep + kRoom - 4) {
                const InflateStatus s = flush();
                if (s != InflateStatus::Ok)
                    return s;
            }
            refill();
            int s = decode(lit);
            if (s < 256) {
                if (s < 0)
                    return InflateStatus::Bad;
                win[opos++] = (uint8_t)s;
                // One refill is enough for three literals.
                s = decode(lit);
                if (s < 256) {
                    if (s < 0)
                        return InflateStatus::Bad;
                    win[opos++] = (uint8_t)s;
                    if (fake * 8 > nbits)
                        return InflateStatus::Bad;
                    continue;
                }
                refill();
            }
            if (s == 256)
                return fake * 8 > nbits ? InflateStatus::Bad : InflateStatus::Ok;
            s -= 257;
            if (s >= 29)
                return InflateStatus::Bad;
            const size_t len = kLenBase[s] + take(kLenExtra[s]);
            const int d = decode(dist);
            if (d < 0 || d >= 30)
                return InflateStatus::Bad;
            const size_t back = kDistBase[d] + take(kDistExtra[d]);
            if (back > opos || fake * 8 > nbits)
                return InflateStatus::Bad;
            uint8_t* to = win.get() + opos;
            const uint8_t* from = to - back;
            if (back >= len) {
                memcpy(to, from, len);
            } else {
                for (size_t i = 0; i < len; i++)
                    to[i] = from[i];
            }
            opos += len;
        }
    }

    InflateStatus run(uint64_t* used)
    {
        for (bool last = false; !last;) {
            refill();
            last = take(1);
            const uint32_t type = take(2);
            InflateStatus s = InflateStatus::Bad;
            if (type == 0) {
                s = stored();
            } else if (type == 1) {
                uint8_t len[288];
                memset(len, 8, 144);
                memset(len + 144, 9, 112);
                memset(len + 256, 7, 24);
                memset(len + 280, 8, 8);
                lit.build(len, 288);
                memset(len, 5, 30);
                // Two codes never appear, so the code is not complete. Build it as if it was.
                len[30] = len[31] = 5;
                dist.build(len, 32);
                s = codes();
            } else if (type == 2 && read_codes()) {
                s = codes();
            }
            if (s != InflateStatus::Ok)
                return s;
        }
        if (used)
            *used = taken - (iend - ipos) - (uint64_t)(nbits / 8 - fake);
        return flush();
    }
};

} // namespace

InflateStatus inflate(const ByteSource& in, const ByteSink& out, uint64_t limit, uint64_t* used)
{
    std::unique_ptr<Inflater> i(new Inflater(in, out, limit));
    return i->run(used);
}

InflateStatus inflate(const void* data, size_t size, const ByteSink& out, uint64_t limit, uint64_t* used)
{
    const uint8_t* p = (const uint8_t*)data;
    return inflate(
        [&](uint8_t* to, size_t n) {
            n = n < size ? n : size;
            memcpy(to, p, n);
            p += n;
            size -= n;
            return n;
        },
        out, limit, used);
}

// ---- Deflate ----

namespace {

const int kWindow = 32768, kMinMatch = 4, kMaxMatch = 258, kHashBits = 15;
const size_t kBuffer = 262144;    // new data kept besides the window
const size_t kMaxTokens = 32768;  // of one block

// Lengths of the best prefix code with a limit, from the frequency of each symbol.
void code_lengths(const uint32_t* freq, int n, int limit, uint8_t* out)
{
    struct Leaf { uint32_t freq; uint16_t sym; };
    Leaf leaf[288];
    int used = 0;
    memset(out, 0, n);
    for (int i = 0; i < n; i++)
        if (freq[i])
            leaf[used++] = {freq[i], (uint16_t)i};
    if (used <= 1) {
        if (used)
            out[leaf[0].sym] = 1;
        return;
    }
    std::sort(leaf, leaf + used, [](const Leaf& a, const Leaf& b) { return a.freq != b.freq ? a.freq < b.freq : a.sym < b.sym; });

    // Two queues: the leaves, already sorted, and the nodes, which come out sorted.
    uint32_t weight[288];
    uint16_t parent[576];
    int li = 0, ni = 0;
    for (int k = 0; k < used - 1; k++) {
        uint32_t sum = 0;
        for (int side = 0; side < 2; side++) {
            const bool take_leaf = li < used && (ni >= k || leaf[li].freq <= weight[ni]);
            sum += take_leaf ? leaf[li].freq : weight[ni];
            parent[take_leaf ? li++ : 288 + ni++] = (uint16_t)k;
        }
        weight[k] = sum;
    }
    int depth[288];
    int count[33] = {};
    depth[used - 2] = 0;
    for (int k = used - 3; k >= 0; k--)
        depth[k] = depth[parent[288 + k]] + 1;
    for (int i = 0; i < used; i++)
        count[std::min(depth[parent[i]] + 1, limit)]++;
    // Codes that were too long were cut, so make room for them again.
    int total = 0;
    for (int i = limit; i > 0; i--)
        total += count[i] << (limit - i);
    while (total > 1 << limit) {
        count[limit]--;
        for (int i = limit - 1; i > 0; i--)
            if (count[i]) {
                count[i]--;
                count[i + 1] += 2;
                break;
            }
        total--;
    }
    int at = 0;
    for (int len = limit; len > 0; len--)
        for (int k = 0; k < count[len]; k++)
            out[leaf[at++].sym] = (uint8_t)len;
}

void make_codes(const uint8_t* len, int n, uint16_t* code)
{
    int count[16] = {}, next[16] = {};
    for (int i = 0; i < n; i++)
        count[len[i]]++;
    count[0] = 0;
    for (int i = 1; i < 16; i++)
        next[i] = (next[i - 1] + count[i - 1]) << 1;
    for (int i = 0; i < n; i++)
        code[i] = len[i] ? (uint16_t)reverse_bits((uint32_t)next[len[i]]++, len[i]) : 0;
}

int length_symbol(int len)
{
    int s = 28;
    while (kLenBase[s] > len)
        s--;
    return s;
}

int distance_symbol(int dist)
{
    if (dist <= 4)
        return dist - 1;
    const int d = dist - 1, high = 31 - __builtin_clz((unsigned)d);
    return high * 2 + (d >> (high - 1) & 1);
}

} // namespace

struct Deflater::State {
    ByteSink sink;
    int chain, nice;
    bool ok = true;
    bool piece = false;          // something else comes after the end
    std::vector<uint8_t> buf;    // window and new data
    size_t start = 0, end = 0;   // new data in buf
    uint32_t head[1 << kHashBits]; // position + 1 in buf; 0 is none
    uint32_t prev[kWindow];
    std::vector<uint32_t> tokens; // literal, or length << 16 | distance
    uint32_t lit_freq[288], dist_freq[30];
    uint8_t len_symbol[kMaxMatch + 1];
    uint8_t out[65536];
    size_t olen = 0;
    uint64_t bits = 0;
    int nbits = 0;

    void put(uint32_t v, int n)
    {
        bits |= (uint64_t)v << nbits;
        nbits += n;
        if (nbits >= 32) {
            if (olen + 4 > sizeof out)
                flush();
            memcpy(out + olen, &bits, 4);
            olen += 4;
            bits >>= 32;
            nbits -= 32;
        }
    }
    void align()
    {
        while (nbits > 0) {
            if (olen == sizeof out)
                flush();
            out[olen++] = (uint8_t)bits;
            bits >>= 8;
            nbits -= 8;
        }
        nbits = 0;
        bits = 0;
    }
    void flush()
    {
        ok = ok && (!olen || sink(out, olen));
        olen = 0;
    }

    uint32_t hash(size_t at) const
    {
        uint32_t v;
        memcpy(&v, buf.data() + at, 4);
        return v * 2654435761u >> (32 - kHashBits);
    }
    void insert(size_t at)
    {
        const uint32_t h = hash(at);
        prev[at & (kWindow - 1)] = head[h];
        head[h] = (uint32_t)at + 1;
    }

    // Longest match for at. Returns its length, or 0.
    int find(size_t at, int best, int* dist) const
    {
        const uint8_t* d = buf.data();
        const int most = (int)std::min<size_t>(kMaxMatch, end - at);
        int found = 0;
        uint32_t c = head[hash(at)];
        for (int n = chain; c && n; n--) {
            const size_t from = c - 1;
            if (at - from > kWindow - 1)
                break;
            if (best < most && d[from + best] == d[at + best]) {
                int k = 0;
                while (k + 8 <= most) {
                    uint64_t a, b;
                    memcpy(&a, d + from + k, 8);
                    memcpy(&b, d + at + k, 8);
                    if (a != b) {
                        k += __builtin_ctzll(a ^ b) >> 3;
                        break;
                    }
                    k += 8;
                }
                while (k < most && d[from + k] == d[at + k])
                    k++;
                if (k > best) {
                    best = found = k;
                    *dist = (int)(at - from);
                    if (k >= nice || k == most)
                        break;
                }
            }
            c = prev[from & (kWindow - 1)];
            if (c > from)
                break; // overwritten
        }
        return found;
    }

    void literal(uint8_t c)
    {
        tokens.push_back(c);
        lit_freq[c]++;
    }
    void match(int len, int dist)
    {
        tokens.push_back((uint32_t)len << 16 | (uint32_t)dist);
        lit_freq[257 + len_symbol[len]]++;
        dist_freq[distance_symbol(dist)]++;
    }

    void begin_block()
    {
        tokens.clear();
        memset(lit_freq, 0, sizeof lit_freq);
        memset(dist_freq, 0, sizeof dist_freq);
        lit_freq[256] = 1;
    }

    void write_stored(const uint8_t* d, size_t n, bool last)
    {
        do {
            const size_t k = std::min<size_t>(n, 65535);
            put(last && k == n, 1);
            put(0, 2);
            align();
            put((uint32_t)k, 16);
            put((uint32_t)k ^ 0xFFFF, 16);
            align();
            flush();
            ok = ok && (!k || sink(d, k));
            d += k;
            n -= k;
        } while (n);
    }

    void write_block(const uint8_t* raw, size_t raw_size, bool last)
    {
        last = last && !piece;
        uint8_t len[288 + 30], cl_len[19];
        uint16_t lit_code[288], dist_code[30], cl_code[19];
        code_lengths(lit_freq, 286, 15, len);
        code_lengths(dist_freq, 30, 15, len + 288);
        int nlit = 286, ndist = 30;
        while (nlit > 257 && !len[nlit - 1])
            nlit--;
        while (ndist > 1 && !len[288 + ndist - 1])
            ndist--;
        memmove(len + nlit, len + 288, ndist);

        // The lengths, packed with their own code.
        uint8_t sym[320], extra[320];
        int nsym = 0;
        uint32_t cl_freq[19] = {};
        for (int i = 0; i < nlit + ndist;) {
            int run = 1;
            while (i + run < nlit + ndist && len[i + run] == len[i])
                run++;
            const int step = run;
            if (!len[i]) {
                while (run >= 3) {
                    const int n = std::min(run, 138);
                    sym[nsym] = n < 11 ? 17 : 18;
                    extra[nsym++] = (uint8_t)(n < 11 ? n - 3 : n - 11);
                    run -= n;
                }
            } else if (run > 3) {
                sym[nsym++] = len[i];
                run--;
                while (run >= 3) {
                    const int n = std::min(run, 6);
                    sym[nsym] = 16;
                    extra[nsym++] = (uint8_t)(n - 3);
                    run -= n;
                }
            }
            while (run--)
                sym[nsym++] = len[i];
            i += step;
        }
        for (int i = 0; i < nsym; i++)
            cl_freq[sym[i]]++;
        code_lengths(cl_freq, 19, 7, cl_len);
        int ncl = 19;
        while (ncl > 4 && !cl_len[kClOrder[ncl - 1]])
            ncl--;

        uint64_t size = 17 + 3 * ncl;
        for (int i = 0; i < nsym; i++)
            size += cl_len[sym[i]] + (sym[i] == 16 ? 2 : sym[i] == 17 ? 3 : sym[i] == 18 ? 7 : 0);
        for (int i = 0; i < nlit; i++)
            size += (uint64_t)lit_freq[i] * (len[i] + (i > 256 ? kLenExtra[i - 257] : 0));
        for (int i = 0; i < ndist; i++)
            size += (uint64_t)dist_freq[i] * (len[nlit + i] + kDistExtra[i]);
        if (size / 8 >= raw_size + 5 * (raw_size / 65535 + 1)) {
            write_stored(raw, raw_size, last);
            return;
        }

        make_codes(cl_len, 19, cl_code);
        make_codes(len, nlit, lit_code);
        make_codes(len + nlit, ndist, dist_code);
        put(last, 1);
        put(2, 2);
        put(nlit - 257, 5);
        put(ndist - 1, 5);
        put(ncl - 4, 4);
        for (int i = 0; i < ncl; i++)
            put(cl_len[kClOrder[i]], 3);
        for (int i = 0; i < nsym; i++) {
            put(cl_code[sym[i]], cl_len[sym[i]]);
            if (sym[i] >= 16)
                put(extra[i], sym[i] == 16 ? 2 : sym[i] == 17 ? 3 : 7);
        }
        for (const uint32_t t : tokens) {
            if (t < 256) {
                put(lit_code[t], len[t]);
                continue;
            }
            const int l = (int)(t >> 16), d = (int)(t & 0xFFFF), ls = len_symbol[l], ds = distance_symbol(d);
            put(lit_code[257 + ls], len[257 + ls]);
            put(l - kLenBase[ls], kLenExtra[ls]);
            put(dist_code[ds], len[nlit + ds]);
            put(d - kDistBase[ds], kDistExtra[ds]);
        }
        put(lit_code[256], len[256]);
    }

    // Compresses the new data. Without last, some bytes wait for more data.
    void compress(bool last)
    {
        const size_t stop = last ? end : end - std::min<size_t>(end - start, kMaxMatch + kMinMatch);
        size_t at = start, block = start;
        begin_block();
        int held = 0, held_dist = 0; // match of the byte before
        while (at < stop) {
            int dist = 0, len = 0;
            const bool can = end - at >= (size_t)kMinMatch;
            if (can) {
                if (held < nice)
                    len = find(at, std::max(held, kMinMatch - 1), &dist);
                insert(at);
            }
            if (held) {
                if (len > held) {
                    literal(buf[at - 1]);
                    held = len;
                    held_dist = dist;
                    at++;
                } else {
                    match(held, held_dist);
                    const size_t next = at - 1 + held;
                    for (at++; at < next; at++)
                        if (end - at >= (size_t)kMinMatch)
                            insert(at);
                    held = 0;
                }
            } else if (len) {
                held = len;
                held_dist = dist;
                at++;
            } else {
                literal(buf[at++]);
            }
            if (tokens.size() >= kMaxTokens && !held) {
                write_block(buf.data() + block, at - block, last && at == end);
                if (last && at == end) {
                    start = at;
                    return;
                }
                block = at;
                begin_block();
            }
        }
        if (held) {
            match(held, held_dist);
            const size_t next = at - 1 + held;
            for (; at < next; at++)
                if (end - at >= (size_t)kMinMatch)
                    insert(at);
        }
        if (at > block || last)
            write_block(buf.data() + block, at - block, last);
        start = at;
    }

    // Drops what is out of the window.
    void slide()
    {
        if (start <= (size_t)kWindow)
            return;
        const size_t cut = (start - kWindow) & ~(size_t)(kWindow - 1); // keeps the places of prev
        if (!cut)
            return;
        memmove(buf.data(), buf.data() + cut, end - cut);
        for (uint32_t& h : head)
            h = h > cut ? h - (uint32_t)cut : 0;
        for (uint32_t& p : prev)
            p = p > cut ? p - (uint32_t)cut : 0;
        start -= cut;
        end -= cut;
    }
};

Deflater::Deflater(ByteSink sink, int effort) : s_(new State)
{
    static const uint16_t chains[10] = {4, 4, 8, 12, 16, 32, 64, 128, 512, 2048};
    static const uint16_t nices[10] = {16, 16, 24, 32, 48, 64, 128, 192, 258, 258};
    effort = effort < 1 ? 1 : effort > 9 ? 9 : effort;
    s_->sink = std::move(sink);
    s_->chain = chains[effort];
    s_->nice = nices[effort];
    s_->buf.resize(2 * kWindow + kBuffer + 8);
    s_->tokens.reserve(kMaxTokens + 1);
    memset(s_->head, 0, sizeof s_->head);
    memset(s_->prev, 0, sizeof s_->prev);
    for (int i = 3; i <= kMaxMatch; i++)
        s_->len_symbol[i] = (uint8_t)length_symbol(i);
}

Deflater::~Deflater() = default;

bool Deflater::write(const void* data, size_t size)
{
    const uint8_t* p = (const uint8_t*)data;
    State& s = *s_;
    const size_t room = s.buf.size() - 8;
    while (size && s.ok) {
        const size_t n = std::min(size, room - s.end);
        memcpy(s.buf.data() + s.end, p, n);
        s.end += n;
        p += n;
        size -= n;
        if (s.end == room) {
            s.compress(false);
            s.slide();
        }
    }
    return s.ok;
}

bool Deflater::finish_piece()
{
    s_->piece = true;
    s_->compress(true);
    s_->write_stored(nullptr, 0, false);
    s_->flush();
    return s_->ok;
}

bool Deflater::finish()
{
    s_->compress(true);
    s_->align();
    s_->flush();
    return s_->ok;
}
