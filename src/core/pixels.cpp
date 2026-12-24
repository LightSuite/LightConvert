// build: -O3
// Runs for every frame of a video. Against -Os it takes a third of the time and adds 5 KB.
#include "pixels.h"

#include <emmintrin.h>

#include <algorithm>
#include <cmath>
#include <cstring>

static double cubic(double x)
{
    x = std::fabs(x);
    return x < 1 ? (1.5 * x - 2.5) * x * x + 1 : x < 2 ? ((-0.5 * x + 2.5) * x - 4) * x + 2 : 0;
}

void PlaneScaler::Axis::prepare(int from_size, int to_size)
{
    if (from == from_size && to == to_size)
        return;
    from = from_size;
    to = to_size;
    const double ratio = (double)from / to, wide = std::max(1.0, ratio);
    taps = std::min(from, ((int)std::ceil(wide * 2) * 2 + 1 + 7) & ~7); // the row loop reads 8 at a time
    start.resize((size_t)to);
    weights.assign((size_t)to * taps, 0);
    std::vector<double> w((size_t)taps);
    for (int i = 0; i < to; i++) {
        const double center = (i + 0.5) * ratio - 0.5;
        const int first = (int)std::floor(center) - taps / 2;
        const int at = std::max(0, std::min(first, from - taps));
        std::fill(w.begin(), w.end(), 0.0);
        double sum = 0;
        for (int k = 0; k < taps + 2; k++) { // what falls outside goes to the edge
            const double v = cubic((first + k - center) / wide);
            w[(size_t)(std::max(at, std::min(first + k, at + taps - 1)) - at)] += v;
            sum += v;
        }
        int16_t* out = &weights[(size_t)i * taps];
        int total = 0, best = 0;
        for (int k = 0; k < taps; k++) {
            out[k] = (int16_t)std::lround(w[(size_t)k] / sum * 16384);
            total += out[k];
            if (out[k] > out[best])
                best = k;
        }
        out[best] = (int16_t)(out[best] + 16384 - total);
        start[(size_t)i] = at;
    }
}

template <int C> static void scale_row(const uint8_t* __restrict src, int16_t* __restrict to, int width, const int* start, const int16_t* weights, int taps)
{
    if (C == 1 && taps % 8 == 0) {
        const __m128i zero = _mm_setzero_si128();
        for (int x = 0; x < width; x++, weights += taps) {
            const uint8_t* p = src + start[x];
            __m128i sum = _mm_cvtsi32_si128(128);
            for (int k = 0; k < taps; k += 8)
                sum = _mm_add_epi32(sum, _mm_madd_epi16(_mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i*)(p + k)), zero), _mm_loadu_si128((const __m128i*)(weights + k))));
            sum = _mm_add_epi32(sum, _mm_shuffle_epi32(sum, 0x4E));
            sum = _mm_add_epi32(sum, _mm_shuffle_epi32(sum, 0xB1));
            to[x] = (int16_t)(_mm_cvtsi128_si32(sum) >> 8);
        }
        return;
    }
    for (int x = 0; x < width; x++, weights += taps) {
        const uint8_t* p = src + start[x] * C;
        int sum[C] = {};
        for (int k = 0; k < taps; k++)
            for (int c = 0; c < C; c++)
                sum[c] += p[k * C + c] * weights[k];
        for (int c = 0; c < C; c++)
            to[x * C + c] = (int16_t)((sum[c] + 128) >> 8); // 6 bits more than the pixel
    }
}

void PlaneScaler::scale(const uint8_t* src, int stride, int width, int height, int channels, uint8_t* to, int to_stride, int to_width, int to_height)
{
    const int line = to_width * channels;
    if (width == to_width && height == to_height) {
        for (int y = 0; y < height; y++)
            memcpy(to + (ptrdiff_t)y * to_stride, src + (ptrdiff_t)y * stride, (size_t)line);
        return;
    }
    x_.prepare(width, to_width);
    y_.prepare(height, to_height);
    // Only the rows that the filter needs are in memory, in a ring.
    const int ring = y_.taps;
    rows_.resize((size_t)ring * line);
    sums_.resize((size_t)line);
    int32_t* sums = sums_.data();
    int done = 0; // source rows already scaled
    for (int y = 0; y < to_height; y++) {
        const int first = y_.start[(size_t)y];
        for (done = std::max(done, first); done < first + ring; done++) {
            int16_t* row = &rows_[(size_t)(done % ring) * line];
            const uint8_t* s = src + (ptrdiff_t)done * stride;
            if (channels == 1)
                scale_row<1>(s, row, to_width, x_.start.data(), x_.weights.data(), x_.taps);
            else if (channels == 2 && x_.taps % 8 == 0) {
                // Each color by itself goes 3 times faster than both together.
                split_.resize((size_t)width * 2);
                halves_.resize((size_t)to_width * 2);
                uint8_t *u = split_.data(), *v = u + width;
                for (int i = 0; i < width; i++) {
                    u[i] = s[i * 2];
                    v[i] = s[i * 2 + 1];
                }
                scale_row<1>(u, halves_.data(), to_width, x_.start.data(), x_.weights.data(), x_.taps);
                scale_row<1>(v, halves_.data() + to_width, to_width, x_.start.data(), x_.weights.data(), x_.taps);
                for (int i = 0; i < to_width; i++) {
                    row[i * 2] = halves_[(size_t)i];
                    row[i * 2 + 1] = halves_[(size_t)(to_width + i)];
                }
            } else if (channels == 2)
                scale_row<2>(s, row, to_width, x_.start.data(), x_.weights.data(), x_.taps);
            else
                scale_row<4>(s, row, to_width, x_.start.data(), x_.weights.data(), x_.taps);
        }
        const int16_t* weights = &y_.weights[(size_t)y * ring];
        std::fill(sums_.begin(), sums_.end(), 1 << 19);
        for (int k = 0; k < ring; k += 2) { // two rows for each step
            const bool pair = k + 1 < ring;
            const int16_t w = weights[k], w2 = pair ? weights[k + 1] : (int16_t)0;
            if (!w && !w2)
                continue;
            const int16_t* row = &rows_[(size_t)((first + k) % ring) * line];
            const int16_t* row2 = &rows_[(size_t)((first + (pair ? k + 1 : k)) % ring) * line];
            const __m128i both = _mm_set1_epi32((int)((uint32_t)(uint16_t)w2 << 16 | (uint16_t)w));
            int x = 0;
            for (; x + 8 <= line; x += 8) {
                const __m128i a = _mm_loadu_si128((const __m128i*)(row + x)), b = _mm_loadu_si128((const __m128i*)(row2 + x));
                __m128i* o = (__m128i*)(sums + x);
                _mm_storeu_si128(o, _mm_add_epi32(_mm_loadu_si128(o), _mm_madd_epi16(_mm_unpacklo_epi16(a, b), both)));
                _mm_storeu_si128(o + 1, _mm_add_epi32(_mm_loadu_si128(o + 1), _mm_madd_epi16(_mm_unpackhi_epi16(a, b), both)));
            }
            for (; x < line; x++)
                sums[x] += row[x] * w + row2[x] * w2;
        }
        uint8_t* out = to + (ptrdiff_t)y * to_stride;
        for (int x = 0; x < line; x++) {
            const int v = sums[x] >> 20;
            out[x] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
        }
    }
}

template <int C> static void turn(const uint8_t* src, int stride, int width, int height, uint8_t* to, int to_stride, int degrees)
{
    const int block = 32; // small squares: columns of a whole picture do not fit in the cache
    for (int by = 0; by < height; by += block)
        for (int bx = 0; bx < width; bx += block)
            for (int y = by; y < std::min(by + block, height); y++)
                for (int x = bx; x < std::min(bx + block, width); x++) {
                    const int tx = degrees == 90 ? height - 1 - y : degrees == 180 ? width - 1 - x : y;
                    const int ty = degrees == 90 ? x : degrees == 180 ? height - 1 - y : width - 1 - x;
                    memcpy(to + (ptrdiff_t)ty * to_stride + tx * C, src + (ptrdiff_t)y * stride + x * C, C);
                }
}

void rotate_plane(const uint8_t* src, int stride, int width, int height, int channels, uint8_t* to, int to_stride, int degrees)
{
    if (!degrees)
        for (int y = 0; y < height; y++)
            memcpy(to + (ptrdiff_t)y * to_stride, src + (ptrdiff_t)y * stride, (size_t)width * channels);
    else if (channels == 1)
        turn<1>(src, stride, width, height, to, to_stride, degrees);
    else
        turn<2>(src, stride, width, height, to, to_stride, degrees);
}

void yuv_to_bgra(const uint8_t* y, int y_stride, const uint8_t* uv, int uv_stride, int width, int height, YuvColor color, uint8_t* to, int to_stride)
{
    const double kr = color.bt709 ? 0.2126 : 0.299, kb = color.bt709 ? 0.0722 : 0.114, kg = 1 - kr - kb;
    const double ys = color.full ? 1 : 255 / 219.0, cs = color.full ? 1 : 255 / 224.0;
    const auto fix = [](double v) { return (int)std::lround(v * 65536); };
    const int a = fix(ys), r = fix(2 * (1 - kr) * cs), b = fix(2 * (1 - kb) * cs);
    const int gu = fix(2 * (1 - kb) * kb / kg * cs), gv = fix(2 * (1 - kr) * kr / kg * cs), base = color.full ? 0 : 16;
    for (int row = 0; row < height; row++) {
        const uint8_t *py = y + (ptrdiff_t)row * y_stride, *pc = uv + (ptrdiff_t)row * uv_stride;
        uint8_t* o = to + (ptrdiff_t)row * to_stride;
        for (int x = 0; x < width; x++, o += 4) {
            const int l = (py[x] - base) * a + 32768, u = pc[x * 2] - 128, v = pc[x * 2 + 1] - 128;
            const int bb = (l + b * u) >> 16, gg = (l - gu * u - gv * v) >> 16, rr = (l + r * v) >> 16;
            o[0] = (uint8_t)std::min(255, std::max(0, bb));
            o[1] = (uint8_t)std::min(255, std::max(0, gg));
            o[2] = (uint8_t)std::min(255, std::max(0, rr));
            o[3] = 255;
        }
    }
}

void bgra_to_nv12(const uint8_t* src, int stride, int width, int height, bool bt709, uint8_t* y, uint8_t* uv, int to_stride)
{
    const double kr = bt709 ? 0.2126 : 0.299, kb = bt709 ? 0.0722 : 0.114, kg = 1 - kr - kb;
    const auto fix = [](double v) { return (int)std::lround(v * 65536); };
    const double ys = 219 / 255.0, us = 112 / 255.0 / (1 - kb), vs = 112 / 255.0 / (1 - kr);
    const int yr = fix(kr * ys), yg = fix(kg * ys), yb = fix(kb * ys);
    const int ur = fix(-kr * us), ug = fix(-kg * us), ub = fix((1 - kb) * us), vr = fix((1 - kr) * vs), vg = fix(-kg * vs), vb = fix(-kb * vs);
    for (int row = 0; row < height; row++) {
        const uint8_t* s = src + (ptrdiff_t)row * stride;
        uint8_t* o = y + (ptrdiff_t)row * to_stride;
        for (int x = 0; x < width; x++)
            o[x] = (uint8_t)((s[x * 4] * yb + s[x * 4 + 1] * yg + s[x * 4 + 2] * yr + (16 << 16) + 32768) >> 16);
    }
    for (int row = 0; row + 1 < height; row += 2) {
        const uint8_t *s = src + (ptrdiff_t)row * stride, *t = s + stride;
        uint8_t* o = uv + (ptrdiff_t)(row / 2) * to_stride;
        for (int x = 0; x + 1 < width; x += 2, s += 8, t += 8) {
            const int b = s[0] + s[4] + t[0] + t[4], g = s[1] + s[5] + t[1] + t[5], r = s[2] + s[6] + t[2] + t[6];
            o[x] = (uint8_t)((b * ub + g * ug + r * ur + (512 << 16) + 131072) >> 18);
            o[x + 1] = (uint8_t)((b * vb + g * vg + r * vr + (512 << 16) + 131072) >> 18);
        }
    }
}

void limit_range(uint8_t* y, uint8_t* uv, int stride, int width, int height)
{
    for (int row = 0; row < height; row++, y += stride)
        for (int x = 0; x < width; x++)
            y[x] = (uint8_t)((y[x] * 56284 + (16 << 16) + 32768) >> 16); // 219 / 255
    for (int row = 0; row < height / 2; row++, uv += stride)
        for (int x = 0; x < width; x++)
            uv[x] = (uint8_t)(((uv[x] - 128) * 57569 + (128 << 16) + 32768) >> 16); // 224 / 255
}

void change_matrix(uint8_t* y, uint8_t* uv, int stride, int width, int height, bool to_bt709)
{
    // Parts of 16384: what U and V add to Y, U and V.
    static const int kTo601[6] = {1664, 3213, 16218, -1813, -1187, 16112}, kTo709[6] = {-1936, -3485, 16689, 1878, 1230, 16799};
    const int* k = to_bt709 ? kTo709 : kTo601;
    const auto byte = [](int v) { return (uint8_t)std::min(255, std::max(0, v)); };
    for (int row = 0; row + 1 < height; row += 2, y += (ptrdiff_t)stride * 2, uv += stride)
        for (int x = 0; x + 1 < width; x += 2) {
            const int u = uv[x] - 128, v = uv[x + 1] - 128, add = (k[0] * u + k[1] * v + 8192) >> 14;
            for (uint8_t* p : {y + x, y + x + 1, y + stride + x, y + stride + x + 1})
                *p = byte(*p + add);
            uv[x] = byte(128 + ((k[2] * u + k[3] * v + 8192) >> 14));
            uv[x + 1] = byte(128 + ((k[4] * u + k[5] * v + 8192) >> 14));
        }
}
