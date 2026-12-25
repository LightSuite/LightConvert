#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>

// Sound without compression inside AIFF, AIFC, WAV and RF64 files.

struct PcmLayout {
    enum Kind : uint8_t { Int, Unsigned, Float, Ulaw, Alaw } kind = Int;
    bool big_endian = false;
    int bits = 0;       // that a sample takes in the file: 8, 16, 24, 32 or 64
    int channels = 0;
    int rate = 0;
    uint32_t mask = 0;  // speakers as in WAVEFORMATEXTENSIBLE; 0 when the file does not say
    uint64_t data = 0;  // where the samples start
    uint64_t frames = 0;

    int frame_bytes() const { return channels * bits / 8; }
};

// Reads size bytes at a position. False if they are not there.
using ReadAt = std::function<bool(uint64_t at, void* to, size_t size)>;

enum class PcmStatus { Ok, Bad, Unsupported };
PcmStatus parse_aiff(const ReadAt& read, uint64_t size, PcmLayout* out);
PcmStatus parse_wav(const ReadAt& read, uint64_t size, PcmLayout* out); // Unsupported for compressed ones

// Samples to numbers from -1 to 1.
void pcm_to_float(const PcmLayout& l, const uint8_t* in, size_t samples, float* out);

// Numbers to 16 or 24 bits, low byte first.
void float_to_pcm(const float* in, size_t samples, int bits, uint8_t* out);

// What LAME and most encoders write at the start of an MP3: the silence that they had to add.
struct Mp3Gaps {
    int frame = 0;               // samples in each frame; 0 when the file does not say anything
    int before = 0, after = 0;   // samples to throw away
    int64_t samples = 0;         // of the original sound
    bool joined = false;         // more files follow the first one, and samples is a guess
};
Mp3Gaps read_mp3_gaps(const ReadAt& read, uint64_t size);
