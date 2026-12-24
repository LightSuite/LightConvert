#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>

// Own deflate (RFC 1951), small and streaming, for ZIP, gzip and PDF.

// Receives a piece of data. Returns false to stop.
using ByteSink = std::function<bool(const uint8_t* data, size_t size)>;

// Gives up to size bytes and returns how many. 0 is the end.
using ByteSource = std::function<size_t(uint8_t* to, size_t size)>;

uint32_t crc32(uint32_t crc, const void* data, size_t size); // start with 0
uint32_t adler32(uint32_t adler, const void* data, size_t size); // start with 1
// The one of two pieces together, from the one of each. size is of the second piece.
uint32_t adler32_join(uint32_t a, uint32_t b, uint64_t size);

class Deflater {
public:
    // effort: 1 is the fastest, 9 the smallest.
    explicit Deflater(ByteSink sink, int effort = 5);
    ~Deflater();
    bool write(const void* data, size_t size);
    bool finish();
    // Ends at a whole byte, but another Deflater can go on from there: so several threads can
    // each compress a piece.
    bool finish_piece();

private:
    struct State;
    std::unique_ptr<State> s_;
};

enum class InflateStatus {
    Ok,
    Bad,     // damaged or cut data
    TooBig,  // more than the limit
    Stopped  // the sink returned false
};

// Decompresses until the end of the deflate data. used, if given, gets the bytes of the
// compressed data, so what follows it (the end of a gzip file) can be found.
InflateStatus inflate(const ByteSource& in, const ByteSink& out, uint64_t limit, uint64_t* used = nullptr);
InflateStatus inflate(const void* data, size_t size, const ByteSink& out, uint64_t limit, uint64_t* used = nullptr);
