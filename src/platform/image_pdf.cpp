#include "image.h"

#include <algorithm>
#include <cstring>

#include "engines.h"
#include "jpeg_info.h"
#include "pdf_writer.h"

// Differences with the row above and the pixel on the left are smaller numbers than the
// pixels, and compress much better. Each row uses whatever gives the smallest ones.
static void filter_row(const uint8_t* row, const uint8_t* above, size_t n, size_t bpp, std::string* out, uint8_t* work)
{
    int best = 0;
    uint64_t best_sum = ~0ull;
    for (int kind = 0; kind < 5; kind++) {
        if (kind == 3) // the average almost never wins
            continue;
        uint64_t sum = 0;
        uint8_t* w = work + (size_t)kind * n;
        for (size_t i = 0; i < n; i++) {
            const int a = i >= bpp ? row[i - bpp] : 0, b = above[i], c = i >= bpp ? above[i - bpp] : 0;
            int guess = 0;
            if (kind == 1)
                guess = a;
            else if (kind == 2)
                guess = b;
            else if (kind == 4) {
                const int pa = std::abs(b - c), pb = std::abs(a - c), pc = std::abs(a + b - 2 * c);
                guess = pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
            }
            w[i] = (uint8_t)(row[i] - guess);
            sum += w[i] < 128 ? w[i] : 256 - w[i];
        }
        if (sum < best_sum) {
            best_sum = sum;
            best = kind;
        }
    }
    *out += (char)best;
    out->append((const char*)work + (size_t)best * n, n);
}

int add_jpeg(PdfWriter& pdf, const uint8_t* data, size_t size, const JpegInfo& j, bool* whole)
{
    const std::string clean = strip_jpeg(data, size, whole);
    const char* space = j.components == 1 ? "/DeviceGray" : j.components == 4 ? "/DeviceCMYK" : "/DeviceRGB";
    std::string color = space;
    // The bytes 16 to 19 of a profile say its kind of color.
    const char* kind = j.components == 1 ? "GRAY" : j.components == 4 ? "CMYK" : "RGB ";
    if (j.icc.size() > 128 && !j.icc.compare(16, 4, kind))
        color = "[/ICCBased " + std::to_string(pdf.stream("/N " + std::to_string(j.components) + "/Alternate" + space, j.icc.data(), j.icc.size(), true)) + " 0 R]";
    return pdf.stream("/Type/XObject/Subtype/Image/Width " + std::to_string(j.width) + "/Height " + std::to_string(j.height) + "/BitsPerComponent 8/ColorSpace" + color +
                          (j.components == 4 && j.adobe ? "/Decode[1 0 1 0 1 0 1 0]" : "") + "/Filter/DCTDecode",
                      clean.data(), clean.size(), false);
}

int add_picture(PdfWriter& pdf, const Picture& p, const Job& job, bool photo, std::wstring* error)
{
    const Options& o = job.options;
    Com<IWICBitmapSource> s = p.alpha ? flatten(p.pixels.get(), o.black_background) : to_format(p.pixels.get(), p.gray ? GUID_WICPixelFormat8bppGray : GUID_WICPixelFormat24bppBGR);
    if (!s) {
        *error = error_text(WINCODEC_ERR_BADIMAGE);
        return 0;
    }
    if (photo) {
        Picture flat = p;
        flat.pixels = stoppable(s.get(), job);
        flat.alpha = flat.indexed = flat.deep = false;
        Com<IStream> mem;
        HGLOBAL g = nullptr;
        STATSTG st{};
        if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, mem.put())) || !encode_picture(flat, Fmt::Jpg, o, mem.get(), error) || FAILED(mem->Stat(&st, STATFLAG_NONAME)) ||
            FAILED(GetHGlobalFromStream(mem.get(), &g)))
            return 0;
        const uint8_t* data = static_cast<const uint8_t*>(GlobalLock(g));
        JpegInfo info;
        const int id = read_jpeg_info(data, (size_t)st.cbSize.QuadPart, &info) ? add_jpeg(pdf, data, (size_t)st.cbSize.QuadPart, info) : 0;
        GlobalUnlock(g);
        return id;
    }

    const UINT w = (UINT)p.width, h = (UINT)p.height, bpp = p.gray && !p.alpha ? 1 : 3, row = w * bpp, strip = std::max(1u, std::min(64u, (16u << 20) / row));
    std::unique_ptr<uint8_t[]> px(new uint8_t[(size_t)row * (strip + 1)]()), work(new uint8_t[(size_t)row * 5]);
    std::string packed = "\x78\x9C", rows;
    uint32_t sum = 1;
    Deflater d(
        [&](const uint8_t* at, size_t n) {
            packed.append((const char*)at, n);
            // It is not in the file yet, but it already has to fit.
            return !job.most_output || packed.size() <= job.most_output || reserve_output(job, packed.size());
        },
        5);
    for (UINT y = 0; y < h; y += strip) {
        if (job.cancelled())
            return 0;
        // The last row of the strip before is the one above the first of this.
        const UINT n = std::min(strip, h - y);
        if (y)
            memcpy(px.get(), px.get() + (size_t)row * strip, row);
        const WICRect r{0, (INT)y, (INT)w, (INT)n};
        const HRESULT hr = s->CopyPixels(&r, row, row * n, px.get() + row);
        if (FAILED(hr)) {
            *error = error_text(hr);
            return 0;
        }
        if (bpp == 3)
            for (uint8_t *q = px.get() + row, *end = q + (size_t)row * n; q < end; q += 3)
                std::swap(q[0], q[2]);
        rows.clear();
        for (UINT k = 1; k <= n; k++)
            filter_row(px.get() + (size_t)row * k, px.get() + (size_t)row * (k - 1), row, bpp, &rows, work.get());
        sum = adler32(sum, rows.data(), rows.size());
        if (!d.write(rows.data(), rows.size()))
            return 0;
    }
    d.finish();
    for (int i = 24; i >= 0; i -= 8)
        packed += (char)(sum >> i);
    return pdf.stream("/Type/XObject/Subtype/Image/Width " + std::to_string(w) + "/Height " + std::to_string(h) + "/BitsPerComponent 8/ColorSpace" + (bpp == 1 ? "/DeviceGray" : "/DeviceRGB") +
                          "/Filter/FlateDecode/DecodeParms<</Predictor 15/Colors " + std::to_string(bpp) + "/Columns " + std::to_string(w) + ">>",
                      packed.data(), packed.size(), false);
}

void picture_points(int width, int height, double dpi_x, double dpi_y, double* w, double* h)
{
    const auto usable = [](double d) { return d >= 50 && d <= 2400 ? d : 96.0; };
    *w = width * 72.0 / usable(dpi_x);
    *h = height * 72.0 / usable(dpi_y);
    // A4 in the direction of the picture.
    const double most_w = *w > *h ? 841.89 : 595.28, most_h = *w > *h ? 595.28 : 841.89;
    const double k = std::min({1.0, most_w / *w, most_h / *h});
    *w = std::max(3.0, *w * k);
    *h = std::max(3.0, *h * k);
}

// How to place the picture for each EXIF orientation. PDF has its origin at the bottom.
static std::string placement(int turn, double w, double h)
{
    static const signed char m[9][6] = {{1, 0, 0, 1, 0, 0}, {1, 0, 0, 1, 0, 0}, {-1, 0, 0, 1, 1, 0}, {-1, 0, 0, -1, 1, 1}, {1, 0, 0, -1, 0, 1},
                                        {0, -1, -1, 0, 1, 1}, {0, -1, 1, 0, 0, 1}, {0, 1, 1, 0, 0, 0}, {0, 1, -1, 0, 1, 0}};
    const signed char* a = m[turn];
    return "q " + pdf_number(a[0] * w) + " " + pdf_number(a[1] * h) + " " + pdf_number(a[2] * w) + " " + pdf_number(a[3] * h) + " " + pdf_number(a[4] * w) + " " + pdf_number(a[5] * h) +
           " cm /Im0 Do Q";
}

static void add_page(PdfWriter& pdf, int image, int turn, int width, int height, double dpi_x, double dpi_y)
{
    double w, h;
    if (turn > 4) {
        std::swap(width, height);
        std::swap(dpi_x, dpi_y);
    }
    picture_points(width, height, dpi_x, dpi_y, &w, &h);
    pdf.page(w, h, placement(turn, w, h), "/XObject<</Im0 " + std::to_string(image) + " 0 R>>");
}

static const wchar_t kNoCamera[] = L"The camera data of the photo is not kept in PDF";

static void save(PdfWriter& pdf, OutputFile& out, const Job& job, Result* r)
{
    if (!pdf.finish(narrow(file_stem(job.input))) && pdf.too_big())
        r->error = L"The PDF would have more than 10 GB. Split the file and try again";
    else
        out.commit(r); // it knows if something was not written
}

Result engine_image_pdf(const Job& job)
{
    Result r;
    OutputFile out;
    if (!out.open(job, &r.error))
        return r;
    PdfWriter pdf([&](const uint8_t* d, size_t n) { return out.write(d, n); });

    // A JPEG that keeps its size goes in as it is, so the quality of the options does not matter.
    if (job.from == Fmt::Jpg && !job.options.max_side) {
        Buffer file;
        JpegInfo info;
        if (!read_file(job.input, &file, &r.error))
            return r;
        if (read_jpeg_info(file.data.get(), file.size, &info) && info.bits == 8 && (info.components == 1 || info.components == 3 || info.components == 4)) {
            bool whole = false;
            const int id = add_jpeg(pdf, file.data.get(), file.size, info, &whole);
            add_page(pdf, id, info.orientation, info.width, info.height, info.dpi_x, info.dpi_y);
            // Only the end: looking at all the pixels takes as long as everything else here.
            if (!whole)
                r.note(kCutPicture);
            if (info.camera && !job.options.strip_metadata)
                r.note(kNoCamera);
            save(pdf, out, job, &r);
            return r;
        }
    }

    ImageFile in;
    if (!in.open(job.input, job.from, &r.error, &job))
        return r;
    DamageCheck check(job.input, job.from);
    const int count = job.from == Fmt::Tiff ? in.count() : 1;
    if (too_many_pages(count, &r.error))
        return r;
    const bool photo = job.from == Fmt::Jpg || job.from == Fmt::Heic || job.from == Fmt::Dng || job.from == Fmt::Avif || job.from == Fmt::Jxl || job.from == Fmt::Webp;
    for (int i = 0; i < count; i++) {
        if (job.cancelled())
            return stopped();
        Picture p;
        const PixelMemory memory(job, in.memory(i, job.options.max_side));
        if (job.cancelled())
            return stopped();
        if (!in.load(i, job.options.max_side, false, &p, &r.error))
            return r;
        const int id = add_picture(pdf, p, job, photo && !p.alpha, &r.error);
        if (!id)
            return r;
        add_page(pdf, id, 1, p.width, p.height, p.dpi_x, p.dpi_y);
        if (p.alpha)
            r.note(std::wstring(L"Transparent areas are now ") + (job.options.black_background ? L"black" : L"white"));
        if (!job.options.strip_metadata && in.has_metadata(i))
            r.note(kNoCamera);
        in.add_notes(&r);
        job.report((i + 1.0) / count);
    }
    if (check.damaged(job))
        r.note(kCutPicture);
    if (in.count() > count)
        r.note(L"Only the first of " + std::to_wstring(in.count()) + L" frames was used");
    save(pdf, out, job, &r);
    return r;
}
