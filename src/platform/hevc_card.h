#pragma once

#include "win.h"

#include <memory>

#include "hevc.h"
#include "pixels.h"

// Draws the pictures of HEVC with the part of the graphics card that is made for it, so nobody
// needs HEVC Video Extensions. All the cards since 2016 or so have it; virtual machines do not.
class HevcCard {
public:
    HevcCard();
    ~HevcCard();
    HevcCard(const HevcCard&) = delete;
    HevcCard& operator=(const HevcCard&) = delete;

    // Gets ready for a video. False when no card of this computer draws it.
    bool open(const HevcSps& sps);
    HRESULT draw(const HevcPicture& p);

    // Asks for the picture of a slot, that can be used for another one then. They come back in
    // the same order, and up to kWaiting can wait: the card works in the meantime.
    static const int kWaiting = 3;
    HRESULT send(int slot);
    int waiting() const { return waiting_; }
    // Gives the visible part of the oldest one, or as much of it as it is asked: NV12, or P010
    // with more than 8 bits.
    HRESULT receive(uint8_t* y, uint8_t* uv, int stride, int width, int height);
    void drop() { waiting_ = 0; }

private:
    struct Card;
    std::unique_ptr<Card> card_;
    int coded_width_ = 0, coded_height_ = 0, rows_ = 0, bits_ = 0, slots_ = 0;
    int width_ = 0, height_ = 0, left_ = 0, top_ = 0; // the visible part
    int first_ = 0, waiting_ = 0;
    unsigned number_ = 0;
};

// While one of these exists, Media Foundation finds in this thread a decoder of HEVC that uses
// the card. Nobody else has to see it: what reads the titles of a file asks for it again and
// again with some damaged ones.
class HevcHere {
public:
    HevcHere();
    ~HevcHere();
};
struct IMFMediaType;
bool is_deep_hevc(IMFMediaType* type); // more than 8 bits
