#pragma once

#include <cstdint>
#include <string>

#include "job.h"
#include "win.h"

// The pages of a PDF, and the SVG drawings that can be slow, are drawn by another process of this
// same program. Nothing can stop Windows in the middle of a page, and a file of 2 KB can keep it
// busy for hours or fill the memory: a process can be ended. They talk through a pipe that only they have, in turns:
//   parent: PdfAsk and its text        child: Opened
//   parent: PdfList and its pages      child: Measured
//   parent: how many threads           child: Drawn for each page, or Failed
// and for a drawing:
//   parent: SvgAsk and the drawing     child: Drawn, with the pixels in the memory of both, or Failed
// Neither trusts the other. All that comes back has a fixed size.

extern const wchar_t kPdfChild[]; // its only argument
int pdf_child();                  // the whole program of the child; nothing without a parent

struct PdfAsk {
    char magic[16];
    int32_t to, dpi, max_side, quality;
    uint32_t path, password; // characters that follow
};
static const char kPdfMagic[16] = "LightConvert 1";

struct SvgAsk {
    char magic[16];
    int32_t width, height;
    uint64_t pixels; // the memory for them, as a handle of the child
    uint64_t size;   // bytes that follow
};
static const char kSvgMagic[16] = "LightConvert S1";

struct PdfList {
    uint32_t count, size; // bytes that follow: for each page its number, the length of its path and the path
};

struct PdfReply {
    enum Kind : uint32_t { Opened = 1, Measured, Drawn, Failed };
    uint32_t kind;
    uint32_t number;   // Opened: pages of the file. Measured: pixels of the biggest. Drawn: place in the list
    uint32_t dpi;      // Drawn: only when it is lower than what was asked
    wchar_t text[240]; // Failed
};

class PdfProcess {
public:
    PdfProcess() = default;
    ~PdfProcess(); // ends it, whatever it is doing
    PdfProcess(const PdfProcess&) = delete;
    PdfProcess& operator=(const PdfProcess&) = delete;

    // seconds limits the time of processor, not the one of the clock. 0 has no limit.
    bool start(std::wstring* error, int seconds = 0);
    HANDLE give(HANDLE h) const; // the same handle for the child; 0 when it cannot
    // Both return false when the job is cancelled or the child is gone.
    bool send(const Job& job, const void* data, size_t size);
    bool receive(const Job& job, PdfReply* reply);

    // The same in two steps, to wait for several.
    void expect();
    HANDLE ready() const { return event_; }
    bool take(PdfReply* reply);

    bool too_big(); // it asked for more memory than it may have
    bool too_slow() { return too_big(), too_slow_; }

private:
    bool wait(const Job& job, OVERLAPPED& o, DWORD size);
    HANDLE job_ = nullptr, port_ = nullptr, pipe_ = INVALID_HANDLE_VALUE, process_ = nullptr, event_ = nullptr;
    OVERLAPPED read_{};
    PdfReply reply_;
    bool reading_ = false, too_big_ = false, too_slow_ = false;
};

const int kPdfMostGigabytes = 3; // for each process

// For the child.
bool pipe_read(HANDLE pipe, void* to, size_t size);
void pipe_reply(HANDLE pipe, uint32_t kind, uint32_t number = 0, uint32_t dpi = 0, const std::wstring& text = L"");
bool draw_svg_for_parent(HANDLE pipe); // after the magic
