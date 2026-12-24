// build: -O2
// Choosing colors is most of the time of a GIF: 40% less than with -Os for 1 KB.
#include "gif_writer.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

static const int kColors = 255; // the last index is for transparent pixels
static const int kSame = 7;     // a change up to this in every channel is noise of the video

// Colors of a frame in cells of 5 bits for each channel.
struct Cell {
    uint32_t count = 0;
    uint32_t sum[3] = {};
};
struct Point {
    float c[3];
    float weight;
};

struct Palette {
    int count = 0;
    uint8_t rgb[256][3] = {}; // blue first
    double error = 0;         // mean square when it was made
    int bits = 8;             // size of its table
    std::vector<int16_t> near_; // index for each color of 6 bits for each channel, or -1

    int nearest(int b, int g, int r) const
    {
        int best = 0, least = 1 << 30;
        for (int i = 0; i < count; i++) {
            const int x = rgb[i][0] - b, y = rgb[i][1] - g, z = rgb[i][2] - r;
            const int d = x * x * 2 + y * y * 4 + z * z * 3;
            if (d < least) {
                least = d;
                best = i;
            }
        }
        return best;
    }
    int find(int b, int g, int r)
    {
        int16_t& at = near_[(size_t)((b >> 2) << 12 | (g >> 2) << 6 | r >> 2)];
        if (at < 0)
            at = (int16_t)nearest((b & 0xFC) + 2, (g & 0xFC) + 2, (r & 0xFC) + 2);
        return at;
    }
};

struct GifWriter::State {
    ByteSink sink;
    int width, height;
    bool ok = true, first = true, palette_is_global = false;
    std::vector<uint8_t> drawn; // the color of the video that each visible pixel comes from
    std::vector<uint8_t> index;
    std::vector<Cell> cells;
    std::vector<int> used;
    Palette palette;
    std::string frame; // the last one, waiting to know how long it lasts
    int64_t shown = 0;

    void put16(std::string& s, int v)
    {
        s += (char)v;
        s += (char)(v >> 8);
    }
    void put_table(std::string& s)
    {
        for (int i = 0; i < 1 << palette.bits; i++)
            for (int c = 2; c >= 0; c--)
                s += (char)palette.rgb[i][c];
    }
    bool flush(int64_t until)
    {
        if (frame.empty())
            return ok;
        const int64_t delay = std::min<int64_t>(65535, std::max<int64_t>(2, until - shown));
        frame[4] = (char)delay;
        frame[5] = (char)(delay >> 8);
        ok = ok && sink((const uint8_t*)frame.data(), frame.size());
        frame.clear();
        return ok;
    }
    double error_with_palette(const std::vector<Point>& p) const;
    void make_palette(std::vector<Point>& p);
    void compress(int left, int top, int w, int h);
};

GifWriter::GifWriter(ByteSink sink, int width, int height) : s_(new State)
{
    s_->sink = std::move(sink);
    s_->width = width;
    s_->height = height;
    s_->drawn.resize((size_t)width * height * 4);
    s_->index.resize((size_t)width * height);
    s_->cells.resize(32768);
}

GifWriter::~GifWriter() = default;

double GifWriter::State::error_with_palette(const std::vector<Point>& points) const
{
    double sum = 0, weight = 0;
    for (const Point& p : points) {
        const int i = palette.nearest((int)(p.c[0] + 0.5f), (int)(p.c[1] + 0.5f), (int)(p.c[2] + 0.5f));
        double d = 0;
        for (int c = 0; c < 3; c++)
            d += (p.c[c] - palette.rgb[i][c]) * (p.c[c] - palette.rgb[i][c]);
        sum += d * p.weight;
        weight += p.weight;
    }
    return weight ? sum / weight : 0;
}

// Splits the group of colors with the most error until there are enough groups, and then moves
// each color to its nearest group twice.
void GifWriter::State::make_palette(std::vector<Point>& points)
{
    struct Group { int from, to, axis; double error; float at; };
    std::vector<Group> groups;
    const auto measure = [&](int from, int to) {
        Group g = {from, to, 0, 0, 0};
        double weight = 0, sum[3] = {}, squares[3] = {};
        for (int i = from; i < to; i++) {
            const Point& p = points[(size_t)i];
            weight += p.weight;
            for (int c = 0; c < 3; c++) {
                sum[c] += (double)p.c[c] * p.weight;
                squares[c] += (double)p.c[c] * p.c[c] * p.weight;
            }
        }
        double most = -1;
        for (int c = 0; c < 3; c++) {
            const double e = squares[c] - sum[c] * sum[c] / weight;
            if (e > most) {
                most = e;
                g.axis = c;
                g.at = (float)(sum[c] / weight);
            }
        }
        // The square root gives small areas some colors of their own.
        g.error = to - from > 1 ? most / std::sqrt(weight) : 0;
        return g;
    };
    groups.push_back(measure(0, (int)points.size()));
    while ((int)groups.size() < kColors) {
        size_t worst = 0;
        for (size_t i = 1; i < groups.size(); i++)
            if (groups[i].error > groups[worst].error)
                worst = i;
        const Group g = groups[worst];
        if (g.error <= 0)
            break;
        const auto middle = std::partition(points.begin() + g.from, points.begin() + g.to, [&](const Point& p) { return p.c[g.axis] <= g.at; });
        int cut = (int)(middle - points.begin());
        if (cut <= g.from || cut >= g.to)
            cut = (g.from + g.to) / 2;
        groups[worst] = measure(g.from, cut);
        groups.push_back(measure(cut, g.to));
    }
    palette.count = (int)groups.size();
    std::vector<int> member(points.size());
    for (size_t k = 0; k < groups.size(); k++)
        for (int i = groups[k].from; i < groups[k].to; i++)
            member[(size_t)i] = (int)k;
    for (int pass = 0; pass < 3; pass++) {
        std::vector<double> sum((size_t)palette.count * 4);
        for (size_t i = 0; i < points.size(); i++) {
            const Point& p = points[i];
            const int k = pass ? palette.nearest((int)(p.c[0] + 0.5f), (int)(p.c[1] + 0.5f), (int)(p.c[2] + 0.5f)) : member[i];
            for (int c = 0; c < 3; c++)
                sum[(size_t)k * 4 + c] += (double)p.c[c] * p.weight;
            sum[(size_t)k * 4 + 3] += p.weight;
        }
        for (int k = 0; k < palette.count; k++)
            if (sum[(size_t)k * 4 + 3] > 0)
                for (int c = 0; c < 3; c++)
                    palette.rgb[k][c] = (uint8_t)(sum[(size_t)k * 4 + c] / sum[(size_t)k * 4 + 3] + 0.5);
    }
    palette.bits = 2;
    while (1 << palette.bits < palette.count + 1)
        palette.bits++;
    palette.error = error_with_palette(points);
    palette.near_.assign(1 << 18, -1);
}

// LZW with a hash table, codes of 9 to 12 bits in blocks of 255 bytes.
void GifWriter::State::compress(int left, int top, int w, int h)
{
    static const int kHash = 8192;
    std::vector<uint32_t> keys(kHash, 0xFFFFFFFF);
    std::vector<uint16_t> codes(kHash);
    const int start_bits = palette.bits, clear = 1 << start_bits;
    int bits = start_bits + 1, next = clear + 2, have = 0;
    uint32_t acc = 0;
    std::string out;
    const auto put = [&](int code) {
        acc |= (uint32_t)code << have;
        have += bits;
        for (; have >= 8; have -= 8, acc >>= 8)
            out += (char)acc;
    };
    put(clear);
    int prefix = -1;
    for (int y = top; y < top + h; y++) {
        const uint8_t* row = &index[(size_t)y * width + left];
        for (int x = 0; x < w; x++) {
            const int c = row[x];
            if (prefix < 0) {
                prefix = c;
                continue;
            }
            const uint32_t key = (uint32_t)prefix << 8 | (uint32_t)c;
            uint32_t slot = (key * 2654435761u) >> 19;
            while (keys[slot] != 0xFFFFFFFF && keys[slot] != key)
                slot = (slot + 1) & (kHash - 1);
            if (keys[slot] == key) {
                prefix = codes[slot];
                continue;
            }
            put(prefix);
            prefix = c;
            if (next == 4096) {
                put(clear);
                std::fill(keys.begin(), keys.end(), 0xFFFFFFFF);
                bits = start_bits + 1;
                next = clear + 2;
                continue;
            }
            if (next == 1 << bits)
                bits++;
            keys[slot] = key;
            codes[slot] = (uint16_t)next++;
        }
    }
    put(prefix);
    if (next == 1 << bits && bits < 12)
        bits++;
    put(clear + 1);
    if (have > 0)
        out += (char)acc;
    frame += (char)start_bits;
    for (size_t at = 0; at < out.size(); at += 255) {
        const size_t n = std::min<size_t>(255, out.size() - at);
        frame += (char)n;
        frame.append(out, at, n);
    }
    frame += '\0';
}

bool GifWriter::add(const uint8_t* pixels, int stride, int64_t time)
{
    State& s = *s_;
    const int w = s.width, h = s.height;
    // What changed, and its colors.
    int x0 = w, y0 = h, x1 = -1, y1 = -1;
    for (int y = 0; y < h; y++) {
        const uint8_t* p = pixels + (ptrdiff_t)y * stride;
        uint8_t *d = &s.drawn[(size_t)y * w * 4], *to = &s.index[(size_t)y * w];
        for (int x = 0; x < w; x++, p += 4, d += 4) {
            if (!s.first && std::abs(p[0] - d[0]) <= kSame && std::abs(p[1] - d[1]) <= kSame && std::abs(p[2] - d[2]) <= kSame) {
                to[x] = 255;
                continue;
            }
            to[x] = 0;
            memcpy(d, p, 4);
            x0 = std::min(x0, x);
            x1 = std::max(x1, x);
            y0 = std::min(y0, y);
            y1 = y;
            const int cell = (p[0] >> 3) << 10 | (p[1] >> 3) << 5 | p[2] >> 3;
            Cell& c = s.cells[(size_t)cell];
            if (!c.count++)
                s.used.push_back(cell);
            for (int k = 0; k < 3; k++)
                c.sum[k] += p[k];
        }
    }
    if (x1 < 0)
        return s.ok; // the last frame just lasts longer

    std::vector<Point> points;
    points.reserve(s.used.size());
    for (const int cell : s.used) {
        Cell& c = s.cells[(size_t)cell];
        Point p;
        for (int k = 0; k < 3; k++)
            p.c[k] = (float)c.sum[k] / (float)c.count;
        p.weight = (float)c.count;
        points.push_back(p);
        c = Cell();
    }
    s.used.clear();
    if (s.first || s.error_with_palette(points) > s.palette.error * 1.4 + 6) {
        s.make_palette(points);
        s.palette_is_global = s.first;
    }
    s.flush(time);
    if (s.first) {
        std::string head = "GIF89a";
        s.put16(head, w);
        s.put16(head, h);
        head += (char)(0xF0 | (s.palette.bits - 1));
        head.append(2, '\0');
        s.put_table(head);
        head.append("\x21\xFF\x0BNETSCAPE2.0\x03\x01\0\0\0", 19);
        s.ok = s.sink((const uint8_t*)head.data(), head.size());
        s.first = false;
    }

    // An ordered pattern hides the steps between colors and, unlike other ways, it does not
    // boil from frame to frame. It is as strong as the palette is poor.
    static const uint8_t bayer[8][8] = {{0, 32, 8, 40, 2, 34, 10, 42}, {48, 16, 56, 24, 50, 18, 58, 26}, {12, 44, 4, 36, 14, 46, 6, 38}, {60, 28, 52, 20, 62, 30, 54, 22},
                                        {3, 35, 11, 43, 1, 33, 9, 41}, {51, 19, 59, 27, 49, 17, 57, 25}, {15, 47, 7, 39, 13, 45, 5, 37}, {63, 31, 55, 23, 61, 29, 53, 21}};
    const double spread = std::min(24.0, 2.2 * std::sqrt(s.palette.error));
    int offset[8][8];
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++)
            offset[y][x] = (int)std::lround((bayer[y][x] / 63.0 - 0.5) * spread);
    const int transparent = (1 << s.palette.bits) - 1;
    const auto clamp = [](int v) { return v < 0 ? 0 : v > 255 ? 255 : v; };
    for (int y = y0; y <= y1; y++) {
        const uint8_t* p = pixels + (ptrdiff_t)y * stride + (ptrdiff_t)x0 * 4;
        uint8_t* to = &s.index[(size_t)y * w];
        for (int x = x0; x <= x1; x++, p += 4) {
            const int o = offset[y & 7][x & 7];
            to[x] = (uint8_t)(to[x] == 255 ? transparent : s.palette.find(clamp(p[0] + o), clamp(p[1] + o), clamp(p[2] + o)));
        }
    }

    std::string& f = s.frame;
    f.assign("\x21\xF9\x04\x05\0\0\0\0\x2C", 9); // stays when the next one comes, with a transparent color
    f[6] = (char)transparent;
    s.put16(f, x0);
    s.put16(f, y0);
    s.put16(f, x1 - x0 + 1);
    s.put16(f, y1 - y0 + 1);
    if (s.palette_is_global) {
        f += '\0';
    } else {
        f += (char)(0x80 | (s.palette.bits - 1));
        s.put_table(f);
    }
    s.compress(x0, y0, x1 - x0 + 1, y1 - y0 + 1);
    s.shown = time;
    return s.ok;
}

bool GifWriter::finish(int64_t end)
{
    s_->flush(end);
    return s_->ok && !s_->first && s_->sink((const uint8_t*)";", 1);
}
