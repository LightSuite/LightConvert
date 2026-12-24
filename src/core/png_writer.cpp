#include "png_writer.h"

#include <cstdlib>
#include <cstring>
#include <memory>

#include "deflate.h"

static void put32(std::string& s, uint32_t v)
{
    const char b[4] = {(char)(v >> 24), (char)(v >> 16), (char)(v >> 8), (char)v};
    s.append(b, 4);
}

static void chunk(std::string& out, const char* name, const std::string& data)
{
    put32(out, (uint32_t)data.size());
    const size_t at = out.size();
    out.append(name, 4);
    out += data;
    put32(out, crc32(0, out.data() + at, out.size() - at));
}

static int channels(const PngInfo& i)
{
    return i.pixels == PngInfo::Bgr ? 3 : i.pixels == PngInfo::Bgra ? 4 : 1;
}

size_t png_stride(const PngInfo& i)
{
    return ((size_t)i.width * channels(i) * i.bits + 7) / 8;
}

std::string png_start(const PngInfo& i)
{
    static const char colors[] = {0, 3, 2, 6};
    std::string out("\x89PNG\r\n\x1A\n", 8), d;
    put32(d, (uint32_t)i.width);
    put32(d, (uint32_t)i.height);
    d += (char)i.bits;
    d += colors[i.pixels];
    d.append(3, 0);
    chunk(out, "IHDR", d);
    chunk(out, "sRGB", std::string(1, 0));
    if (i.dpi_x > 0 && i.dpi_y > 0 && i.dpi_x < 1e6 && i.dpi_y < 1e6) {
        d.clear();
        put32(d, (uint32_t)(i.dpi_x / 0.0254 + 0.5));
        put32(d, (uint32_t)(i.dpi_y / 0.0254 + 0.5));
        d += 1;
        chunk(out, "pHYs", d);
    }
    if (i.pixels == PngInfo::Indexed) {
        std::string alpha;
        size_t used = 0;
        d.clear();
        for (const uint32_t c : i.palette) {
            d += (char)(c >> 16);
            d += (char)(c >> 8);
            d += (char)c;
            alpha += (char)(c >> 24);
            if (c >> 24 != 255)
                used = alpha.size();
        }
        chunk(out, "PLTE", d);
        if (used)
            chunk(out, "tRNS", alpha.substr(0, used));
    }
    return out;
}

// PNG wants red first, and the high byte first.
static void to_png_order(const PngInfo& i, const uint8_t* in, uint8_t* out, size_t size)
{
    if (i.bits == 16) {
        for (size_t k = 0; k + 1 < size; k += 2) {
            out[k] = in[k + 1];
            out[k + 1] = in[k];
        }
    } else if (i.pixels == PngInfo::Bgr) {
        for (size_t k = 0; k + 2 < size; k += 3) {
            out[k] = in[k + 2];
            out[k + 1] = in[k + 1];
            out[k + 2] = in[k];
        }
    } else if (i.pixels == PngInfo::Bgra) {
        for (size_t k = 0; k + 3 < size; k += 4) {
            uint32_t v;
            memcpy(&v, in + k, 4);
            v = (v & 0xFF00FF00) | (v >> 16 & 0xFF) | (v & 0xFF) << 16;
            memcpy(out + k, &v, 4);
        }
    } else {
        memcpy(out, in, size);
    }
}

// Each filter writes the differences and gives their sum: the smallest is the one that will
// compress better.
template <class F> static uint32_t filter(uint8_t* out, size_t size, F f)
{
    uint32_t sum = 0;
    for (size_t k = 0; k < size; k++) {
        const uint8_t v = f(k);
        out[k] = v;
        sum += v < 128 ? v : 256 - v;
    }
    return sum;
}

PngPiece png_piece(const PngInfo& info, const uint8_t* rows, const uint8_t* above, int count)
{
    PngPiece piece;
    const size_t stride = png_stride(info), before = (size_t)(channels(info) * info.bits + 7) / 8;
    const bool plain = info.pixels == PngInfo::Indexed || info.bits < 8;
    std::string data;
    if (!above) // the zlib header goes only at the start of the picture
        data.assign("\x78\x9C", 2);
    Deflater z([&](const uint8_t* p, size_t n) {
        data.append((const char*)p, n);
        return true;
    }, 3);

    // Two rows with zeros before their first pixel, and one row for each filter with its number.
    const size_t pad = 16, row = stride + 1 + 32;
    const std::unique_ptr<uint8_t[]> mem(new uint8_t[2 * (pad + stride + 32) + 5 * row]());
    uint8_t *now = mem.get() + pad, *up = now + stride + 32 + pad, *tries = up + stride + 32;
    if (above)
        to_png_order(info, above, up, stride);
    for (int y = 0; y < count; y++) {
        to_png_order(info, rows + (size_t)y * stride, now, stride);
        int best = 0;
        if (!plain) {
            const uint8_t *a = now - before, *c = up - before;
            const uint8_t *x = now, *b = up;
            uint32_t sums[5];
            sums[0] = filter(tries + 1, stride, [=](size_t k) { return x[k]; });
            sums[1] = filter(tries + row + 1, stride, [=](size_t k) { return (uint8_t)(x[k] - a[k]); });
            sums[2] = filter(tries + 2 * row + 1, stride, [=](size_t k) { return (uint8_t)(x[k] - b[k]); });
            sums[3] = filter(tries + 3 * row + 1, stride, [=](size_t k) { return (uint8_t)(x[k] - ((a[k] + b[k]) >> 1)); });
            sums[4] = filter(tries + 4 * row + 1, stride, [=](size_t k) {
                const int16_t pa = (int16_t)(b[k] - c[k]), pb = (int16_t)(a[k] - c[k]), pc = (int16_t)(pa + pb);
                const int16_t da = (int16_t)(pa < 0 ? -pa : pa), db = (int16_t)(pb < 0 ? -pb : pb), dc = (int16_t)(pc < 0 ? -pc : pc);
                const uint8_t guess = da <= db && da <= dc ? a[k] : db <= dc ? b[k] : c[k];
                return (uint8_t)(x[k] - guess);
            });
            for (int i = 1; i < 5; i++)
                if (sums[i] < sums[best])
                    best = i;
        } else {
            memcpy(tries + 1, now, stride);
        }
        uint8_t* line = tries + (size_t)best * row;
        line[0] = (uint8_t)best;
        piece.adler = adler32(piece.adler, line, stride + 1);
        piece.raw += stride + 1;
        z.write(line, stride + 1);
        std::swap(now, up);
    }
    z.finish_piece();
    chunk(piece.chunk, "IDAT", data);
    return piece;
}

uint32_t png_join(uint32_t adler, const PngPiece& next)
{
    return adler32_join(adler, next.adler, next.raw);
}

std::string png_end(uint32_t adler)
{
    // An empty last block closes the data of the pieces.
    std::string out, d("\x03\x00", 2);
    put32(d, adler);
    chunk(out, "IDAT", d);
    chunk(out, "IEND", "");
    return out;
}
