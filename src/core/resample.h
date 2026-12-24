#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

// Changes the sample rate with a windowed sinc. The output starts at the same instant as the
// input and lasts the same.
class Resampler {
public:
    Resampler(int from, int to, int channels);
    void push(const float* in, size_t frames, std::vector<float>* out); // adds to out
    void finish(std::vector<float>* out);

private:
    void run(std::vector<float>* out);
    int up_, down_, channels_, taps_;
    std::vector<float> table_;                // taps_ numbers for each of the up_ phases
    std::vector<std::vector<float>> history_; // one for each channel
    uint64_t in_ = 0, out_ = 0;               // frames so far
    uint64_t first_ = 0;                      // position of history_[c][0], counting the silence before
};

// Joins or repeats channels. mask says which speakers the input has (0 for the usual ones).
// to is 1 or 2, or anything when from has 1 channel.
void mix_channels(const float* in, size_t frames, int from, uint32_t mask, int to, std::vector<float>* out);

// The usual speakers for a number of channels.
uint32_t speaker_mask(int channels);
