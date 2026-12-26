#pragma once

#include <atomic>
#include <functional>
#include <string>
#include <vector>

#include "format.h"
#include "text.h"

// The contract between the engines, the command line and the window.

// Auto needs a date that can only be read in one way, like 31/12/2026.
enum class DateOrder : uint8_t { Auto, Dmy, Mdy };

// One set of options for every engine. Each one reads only what it understands.
// Zero means "keep what the original has" unless it says something else.
enum class SizeFor { Original, WhatsApp, Chosen };

struct Options {
    // Images
    int quality = 90;              // 30 to 100. JPEG, WebP (100 loses nothing), and video as a share of the usual bitrate
    int max_side = 0;              // longest side in pixels
    bool black_background = false; // behind transparent pixels; white by default
    bool strip_metadata = false;

    // PDF to image
    int dpi = 150;                 // 72 to 600
    std::wstring pages;            // "1-3,5"; empty for all
    std::wstring password;

    // Data
    char delimiter = 0;            // 0 finds it
    Encoding encoding = Encoding::Auto;
    bool detect_types = true;      // numbers and dates in XLSX instead of only text
    DateOrder date_order = DateOrder::Auto;

    // Audio and video
    int audio_kbps = 0;            // 0 uses 192
    int sample_rate = 0;
    int channels = 0;
    double start = 0.0;            // seconds
    double end = 0.0;              // 0 is the end of the file
    int video_height = 0;
    int fps = 0;
    SizeFor size_for = SizeFor::Original; // MP4: the most that it can weigh. What the user does not choose is chosen to fit
    int size_mb = 100;             // when it is Chosen
    bool mute = false;

    // Text to PDF
    bool letter = false;           // Letter instead of A4
    int margin_mm = 20;
    int font_pt = 11;              // 10, 11 or 12
};

// What a conversion has written. convert() makes one for each.
struct OutputCount {
    enum Reason { Fits, TooBig, DiskFull };
    std::atomic<uint64_t> bytes{0};
    std::atomic<int> refused{Fits};
};

struct Job {
    std::wstring input;
    std::wstring output_dir;       // created if it does not exist
    Fmt from = Fmt::None;
    Fmt to = Fmt::None;
    Options options;
    uint64_t most_output = 0;      // bytes; 0 has no limit but the space of the disk
    OutputCount* output = nullptr;
    const std::atomic<bool>* cancel = nullptr;
    std::function<void(double)> progress; // 0 to 1, from any thread

    bool cancelled() const { return cancel && cancel->load(std::memory_order_relaxed); }
    void report(double done) const
    {
        if (progress)
            progress(done);
    }
};

struct Result {
    bool ok = false;
    bool cancelled = false;
    std::vector<std::wstring> files;
    std::vector<std::wstring> notes; // what was lost or approximated, for the user
    std::wstring error;              // says what to do, never a bare HRESULT
    bool too_big = false;            // it stopped because of Job::most_output

    // Each note only once, whatever the number of pages or cells that cause it.
    void note(const std::wstring& text)
    {
        for (const std::wstring& n : notes)
            if (n == text)
                return;
        notes.push_back(text);
    }
};

inline Result fail(std::wstring error)
{
    Result r;
    r.error = std::move(error);
    return r;
}

inline Result stopped()
{
    Result r;
    r.cancelled = true;
    r.error = L"Stopped";
    return r;
}
