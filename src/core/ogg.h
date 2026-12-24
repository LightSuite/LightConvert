#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

// Ogg pages and the header of Opus.

struct OggPacket {
    std::vector<uint8_t> data;
    int64_t granule = -1; // of its page, only in the last packet that ends in it
    bool last = false;    // end of the stream
};

// Packets of the first stream of a file that is in memory.
class OggReader {
public:
    OggReader(const uint8_t* data, size_t size) : data_(data), size_(size) {}
    bool next(OggPacket* out);

    // Jumps to the page before the first one that reaches granule, and gives the granule where
    // the next packet starts. Does nothing when there is no such page.
    bool skip_to(int64_t granule, int64_t* start);

    int64_t last_granule() const; // of the whole stream; -1 if there is none
    bool chained() const;         // another stream follows the first one

private:
    struct Page {
        size_t body = 0, end = 0;
        const uint8_t* lacing = nullptr;
        int segments = 0;
        uint32_t serial = 0;
        uint8_t flags = 0;
        int64_t granule = -1;
    };
    bool page_at(size_t* at, Page* p) const; // the next one from at, which moves to its start
    bool next_page();

    const uint8_t* data_;
    size_t size_, at_ = 0, body_ = 0;
    Page page_;
    int segment_ = 0;
    bool started_ = false, joined_ = false;
    uint32_t serial_ = 0;
    std::vector<uint8_t> partial_;
};

struct OpusHeader {
    int channels = 0;
    int skip = 0;      // samples at 48000 Hz that the decoder needs before the music
    int gain = 0;      // in 1/256 dB
    int family = 0;
    int streams = 1, coupled = 0;
    uint8_t map[255] = {};
};
bool parse_opus_header(const uint8_t* data, size_t size, OpusHeader* out);

// Samples at 48000 Hz in a packet; 0 if it is damaged.
int opus_packet_samples(const uint8_t* data, size_t size);
