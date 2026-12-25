#include "pdf_picture.h"

#include <algorithm>
#include <cstring>

#include "png_writer.h"

static const double kMostPixels = 120e6;
static const int kRows = 64; // that are compressed at the same time

namespace {
struct Colors {
    int count = 0;       // values of each pixel, 0 when they are not known
    bool ink = false;    // more is darker
    std::string palette; // of an indexed one, already as blue, green, red
};

static uint32_t mix(const uint8_t* p, int count, bool ink) // 0xRRGGBB
{
    if (count == 1) {
        const uint32_t g = ink ? 255u - p[0] : p[0];
        return g << 16 | g << 8 | g;
    }
    if (count == 3)
        return (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2];
    const uint32_t light = 255u - p[3];
    return (255u - p[0]) * light / 255 << 16 | (255u - p[1]) * light / 255 << 8 | (255u - p[2]) * light / 255;
}

static Colors read_colors(PdfFile& file, PdfVal v, int depth = 0)
{
    Colors c;
    const auto plain = [&](const PdfVal& n) { return n.is("DeviceGray") || n.is("G") || n.is("CalGray") ? 1 : n.is("DeviceRGB") || n.is("RGB") || n.is("CalRGB") ? 3 : n.is("DeviceCMYK") || n.is("CMYK") ? 4 : 0; };
    if (v.kind == PdfKind::Name) {
        c.count = plain(v);
        return c;
    }
    if (v.kind != PdfKind::Array || depth > 4)
        return c;
    PdfLex lex(v);
    const PdfVal kind = file.resolve(lex.next());
    if (kind.is("ICCBased")) {
        const int n = pdf_int(file.number(file.resolve(lex.next()), "N"));
        c.count = n == 1 || n == 3 || n == 4 ? n : 0;
    } else if (kind.is("Separation")) {
        c.count = 1;
        c.ink = true;
    } else if (kind.is("Indexed") || kind.is("I")) {
        const Colors base = read_colors(file, file.resolve(lex.next()), depth + 1);
        lex.next();
        const PdfVal table = file.resolve(lex.next());
        std::string s;
        if (table.kind == PdfKind::String)
            s = file.bytes(table);
        else
            file.stream(table, &s, 65536);
        if (base.count && base.palette.empty()) {
            c.count = 1;
            c.palette.assign(768, 0);
            for (size_t i = 0; i < 256 && (i + 1) * (size_t)base.count <= s.size(); i++) {
                const uint32_t rgb = mix((const uint8_t*)s.data() + i * (size_t)base.count, base.count, base.ink);
                for (int k = 0; k < 3; k++)
                    c.palette[i * 3 + (size_t)k] = (char)(rgb >> (8 * k));
            }
        }
    } else {
        c.count = plain(kind);
    }
    return c;
}

// Rows of samples of any size as bytes.
struct Samples {
    std::string data;
    int width = 0, height = 0, count = 1, bits = 8;
    bool turned = false; // 0 is the most
    size_t stride() const { return ((size_t)width * (size_t)count * (size_t)bits + 7) / 8; }
    bool good() const { return width > 0 && height > 0 && data.size() >= stride(); }

    void row(int y, uint8_t* to, bool scale) const
    {
        const size_t n = (size_t)width * (size_t)count, at = (size_t)y * stride();
        const uint8_t* p = (const uint8_t*)data.data() + at;
        const size_t have = at < data.size() ? std::min(stride(), data.size() - at) : 0;
        for (size_t i = 0; i < n; i++) {
            const size_t bit = i * (size_t)bits, byte = bit / 8;
            if (byte >= have) {
                to[i] = scale ? 255 : 0;
                continue;
            }
            if (bits >= 8) {
                to[i] = p[byte];
            } else {
                const int most = (1 << bits) - 1, v = p[byte] >> (8 - bits - (int)(bit & 7)) & most;
                to[i] = (uint8_t)(scale ? v * 255 / most : v);
            }
            if (turned)
                to[i] = (uint8_t)((scale || bits >= 8 ? 255 : (1 << bits) - 1) - to[i]);
        }
    }
};

} // namespace

static bool read_samples(PdfFile& file, const PdfVal& v, size_t most, Samples* s, std::string* filter, PdfVal* parms)
{
    const bool mask = file.get(v, "ImageMask").is("true");
    const double w = file.number(v, "Width"), h = file.number(v, "Height"), bits = mask ? 1 : file.number(v, "BitsPerComponent", 8);
    if (!(w >= 1) || !(h >= 1) || w * h > kMostPixels || w > 1e6 || h > 1e6 || (bits != 1 && bits != 2 && bits != 4 && bits != 8 && bits != 16))
        return false;
    s->width = (int)w;
    s->height = (int)h;
    s->bits = (int)bits;
    PdfLex decode(file.get(v, "Decode"));
    const PdfVal first = decode.next(), second = decode.next();
    s->turned = first.kind == PdfKind::Number && second.kind == PdfKind::Number && first.number > second.number;
    return file.stream(v, &s->data, most, filter, parms);
}

static void add_number(std::vector<uint8_t>& out, uint32_t v, int bytes)
{
    for (int i = 0; i < bytes; i++)
        out.push_back((uint8_t)(v >> (8 * i)));
}

PictureStatus pdf_picture(PdfFile& file, uint32_t object, size_t most, std::vector<uint8_t>* out)
{
    const PdfVal v = file.object(object);
    Samples s;
    std::string filter;
    PdfVal parms;
    if (!read_samples(file, v, (size_t)kMostPixels * 4, &s, &filter, &parms))
        return PictureStatus::Damaged;
    const auto put = [&](const std::string& t) { out->insert(out->end(), t.begin(), t.end()); return out->size() <= most; };
    if (filter == "DCTDecode" || filter == "DCT") {
        put(s.data);
        return PictureStatus::Ok;
    }
    const bool mask = file.get(v, "ImageMask").is("true");
    if (filter == "CCITTFaxDecode" || filter == "CCF") {
        const double k = file.number(parms, "K");
        const bool light = file.get(parms, "BlackIs1").is("true") != s.turned;
        const uint32_t tags[][2] = {{256, (uint32_t)std::max(1.0, std::min(file.number(parms, "Columns", 1728), 1e6))}, {257, (uint32_t)s.height}, {258, 1}, {259, k < 0 ? 4u : 3u}, {262, light}, {273, 8 + 2 + 10 * 12 + 4}, {277, 1}, {278, (uint32_t)s.height}, {279, (uint32_t)s.data.size()}, {292, k > 0}};
        *out = {'I', 'I', '*', 0};
        add_number(*out, 8, 4);
        add_number(*out, 10, 2);
        for (const auto& t : tags) {
            add_number(*out, t[0], 2);
            add_number(*out, 4, 2);
            add_number(*out, 1, 4);
            add_number(*out, t[1], 4);
        }
        add_number(*out, 0, 4);
        put(s.data);
        return PictureStatus::Ok;
    }
    if (!filter.empty())
        return PictureStatus::Unknown;
    Colors c;
    if (mask)
        c.count = 1;
    else
        c = read_colors(file, file.get(v, "ColorSpace"));
    if (!c.count)
        return PictureStatus::Unknown;
    s.count = c.count;
    if (!s.good())
        return PictureStatus::Damaged;

    // What can be seen through.
    Samples a;
    const PdfVal soft = file.get(v, "SMask"), hard = file.get(v, "Mask"), veil = soft.kind == PdfKind::Dict ? soft : hard.kind == PdfKind::Dict ? hard : PdfVal();
    std::string other;
    const bool alpha = veil && read_samples(file, veil, (size_t)kMostPixels, &a, &other, nullptr) && other.empty() && a.good();
    if (alpha && soft.kind != PdfKind::Dict)
        a.turned = !a.turned;

    PngInfo info;
    info.width = s.width;
    info.height = s.height;
    const bool gray = c.count == 1 && c.palette.empty() && !alpha;
    info.pixels = alpha ? PngInfo::Bgra : gray ? PngInfo::Gray : PngInfo::Bgr;
    const size_t stride = png_stride(info), step = alpha ? 4 : gray ? 1 : 3;
    std::vector<uint8_t> rows(stride * (kRows + 1)), line((size_t)s.width * (size_t)s.count), see(alpha ? (size_t)a.width : 0);
    put(png_start(info));
    uint32_t adler = 1;
    for (int y = 0; y < s.height; y += kRows) {
        const int n = std::min(kRows, s.height - y);
        for (int r = 0; r < n; r++) {
            uint8_t* to = rows.data() + stride * (size_t)(r + 1);
            s.row(y + r, line.data(), c.palette.empty());
            if (alpha)
                a.row((int)((int64_t)(y + r) * a.height / s.height), see.data(), true);
            for (int x = 0; x < s.width; x++, to += step) {
                const uint8_t* p = &line[(size_t)x * (size_t)s.count];
                if (gray) {
                    *to = c.ink ? (uint8_t)(255 - *p) : *p;
                    continue;
                }
                if (!c.palette.empty()) {
                    memcpy(to, &c.palette[(size_t)*p * 3], 3);
                } else {
                    const uint32_t rgb = mix(p, c.count, c.ink);
                    to[0] = (uint8_t)rgb, to[1] = (uint8_t)(rgb >> 8), to[2] = (uint8_t)(rgb >> 16);
                }
                if (alpha)
                    to[3] = see[(size_t)((int64_t)x * a.width / s.width)];
            }
        }
        const PngPiece piece = png_piece(info, rows.data() + stride, y ? rows.data() : nullptr, n);
        if (!put(piece.chunk))
            return PictureStatus::Ok; // add_image_data says that it does not fit
        adler = png_join(adler, piece);
        memcpy(rows.data(), rows.data() + stride * (size_t)n, stride);
    }
    put(png_end(adler));
    return PictureStatus::Ok;
}
