#include "deflate_join.h"

#include <cstdint>
#include <cstring>
#include <memory>

// The mark is one bit in the header of the last block, and to find it every block must be
// walked. Nothing is decompressed: a table tells how many bits each code takes.

namespace {

enum : uint8_t { kBits = 31, kLength = 32, kEnd = 64 };

struct Walker {
    const std::string& s;
    uint64_t at = 0; // in bits
    uint8_t literal[1 << 15], distance[1 << 15];

    explicit Walker(const std::string& stream) : s(stream) {}
    uint64_t peek() const
    {
        uint64_t v = 0;
        const size_t byte = (size_t)(at >> 3);
        if (byte + 8 <= s.size())
            memcpy(&v, s.data() + byte, 8);
        else if (byte < s.size())
            memcpy(&v, s.data() + byte, s.size() - byte);
        return v >> (at & 7);
    }
    uint32_t take(int n)
    {
        const uint32_t v = (uint32_t)(peek() & ((1u << n) - 1));
        at += (uint64_t)n;
        return v;
    }

    // Each place of the table is the next 15 bits. extra gives the bits that follow each symbol.
    template <class F> static bool build(const uint8_t* length, int n, uint8_t* table, F extra)
    {
        uint32_t code = 0;
        memset(table, 0, 1 << 15);
        for (int len = 1; len < 16; len++, code <<= 1)
            for (int i = 0; i < n; i++) {
                if (length[i] != len)
                    continue;
                uint32_t reversed = 0;
                for (int k = 0; k < len; k++)
                    reversed |= (code >> k & 1) << (len - 1 - k);
                if (code++ >> len)
                    return false;
                for (uint32_t k = reversed; k < 1 << 15; k += 1u << len)
                    table[k] = (uint8_t)(len + extra(i));
            }
        return true;
    }

    bool codes()
    {
        static const uint8_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
        const int nlit = (int)take(5) + 257, ndist = (int)take(5) + 1, ncl = (int)take(4) + 4;
        uint8_t length[320 + 138] = {}, own[19] = {};
        for (int i = 0; i < ncl; i++)
            own[order[i]] = (uint8_t)take(3);
        for (int i = 0; i < nlit + ndist;) {
            // Short enough to look for the code one by one.
            uint32_t code = 0, first = 0;
            int symbol = -1;
            for (int len = 1; len < 8 && symbol < 0; len++) {
                code = code << 1 | take(1);
                first <<= 1;
                for (int k = 0; k < 19 && symbol < 0; k++)
                    if (own[k] == len && first++ == code)
                        symbol = k;
            }
            if (symbol < 0 || (symbol == 16 && !i))
                return false;
            if (symbol < 16) {
                length[i++] = (uint8_t)symbol;
                continue;
            }
            const uint8_t v = symbol == 16 ? length[i - 1] : 0;
            for (int k = symbol == 16 ? 3 + (int)take(2) : symbol == 17 ? 3 + (int)take(3) : 11 + (int)take(7); k; k--)
                length[i++] = v;
        }
        return build(length, nlit, literal, [](int i) { return i < 256 ? 0 : i == 256 ? kEnd : kLength + (i < 265 || i == 285 ? 0 : (i - 261) >> 2); }) &&
               build(length + nlit, ndist, distance, [](int i) { return i < 4 ? 0 : (i >> 1) - 1; });
    }
    bool skip_codes()
    {
        const uint64_t end = (uint64_t)s.size() * 8;
        while (at < end) {
            const uint64_t v = peek(); // at least 57 bits, and both codes take 48 at most
            const uint8_t c = literal[v & 0x7FFF];
            if (!c)
                return false;
            at += c & kBits;
            if (c & kEnd)
                return at <= end;
            if (c & kLength) {
                const uint8_t d = distance[v >> (c & kBits) & 0x7FFF];
                if (!d)
                    return false;
                at += d;
            }
        }
        return false;
    }
};

} // namespace

bool open_deflate_end(std::string& stream)
{
    const std::unique_ptr<Walker> w(new Walker(stream));
    for (;;) {
        const uint64_t start = w->at;
        const bool last = w->take(1);
        const uint32_t type = w->take(2);
        if (type == 0) {
            w->at = (w->at + 7) & ~7ull;
            const uint32_t size = w->take(16);
            w->at += 16 + (uint64_t)size * 8;
        } else if (type != 2 || !w->codes() || !w->skip_codes()) {
            return false;
        }
        if (w->at > (uint64_t)stream.size() * 8)
            return false;
        if (last) {
            char& c = stream[(size_t)(start >> 3)];
            c = (char)(c & ~(1 << (start & 7)));
            break;
        }
    }
    // An empty stored block leaves the end in a whole byte.
    stream.resize((size_t)((w->at + 3 + 7) >> 3), 0);
    stream.append("\0\0\xFF\xFF", 4);
    return true;
}
