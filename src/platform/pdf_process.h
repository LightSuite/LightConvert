#pragma once

#include <cstdint>
#include <string>

#include "job.h"
#include "win.h"

// The pages of a PDF are drawn by another process of this same program. Nothing can stop Windows
// in the middle of a page, and a file of 2 KB can keep it busy for hours or fill the memory: a
// process can be ended. They talk through a pipe that only they have, in turns:
//   parent: PdfAsk and its text        child: Opened
//   parent: PdfList and its pages      child: Measured
//   parent: how many threads           child: Drawn for each page, or Failed
// Neither trusts the other. All that comes back has a fixed size.

extern const wchar_t kPdfChild[]; // its only argument
int pdf_child();                  // the whole program of the child; nothing without a parent

struct PdfAsk {
    char magic[16];
    int32_t to, dpi, max_side, quality;
    uint32_t path, password; // characters that follow
};
static const char kPdfMagic[16] = "LightConvert 1";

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

    bool start(std::wstring* error);
    // Both return false when the job is cancelled or the child is gone.
    bool send(const Job& job, const void* data, size_t size);
    bool receive(const Job& job, PdfReply* reply);

    // The same in two steps, to wait for several.
    void expect();
    HANDLE ready() const { return event_; }
    bool take(PdfReply* reply);

    bool too_big(); // it asked for more memory than it may have

private:
    bool wait(const Job& job, OVERLAPPED& o, DWORD size);
    HANDLE job_ = nullptr, port_ = nullptr, pipe_ = INVALID_HANDLE_VALUE, process_ = nullptr, event_ = nullptr;
    OVERLAPPED read_{};
    PdfReply reply_;
    bool reading_ = false, too_big_ = false;
};

const int kPdfMostGigabytes = 3; // for each process
