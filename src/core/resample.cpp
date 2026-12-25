// build: -O3 -ffast-math
// The inner loop is all the cost: vectors make it 4 times faster than -Os and add 2 KB.
#include "resample.h"

#include <algorithm>
#include <cmath>
#include <cstring>

static int common_divisor(int a, int b)
{
    while (b) {
        const int r = a % b;
        a = b;
        b = r;
    }
    return a;
}

static double bessel(double x)
{
    double sum = 1, term = 1;
    for (int k = 1; k < 40; k++) {
        term *= x / (2 * k) * (x / (2 * k));
        sum += term;
    }
    return sum;
}

static const double kPi = 3.14159265358979323846;

Resampler::Resampler(int from, int to, int channels) : channels_(channels), history_(channels)
{
    const int g = common_divisor(from, to);
    up_ = to / g;
    down_ = from / g;
    // Going down needs a longer filter, because it cuts at a lower frequency.
    const double ratio = std::min(1.0, (double)to / from);
    const int half = std::min(4096, (int)std::ceil(32 / ratio));
    taps_ = half * 2;
    // Strange rates would need a table of hundreds of MB. The closest ones that are in proportion
    // differ in less than a millisecond after a day.
    const int most = (8 << 20) / taps_;
    if (up_ > most) {
        double best = 1;
        const double want = (double)from / to;
        for (int up = most; up > most / 2; up--) {
            const double down = std::round(want * up), wrong = std::fabs(down / up / want - 1);
            if (wrong < best && down >= 1) {
                best = wrong;
                up_ = up;
                down_ = (int)down;
            }
        }
    }
    const double cut = ratio * 0.945, beta = 9.0;
    table_.resize((size_t)up_ * taps_);
    for (int p = 0; p < up_; p++) {
        float* row = &table_[(size_t)p * taps_];
        double sum = 0;
        std::vector<double> v(taps_);
        for (int k = 0; k < taps_; k++) {
            const double x = k - (half - 1) - (double)p / up_;
            const double w = x / half;
            const double window = std::fabs(w) >= 1 ? 0 : bessel(beta * std::sqrt(1 - w * w));
            const double s = std::fabs(x) < 1e-9 ? cut : std::sin(kPi * x * cut) / (kPi * x);
            sum += v[k] = s * window;
        }
        for (int k = 0; k < taps_; k++)
            row[k] = (float)(v[k] / sum);
    }
    for (auto& h : history_)
        h.assign(half - 1, 0.f);
}

void Resampler::run(std::vector<float>* out)
{
    const size_t have = history_[0].size();
    const uint64_t at = out_ * down_ / up_; // first input frame (plus silence) of the next output
    if (at + taps_ > first_ + have)
        return;
    const uint64_t last = first_ + have - taps_;
    const size_t count = (size_t)(((last + 1) * up_ - 1) / down_ + 1 - out_);
    const size_t base = out->size();
    out->resize(base + count * channels_);
    for (int c = 0; c < channels_; c++) {
        const float* h = history_[c].data();
        float* to = out->data() + base + c;
        for (size_t i = 0; i < count; i++) {
            const uint64_t p = (out_ + i) * down_;
            const float* in = h + (size_t)(p / up_ - first_);
            const float* t = &table_[(size_t)(p % up_) * taps_];
            float sum = 0;
            for (int k = 0; k < taps_; k++)
                sum += in[k] * t[k];
            to[i * channels_] = sum;
        }
    }
    out_ += count;
    const uint64_t next = out_ * down_ / up_;
    const size_t drop = (size_t)std::min<uint64_t>(next - first_, have);
    for (auto& h : history_)
        h.erase(h.begin(), h.begin() + drop);
    first_ += drop;
}

void Resampler::push(const float* in, size_t frames, std::vector<float>* out)
{
    while (frames) { // in blocks that fit in the cache
        const size_t n = std::min<size_t>(frames, 8192);
        for (int c = 0; c < channels_; c++) {
            auto& h = history_[c];
            const size_t old = h.size();
            h.resize(old + n);
            for (size_t i = 0; i < n; i++)
                h[old + i] = in[i * channels_ + c];
        }
        in_ += n;
        in += n * channels_;
        frames -= n;
        run(out);
    }
}

void Resampler::finish(std::vector<float>* out)
{
    const uint64_t total = (in_ * up_ + down_ - 1) / down_;
    if (out_ >= total)
        return;
    const uint64_t before = out_;
    const size_t base = out->size();
    for (auto& h : history_)
        h.resize(h.size() + taps_, 0.f);
    run(out);
    out->resize(base + (size_t)(std::min(out_, total) - before) * channels_);
}

uint32_t speaker_mask(int channels)
{
    static const uint32_t masks[] = {0, 0x4, 0x3, 0x7, 0x33, 0x37, 0x3F, 0x13F, 0x63F};
    return channels >= 0 && channels <= 8 ? masks[channels] : 0;
}

void mix_channels(const float* in, size_t frames, int from, uint32_t mask, int to, std::vector<float>* out)
{
    const size_t base = out->size();
    out->resize(base + frames * to);
    float* o = out->data() + base;
    if (from == to) {
        memcpy(o, in, frames * to * sizeof(float));
        return;
    }
    if (from == 1) {
        for (size_t i = 0; i < frames; i++)
            for (int c = 0; c < to; c++)
                o[i * to + c] = in[i];
        return;
    }
    // Share of each input channel on each side. Center and surround go 3 dB lower, and the
    // channel of low frequencies is left out, as in broadcast.
    if (!mask)
        mask = speaker_mask(from);
    float side[2][32] = {};
    float most = 0;
    for (int c = 0, bit = -1; c < from && c < 32; c++) {
        do
            bit++;
        while (bit < 32 && !(mask >> bit & 1));
        const float k = 0.70710678f;
        float l = 0, r = 0;
        switch (bit) {
        case 0: l = 1; break;
        case 1: r = 1; break;
        case 2: l = r = k; break;
        case 3: break;
        case 6: l = 1; break; // front left and right of center
        case 7: r = 1; break;
        case 8: // back center, and the ones over the middle
        case 11:
        case 13:
        case 16: l = r = 0.5f; break;
        default:
            if (bit < 32) {
                const bool left = bit == 4 || bit == 9 || bit == 12 || bit == 15;
                (left ? l : r) = k;
            } else { // speakers that nobody named
                l = r = 0.5f;
            }
        }
        side[0][c] = l;
        side[1][c] = r;
    }
    float sums[2] = {};
    for (int c = 0; c < from && c < 32; c++) {
        if (to == 1)
            side[0][c] = (side[0][c] + side[1][c]) * 0.5f;
        sums[0] += side[0][c];
        sums[1] += side[1][c];
    }
    most = to == 1 ? sums[0] : std::max(sums[0], sums[1]);
    const float gain = most > 1 ? 1 / most : 1;
    for (size_t i = 0; i < frames; i++)
        for (int t = 0; t < to; t++) {
            float sum = 0;
            for (int c = 0; c < from && c < 32; c++)
                sum += in[i * from + c] * side[t][c];
            o[i * to + t] = sum * gain;
        }
}
