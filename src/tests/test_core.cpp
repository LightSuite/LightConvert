#include <cstring>

#include "deflate.h"
#include "jpeg_info.h"
#include "pdf_writer.h"
#include "png_writer.h"
#include "routes.h"
#include "svg_prepare.h"
#include "test_util.h"
#include "text.h"
#include "xml.h"
#include "zip.h"

static std::string noise(size_t n, uint32_t seed, int kinds)
{
    std::string s;
    for (size_t i = 0; i < n; i++) {
        seed = seed * 1664525 + 1013904223;
        s += (char)((seed >> 24) % (uint32_t)kinds);
    }
    return s;
}

TEST_GROUP(deflate_round_trip)
{
    const std::string cases[] = {"", "a", std::string(300000, 'x'), noise(200000, 1, 256), noise(200000, 2, 7), noise(70000, 3, 2)};
    for (const std::string& in : cases)
        for (const int effort : {1, 5, 9}) {
            std::string packed, out;
            Deflater d([&](const uint8_t* p, size_t n) { packed.append((const char*)p, n); return true; }, effort);
            CHECK(d.write(in.data(), in.size()) && d.finish());
            uint64_t used = 0;
            const auto sink = [&](const uint8_t* p, size_t n) { out.append((const char*)p, n); return true; };
            CHECK(inflate(packed.data(), packed.size(), sink, in.size(), &used) == InflateStatus::Ok);
            CHECK(out == in && used == packed.size());
            if (in.size() > 1) {
                CHECK(inflate(packed.data(), packed.size(), sink, in.size() - 1) == InflateStatus::TooBig);
                CHECK(inflate(packed.data(), packed.size() / 2, sink, in.size()) != InflateStatus::Ok);
            }
        }
    CHECK(crc32(0, "123456789", 9) == 0xCBF43926);
    CHECK(adler32(1, "Wikipedia", 9) == 0x11E60398);
}

static std::string make_zip(const std::vector<std::pair<std::string, std::string>>& files)
{
    std::string z;
    ZipWriter w([&](const uint8_t* p, size_t n) { z.append((const char*)p, n); return true; },
                [&](uint64_t at, const void* p, size_t n) { z.replace((size_t)at, n, (const char*)p, n); return true; });
    for (const auto& f : files)
        CHECK(w.add(f.first, f.second, f.second.size() % 2 ? 5 : 0));
    CHECK(w.finish());
    return z;
}

TEST_GROUP(zip_files)
{
    const std::string big = noise(100001, 9, 20);
    const std::string z = make_zip({{"a.txt", "hello"}, {"folder/", ""}, {"folder/\xC3\xB1.bin", big}, {"empty", ""}});
    ZipReader r;
    CHECK(r.open(z.data(), z.size()) == ZipStatus::Ok);
    CHECK(r.entries().size() == 4);
    std::string out;
    CHECK(r.find("A.TXT") && r.extract(*r.find("A.TXT"), &out, 100) == ZipStatus::Ok && out == "hello");
    CHECK(r.find("folder/\xC3\xB1.bin") && r.extract(*r.find("folder/\xC3\xB1.bin"), &out, 1 << 20) == ZipStatus::Ok && out == big);
    CHECK(r.extract(*r.find("folder/\xC3\xB1.bin"), &out, 1000) == ZipStatus::TooBig);
    CHECK(r.find("folder/")->folder && !r.find("nothing"));

    // Damage in any byte must never crash, and must never go unnoticed inside the data.
    const std::string small = make_zip({{"a.txt", "hello hello hello hello"}, {"b", "x"}});
    for (size_t i = 0; i < small.size(); i++)
        for (const int bit : {1, 128}) {
            std::string bad = small;
            bad[i] = (char)(bad[i] ^ bit);
            ZipReader b;
            if (b.open(bad.data(), bad.size()) == ZipStatus::Ok)
                for (const ZipEntry& e : b.entries())
                    if (b.extract(e, &out, 1 << 20) == ZipStatus::Ok)
                        CHECK(out == "hello hello hello hello" || out == "x");
        }
    for (size_t n = 0; n < small.size(); n++) {
        ZipReader b;
        CHECK(b.open(small.data(), n) != ZipStatus::Ok);
    }
}

TEST_GROUP(xml_reader)
{
    const std::string all = "<?xml version='1.0'?><!DOCTYPE a [<!ENTITY z 'zz'>]><w:a r:id=\"1 &amp; 2\" b='&#233;'><!-- <no/> -->t&lt;x&z;<c/><![CDATA[<raw>]]></w:a>";
    XmlReader x(all);
    CHECK(x.next() == XmlReader::Open && x.is("a") && x.name() == "w:a" && x.get("id") == "1 & 2" && x.get("b") == "\xC3\xA9" && x.get("none", "-") == "-");
    CHECK(x.next() == XmlReader::Text && x.text() == "t<x&z;");
    CHECK(x.next() == XmlReader::Open && x.is("c") && x.depth() == 2);
    CHECK(x.next() == XmlReader::Close && x.depth() == 1);
    CHECK(x.next() == XmlReader::Text && x.text() == "<raw>");
    CHECK(x.next() == XmlReader::Close && x.depth() == 0 && x.next() == XmlReader::End);
    const std::string whole = "<a b='1'><c>text</c><!--x--><d e=\"2\"/>&amp;</a>";
    for (size_t n = 0; n <= whole.size(); n++) {
        XmlReader cut(whole.data(), n);
        int steps = 0;
        while (cut.next() != XmlReader::End && steps < 100)
            steps++;
        CHECK(steps < 100);
    }
}

TEST_GROUP(svg_preparation)
{
    const auto outline = [](const std::string& text, const SvgFont& f, double* w) {
        *w = text.size() * f.size;
        return "[" + text + "]";
    };
    const auto run = [&](const std::string& body) { return prepare_svg("<svg width='2in' height='96' viewBox='0 0 10 5'>" + body + "</svg>", outline); };
    SvgPrepared p = run("<style>/* x */ .a, rect.b{fill:red} #z{fill:blue}</style><rect class='a' id='z' style='stroke:lime'/><use href='#z'/>");
    CHECK(p.width == 192 && p.height == 96 && p.notes.empty());
    CHECK_MSG(p.xml.find("<rect id=\"z\" style=\"fill:red;fill:blue;stroke:lime\">") != std::string::npos, p.xml);
    CHECK(p.xml.find("xlink:href=\"#z\"") != std::string::npos);
    p = run("<text x='50' y='5' font-size='2' text-anchor='middle' fill='red'> a <tspan fill='blue'>b</tspan> </text>");
    CHECK_MSG(p.xml.find("translate(47 5)\" d=\"[a ]") != std::string::npos && p.xml.find("translate(51 5)\" d=\"[b]") != std::string::npos, p.xml);
    CHECK(p.xml.find("<text") == std::string::npos);
    p = run("<image href='http://example.com/a.png'/><foreignObject><b>x</b></foreignObject>");
    CHECK(p.xml.find("example") == std::string::npos && p.notes.size() == 1);
    CHECK(prepare_svg("<html/>", outline).xml.empty());
}

TEST_GROUP(detection_and_routes)
{
    const auto detect = [](const char* data, size_t n, const wchar_t* name) { return detect_format((const uint8_t*)data, n, n, name); };
    CHECK(detect("\x89PNG\r\n\x1A\n\0\0\0\rIHDR", 16, L"a.jpg") == Fmt::Png);
    CHECK(detect("%PDF-1.4\n", 9, L"noname") == Fmt::Pdf);
    CHECK(detect("a,b\n1,2\n", 8, L"a.csv") == Fmt::Csv);
    CHECK(detect("a,b\n1,2\n", 8, L"a.docx") != Fmt::Docx);
    CHECK(detect("\0\1\2\3\0\0\0\0", 8, L"a.xyz") == Fmt::None);
    CHECK(format_from_name(L"a.TAR.GZ") == Fmt::Tgz && file_stem(L"C:\\x\\a.tar.gz") == L"a");
    for (int i = 1; i < (int)Fmt::Count; i++) {
        const std::vector<Fmt> to = route_targets((Fmt)i);
        CHECK_MSG(!format_info((Fmt)i).read || !to.empty(), narrow(format_info((Fmt)i).name));
        for (const Fmt t : to)
            CHECK(find_route((Fmt)i, t).engine != Engine::None && format_info(t).write);
    }
    CHECK(common_targets({Fmt::Png, Fmt::Svg}) == std::vector<Fmt>({Fmt::Jpg, Fmt::Pdf, Fmt::Ico, Fmt::Bmp, Fmt::Png}));
}

TEST_GROUP(pdf_values)
{
    CHECK(pdf_number(1.5) == "1.5" && pdf_number(-0.00001) == "0" && pdf_number(100) == "100" && pdf_number(1e300) == "0");
    CHECK(pdf_string("a(b)\\") == "(a\\(b\\)\\\\)" && pdf_string("\xC3\xB1") == "<FEFF00F1>");
}

TEST_GROUP(jpeg_header)
{
    JpegInfo i;
    const uint8_t cut[] = {0xFF, 0xD8, 0xFF, 0xE1, 0xFF, 0xFF, 'E', 'x', 'i', 'f'};
    CHECK(!read_jpeg_info(cut, sizeof cut, &i));
    CHECK(!read_jpeg_info(cut, 0, &i));
}

TEST_GROUP(png_pieces)
{
    // A picture written by pieces gives back its rows.
    PngInfo i;
    i.width = 37;
    i.height = 50;
    const size_t stride = png_stride(i);
    CHECK(stride == 111);
    std::string px;
    for (size_t k = 0; k < stride * 50; k++)
        px += (char)(k * k >> 7 ^ k);
    const uint8_t* rows = (const uint8_t*)px.data();
    for (const int each : {1, 7, 50}) {
        std::string file = png_start(i);
        uint32_t adler = 1;
        for (int y = 0; y < 50; y += each) {
            const PngPiece p = png_piece(i, rows + stride * (size_t)y, y ? rows + stride * (size_t)(y - 1) : nullptr, each < 50 - y ? each : 50 - y);
            file += p.chunk;
            adler = png_join(adler, p);
        }
        file += png_end(adler);
        std::string z;
        size_t at = 8;
        while (at + 12 <= file.size()) {
            const uint8_t* c = (const uint8_t*)file.data() + at;
            const size_t n = (size_t)c[0] << 24 | c[1] << 16 | c[2] << 8 | c[3];
            const uint32_t crc = (uint32_t)c[8 + n] << 24 | c[9 + n] << 16 | c[10 + n] << 8 | c[11 + n];
            CHECK(crc32(0, c + 4, n + 4) == crc);
            if (!memcmp(c + 4, "IDAT", 4))
                z.append((const char*)c + 8, n);
            at += n + 12;
        }
        CHECK(at == file.size());
        std::string raw;
        uint64_t used = 0;
        CHECK(inflate(z.data() + 2, z.size() - 2, [&](const uint8_t* p, size_t n) { raw.append((const char*)p, n); return true; }, 1 << 20, &used) == InflateStatus::Ok);
        CHECK(raw.size() == (stride + 1) * 50 && used + 6 == z.size() && adler32(1, raw.data(), raw.size()) == adler);
        bool same = raw.size() == (stride + 1) * 50;
        std::string back;
        for (size_t y = 0; same && y < 50; y++)
            for (size_t k = 0; k < stride; k++) {
                const auto v = [&](size_t row, bool left) { return (int)(left && k < 3 ? 0 : (uint8_t)back[row * stride + k - (left ? 3 : 0)]); };
                const int f = raw[y * (stride + 1)], a = k < 3 ? 0 : v(y, true), b = y ? v(y - 1, false) : 0, c = y && k >= 3 ? v(y - 1, true) : 0;
                const int pa = abs(b - c), pb = abs(a - c), pc = abs(a + b - 2 * c);
                const int guess = f == 0 ? 0 : f == 1 ? a : f == 2 ? b : f == 3 ? (a + b) / 2 : pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
                back += (char)(raw[y * (stride + 1) + 1 + k] + guess);
            }
        for (size_t k = 0; same && k < back.size(); k++) // red first
            same = back[k] == px[k / 3 * 3 + 2 - k % 3];
        CHECK(same);
    }
}
