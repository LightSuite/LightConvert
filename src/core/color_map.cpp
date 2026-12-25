// build: -O2
// Runs for every frame of an HDR video: 2160p takes 23 ms, and 71 with -Os.
#include "color_map.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <emmintrin.h>

// White of paper in HDR, and the brightest thing that it usually has.
static const double kWhite = 203, kBrightest = 1000;

// Some tables have 256 steps for each time that the light doubles, from this one. The place is
// in the bits of the number, so there is nothing to calculate.
static const int kDark = -14, kSteps = 256;
static const int32_t kFirst = (127 + kDark) << 23;

static double step_light(int i) { return std::ldexp(1 + (i % kSteps + 0.5) / kSteps, kDark + i / kSteps); }

static inline int step_of(float v) // at least 2 to the kDark
{
    int32_t bits;
    memcpy(&bits, &v, 4);
    return (bits - kFirst) >> 15;
}

static double hlg_light(double v)
{
    return v <= 0.5 ? v * v / 3 : (std::exp((v - 0.55991073) / 0.17883277) + 0.28466892) / 12;
}

static double pq_nits(double v)
{
    const double p = std::pow(v, 1 / 78.84375);
    return 10000 * std::pow(std::max(0.0, p - 0.8359375) / (18.8515625 - 18.6875 * p), 1 / 0.1593017578125);
}

static double srgb_light(double v) { return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); }
static double srgb_code(double v) { return v <= 0.0031308 ? v * 12.92 : 1.055 * std::pow(v, 1 / 2.4) - 0.055; }

ColorMap::ColorMap(int primaries, int transfer) : light_(kIn + 1), hlg_(transfer == 18), hdr_(hlg_ || transfer == 16)
{
    static const float kWide[9] = {1.660491f, -0.587641f, -0.072850f, -0.124550f, 1.132900f, -0.008349f, -0.018151f, -0.100579f, 1.118730f};
    static const float kPhone[9] = {1.224940f, -0.224940f, 0, -0.042057f, 1.042057f, 0, -0.019638f, -0.078636f, 1.098274f};
    static const float kSame[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    std::copy_n(primaries == 9 ? kWide : primaries == 11 || primaries == 12 ? kPhone : kSame, 9, to_);
    for (int i = 0; i <= kIn; i++) {
        const double v = (double)i / kIn;
        light_[i] = (float)(hlg_ ? hlg_light(v) : hdr_ ? pq_nits(v) / kWhite : srgb_light(v));
    }
    for (int i = 0; i <= -kDark * kSteps; i++) {
        const double v = std::min(1.0, step_light(i));
        code_.push_back(i ? (float)srgb_code(v) : 0);
        if (hlg_) // what a screen of 1000 nits does with it
            glow_.push_back((float)(std::pow(v, 0.2) * kBrightest / kWhite));
    }
    // Up to half of the light stays as it is. What is brighter gets closer and closer to white.
    const double knee = 0.5, top = (kBrightest / kWhite - knee) / (1 - knee);
    for (int i = 0; hdr_ && i < (8 - kDark) * kSteps; i++) {
        const double v = step_light(i), u = std::min(top, (v - knee) / (1 - knee));
        tone_.push_back(v <= knee ? 1 : (float)((knee + (1 - knee) * u * (1 + u / (top * top)) / (1 + u)) / v));
    }
}

static inline __m128 sum3(__m128 a, float x, __m128 b, float y, __m128 c, float z)
{
    return _mm_add_ps(_mm_add_ps(_mm_mul_ps(a, _mm_set1_ps(x)), _mm_mul_ps(b, _mm_set1_ps(y))), _mm_mul_ps(c, _mm_set1_ps(z)));
}

// Everything that map does, without looking for the tables each time.
struct ColorSteps {
    const float *light, *glow, *tone, *code;
    __m128 red, green, blue;
    bool hlg, hdr;

    explicit ColorSteps(const ColorMap& m)
        : light(m.light_.data()), glow(m.glow_.data()), tone(m.tone_.data()), code(m.code_.data()), red(_mm_setr_ps(m.to_[0], m.to_[3], m.to_[6], 0)), green(_mm_setr_ps(m.to_[1], m.to_[4], m.to_[7], 0)),
          blue(_mm_setr_ps(m.to_[2], m.to_[5], m.to_[8], 0)), hlg(m.hlg_), hdr(m.hdr_)
    {
    }
    inline void go(__m128 in, float* to) const
    {
        const __m128 dark = _mm_set1_ps(1.0f / (1 << -kDark));
        const __m128i at = _mm_cvtps_epi32(_mm_mul_ps(_mm_min_ps(_mm_max_ps(in, _mm_setzero_ps()), _mm_set1_ps(1)), _mm_set1_ps(4096)));
        const float r = light[_mm_extract_epi16(at, 0)], g = light[_mm_extract_epi16(at, 2)], b = light[_mm_extract_epi16(at, 4)];
        __m128 c = sum3(red, r, green, g, blue, b);
        if (hlg)
            c = _mm_mul_ps(c, _mm_set1_ps(glow[step_of(std::max(1.0f / (1 << -kDark), 0.2627f * r + 0.678f * g + 0.0593f * b))]));
        if (hdr) {
            const __m128 most = _mm_max_ss(_mm_max_ss(_mm_max_ss(c, dark), _mm_shuffle_ps(c, c, 1)), _mm_shuffle_ps(c, c, 2));
            c = _mm_mul_ps(c, _mm_set1_ps(tone[step_of(_mm_cvtss_f32(most))]));
        }
        const __m128i step = _mm_srli_epi32(_mm_sub_epi32(_mm_castps_si128(_mm_min_ps(_mm_max_ps(c, dark), _mm_set1_ps(1))), _mm_set1_epi32(kFirst)), 15);
        to[0] = code[_mm_extract_epi16(step, 0)];
        to[1] = code[_mm_extract_epi16(step, 2)];
        to[2] = code[_mm_extract_epi16(step, 4)];
    }
};



void ColorMap::map(float* c) const
{
    ColorSteps(*this).go(_mm_setr_ps(c[0], c[1], c[2], 0), c);
}

void yuv_weights(int matrix, double* red, double* blue)
{
    *red = matrix == 1 ? 0.2126 : matrix == 9 || matrix == 10 ? 0.2627 : 0.299;
    *blue = matrix == 1 ? 0.0722 : matrix == 9 || matrix == 10 ? 0.0593 : 0.114;
}

FrameMap::FrameMap(int primaries, int transfer, int matrix, bool full) : colors_(primaries, transfer), gray_(1024)
{
    double kr, kb;
    yuv_weights(matrix, &kr, &kb);
    const double kg = 1 - kr - kb, r7 = 0.2126, b7 = 0.0722, g7 = 1 - r7 - b7;
    const double base = full ? 0 : 64, light = 1.0 / (full ? 1023 : 876), wide = 1.0 / (full ? 1023 : 896);
    const double u[3] = {0, -2 * (1 - kb) * kb / kg * wide, 2 * (1 - kb) * wide}, v[3] = {2 * (1 - kr) * wide, -2 * (1 - kr) * kr / kg * wide, 0};
    for (int i = 0; i < 3; i++) {
        in_[i] = (float)light;
        in_[4 + i] = (float)u[i];
        in_[8 + i] = (float)v[i];
        in_[12 + i] = (float)(-base * light - 512 * (u[i] + v[i]));
    }
    // From red, green and blue: 64 times the light, and the two colors.
    const double cu = 224 / (2 * (1 - b7)), cv = 224 / (2 * (1 - r7));
    const double out[12] = {r7 * 219 * 64, -r7 * cu, (1 - r7) * cv, g7 * 219 * 64, -g7 * cu, -g7 * cv, b7 * 219 * 64, (1 - b7) * cu, -b7 * cv, 16 * 64, 128, 128};
    for (int i = 0; i < 12; i++)
        out_[i / 3 * 4 + i % 3] = (float)out[i];
    in_[3] = in_[7] = in_[11] = in_[15] = out_[3] = out_[7] = out_[11] = out_[15] = 0;
    for (int i = 0; i < 1024; i++) {
        float c[3] = {(float)((i - base) * light), 0, 0};
        c[1] = c[2] = c[0];
        colors_.map(c);
        gray_[i] = (int16_t)std::lround(64 * (16 + 219 * c[0]));
    }
}

void FrameMap::frame(const uint8_t* y, const uint8_t* uv, int stride, int width, int height, uint8_t* to_y, uint8_t* to_uv, int to_stride) const
{
    const ColorSteps s(colors_);
    const __m128 il = _mm_loadu_ps(in_), iu = _mm_loadu_ps(in_ + 4), iv = _mm_loadu_ps(in_ + 8), more_in = _mm_loadu_ps(in_ + 12);
    const __m128 red = _mm_loadu_ps(out_), green = _mm_loadu_ps(out_ + 4), blue = _mm_loadu_ps(out_ + 8), more_out = _mm_loadu_ps(out_ + 12);
    const int16_t* gray = gray_.data();
    const auto byte = [](int v) { return (uint8_t)std::min(255, std::max(0, (v + 32) >> 6)); };
    for (int row = 0; row < height; row += 2) {
        const uint16_t* a = (const uint16_t*)(y + (ptrdiff_t)row * stride);
        const uint16_t* b = row + 1 < height ? (const uint16_t*)((const uint8_t*)a + stride) : a;
        const uint16_t* c = (const uint16_t*)(uv + (ptrdiff_t)(row / 2) * stride);
        uint8_t *oa = to_y + (ptrdiff_t)row * to_stride, *ob = row + 1 < height ? oa + to_stride : oa, *oc = to_uv + (ptrdiff_t)(row / 2) * to_stride;
        for (int x = 0; x < width; x += 2) {
            // Four points have one color. How much it changes the light is the same for them.
            const int y0 = a[x] >> 6, y1 = a[x + 1] >> 6, y2 = b[x] >> 6, y3 = b[x + 1] >> 6, l = (y0 + y1 + y2 + y3 + 2) >> 2;
            float rgb[3];
            s.go(_mm_add_ps(sum3(il, (float)l, iu, (float)(c[x] >> 6), iv, (float)(c[x + 1] >> 6)), more_in), rgb);
            const __m128i o = _mm_cvtps_epi32(_mm_add_ps(sum3(red, rgb[0], green, rgb[1], blue, rgb[2]), more_out));
            const int more = _mm_cvtsi128_si32(o) - gray[l];
            oa[x] = byte(gray[y0] + more);
            oa[x + 1] = byte(gray[y1] + more);
            ob[x] = byte(gray[y2] + more);
            ob[x + 1] = byte(gray[y3] + more);
            oc[x] = (uint8_t)_mm_extract_epi16(o, 2);
            oc[x + 1] = (uint8_t)_mm_extract_epi16(o, 4);
        }
    }
}
