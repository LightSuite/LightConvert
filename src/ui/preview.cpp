#include "preview.h"

#include <algorithm>
#include <new>

#include "engines.h"
#include "routes.h"

static const uint64_t kMostPixels = 150000000;

static bool from_image(const Job& job, const std::wstring& path, Fmt format, int width, int height, Preview* out)
try {
    ImageFile f;
    Picture p;
    std::wstring ignored;
    int w, h;
    if (!f.open(path, format, &ignored, &job) || !f.size(0, &w, &h))
        return false;
    out->full_width = w;
    out->full_height = h;
    // Only a JPEG can be read small.
    const uint64_t pixels = format == Fmt::Jpg ? 0 : (uint64_t)w * h;
    if (pixels > kMostPixels)
        return false;
    const PixelMemory memory(job, pixels * 4);
    if (job.cancelled())
        return false;
    const double k = std::min({1.0, (double)width / w, (double)height / h});
    if (!f.load(0, std::max(1, (int)(std::max(w, h) * k)), false, &p, &ignored) || !read_bitmap(p.pixels.get(), &out->image))
        return false;
    out->checkers = p.alpha;
    return true;
} catch (const std::bad_alloc&) {
    return false;
}

static bool from_text(const std::wstring& path, Preview* out)
{
    Buffer start;
    if (!read_start(path, &start, 6000))
        return false;
    out->text = widen(decode_text(start.data.get(), start.size, Encoding::Auto, nullptr, true));
    // Tabs and very long lines would leave nothing to see.
    for (wchar_t& c : out->text)
        if (c == L'\t' || (c < 32 && c != L'\n'))
            c = L' ';
    return true;
}

std::shared_ptr<Preview> make_preview(const std::wstring& path, Fmt format, int width, int height, const std::wstring& temp, const std::atomic<bool>* cancel)
{
    auto out = std::make_shared<Preview>();
    const FormatInfo& info = format_info(format);
    Job job;
    job.cancel = cancel;
    if (info.family == Family::Image && format != Fmt::Svg) {
        from_image(job, path, format, width, height, out.get());
        return out;
    }
    if (format == Fmt::Md || format == Fmt::Txt || format == Fmt::Csv || format == Fmt::Tsv || format == Fmt::Json || format == Fmt::Ndjson) {
        from_text(path, out.get());
        return out;
    }
    // The rest converts once more, to something that can be seen. The bigger ones would take
    // too long for what they show.
    const bool as_text = format == Fmt::Xlsx || info.family == Family::Archive;
    if (info.family == Family::Audio || (as_text && file_size(path) > (20 << 20)))
        return out;
    job.input = path;
    job.most_output = 256 << 20;
    job.output_dir = temp;
    job.from = format;
    job.to = as_text ? Fmt::Txt : Fmt::Png;
    job.options.pages = L"1";
    // Windows draws letters of two pixels as black spots. A bigger page made smaller looks like one.
    job.options.max_side = as_text ? 0 : std::max(2 * std::max(width, height), 800);
    const Result r = convert(job);
    if (r.ok && !r.files.empty())
        as_text ? from_text(r.files[0], out.get()) : from_image(job, r.files[0], Fmt::Png, width, height, out.get());
    out->full_width = out->full_height = 0;
    return out;
}
