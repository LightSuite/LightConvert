#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

// The headers of HEVC (H.265). The graphics card draws the pictures, and this says what it needs
// to know for each one: sizes and tools, where its slices are, which pictures it refers to, and
// when each one has to be shown. Only the first layer: the others are depth, transparency or the
// second eye.

static const int kHevcSlots = 17; // places for pictures that the biggest video needs

// The biggest numbers that pictures are predicted from, for one kind of picture.
struct HevcRefSet {
    int before = 0, after = 0; // how many of each
    int delta[16] = {};        // distance in order, first the ones before
    bool used[16] = {};        // by this picture; the others are for the next ones
    int count() const { return before + after; }
};

struct HevcScaling {
    uint8_t s4[6][16], s8[6][64], s16[6][64], s32[2][64], dc16[6], dc32[2]; // in the order of the file
};

struct HevcSps {
    std::vector<uint8_t> raw;
    int id = 0, width = 0, height = 0; // of the blocks
    int left = 0, top = 0, show_width = 0, show_height = 0;
    int chroma = 1, luma_bits = 8, chroma_bits = 8, poc_bits = 4;
    int buffers = 1, reorder = 0; // pictures that are kept, and that wait for others to be shown
    int min_block = 3, diff_block = 0, min_transform = 2, diff_transform = 0, depth_inter = 0, depth_intra = 0;
    bool scaling = false, amp = false, sao = false, pcm = false, pcm_no_filter = false, distant = false, motion = false, smooth = false;
    int pcm_luma = 8, pcm_chroma = 8, pcm_min = 3, pcm_diff = 0;
    HevcScaling lists;
    std::vector<HevcRefSet> sets;
    std::vector<int> distant_poc;
    std::vector<bool> distant_used;
    // Colors, with the numbers of the standard. 2 is not known.
    int primaries = 2, transfer = 2, matrix = 2;
    bool colors = false, full = false; // colors says that the file tells something

    int bits() const { return luma_bits > chroma_bits ? luma_bits : chroma_bits; }
};

struct HevcPps {
    int id = 0, sps = 0, extra_bits = 0, ref0 = 1, ref1 = 1, qp = 0, qp_depth = 0, cb = 0, cr = 0, beta = 0, tc = 0, merge = 0;
    bool dependent = false, output_flag = false, hide_signs = false, cabac_init = false, constrained = false, skip = false, qp_delta = false, slice_chroma = false,
         weighted = false, biweighted = false, bypass = false, tiles = false, sync = false, uniform = true, across_tiles = true, across_slices = false,
         deblock_override = false, no_deblock = false, scaling = false, lists_change = false, slice_extension = false;
    std::vector<int> columns, rows; // of the tiles, in blocks; without the last one when they are not uniform
    HevcScaling lists;
};

struct HevcSlice {
    const uint8_t* data = nullptr; // with its two bytes of header, without start code
    size_t size = 0;
};

struct HevcPicture {
    std::shared_ptr<const HevcSps> sps;
    std::shared_ptr<const HevcPps> pps;
    struct Ref {
        int slot = 0, poc = 0;
        bool distant = false;
    };
    std::vector<Ref> refs;                  // up to 15
    uint8_t before[8], after[8], distant[8]; // places in refs, and 255 for nothing
    int slot = 0, poc = 0;
    bool irap = false, idr = false;
    int set_bits = 0, set_deltas = 0;
    std::vector<HevcSlice> slices; // of the data that was read: use them before it goes away
    std::vector<int> show_first;   // slots to show before drawing this one, because it may use one of them
    std::vector<int> show;         // and after
};

class HevcReader {
public:
    // Pieces with start codes, as in MKV, TS and what Media Foundation gives.
    // False when it has something that no card draws, or the headers are damaged.
    bool read(const uint8_t* data, size_t size, std::vector<HevcPicture>* out);
    // Pieces with their size before, as in MP4 and HEIC.
    bool read_sized(const uint8_t* data, size_t size, int size_bytes, std::vector<HevcPicture>* out);
    // The last pictures. What comes next starts again.
    void end(std::vector<int>* show);
    // What comes next is another part of the video, and nobody wants the pictures that are left.
    void forget();

    std::shared_ptr<const HevcSps> any_sps() const; // to know the size before the first picture
    bool damaged = false; // some picture was not there when another one needed it

private:
    struct Slot {
        int poc = 0;
        bool used = false, ref = false, distant = false, show = false;
    };
    bool piece(const uint8_t* p, size_t n, std::vector<HevcPicture>* out);
    bool first_slice(const uint8_t* p, size_t n, std::vector<HevcPicture>* out);
    bool too_many(const HevcSps& sps) const;
    bool show_next(std::vector<int>* to);
    int find(int poc, int mask) const;

    std::shared_ptr<const HevcSps> sps_[16];
    std::shared_ptr<const HevcPps> pps_[64];
    std::shared_ptr<const HevcSps> now_;
    Slot slots_[kHevcSlots];
    int base_poc_ = 0;
    bool start_ = true, skip_leading_ = false, drawing_ = false;
};

// The sets of headers that MP4 and HEIC keep apart, as pieces with start codes. size_bytes is
// for the pieces of the pictures.
bool hevc_headers(const uint8_t* hvcc, size_t size, std::vector<uint8_t>* out, int* size_bytes);
