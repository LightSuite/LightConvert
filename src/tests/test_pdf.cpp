#include <algorithm>
#include <cmath>
#include <cstring>

#include "deflate.h"
#include "document_io.h"
#include "engines.h"
#include "files.h"
#include "image.h"
#include "jpeg_info.h"
#include "pdf_pages.h"
#include "pdf_process.h"
#include "test_util.h"

TEST_GROUP(pdf_pages)
{
    const auto pages = [](const wchar_t* text, int count) {
        std::vector<int> p;
        std::wstring error;
        std::string out;
        if (!parse_pages(text, count, &p, &error))
            return error.empty() ? std::string("no reason") : std::string("error");
        for (const int i : p)
            out += std::to_string(i + 1) + " ";
        return out;
    };
    CHECK(pages(L"", 3) == "1 2 3 ");
    CHECK(pages(L"1-3,5", 9) == "1 2 3 5 ");
    CHECK(pages(L" 5 , 2 - 3, 3", 9) == "2 3 5 ");
    CHECK(pages(L"8-", 9) == "8 9 ");
    for (const wchar_t* bad : {L"0", L"4", L"2-4", L"3-2", L"x", L"1;2", L"-2", L"1,,2", L"99999999999999999999", L"1-2-3"})
        CHECK_MSG(pages(bad, 3) == "error", narrow(bad));

    // The error shows the page as it was written, also when no number can hold it.
    const auto error = [](const wchar_t* text) {
        std::vector<int> p;
        std::wstring e;
        parse_pages(text, 3, &p, &e);
        return e;
    };
    CHECK(error(L"1, 99999999999999999999") == L"Page 99999999999999999999 does not exist. The PDF has 3 pages");
    CHECK(error(L"2 - 77") == L"Page 77 does not exist. The PDF has 3 pages");
    CHECK(error(L"8-9") == L"Page 8 does not exist. The PDF has 3 pages");

    // Only the kinds of JPEG that PDF readers know say how many bits they have.
    uint8_t jpeg[] = {0xFF, 0xD8, 0xFF, 0xC0, 0, 11, 8, 0, 5, 0, 7, 1, 1, 0x11, 0, 0xFF, 0xD9};
    for (const int kind : {0xC0, 0xC1, 0xC2, 0xC3, 0xC9, 0xCA}) {
        JpegInfo info;
        jpeg[3] = (uint8_t)kind;
        read_jpeg_info(jpeg, sizeof jpeg, &info);
        CHECK_MSG(info.width == 7 && info.bits == (kind <= 0xC2 ? 8 : 0), std::to_string(kind));
    }
}

static Span span(const char* text, int style = 0, const char* link = "")
{
    Span s;
    s.text = text;
    s.style = (uint8_t)style;
    s.link = link;
    return s;
}

static Block block(BlockKind kind, std::vector<Span> spans)
{
    Block b;
    b.kind = kind;
    b.spans = std::move(spans);
    return b;
}

static std::string make(const Doc& doc, const Job& job, std::vector<std::wstring>* notes = nullptr)
{
    std::string out;
    std::vector<std::wstring> none;
    std::wstring error;
    const bool ok = write_doc_pdf(job, doc, [&](const uint8_t* p, size_t n) { out.append((const char*)p, n); return true; }, notes ? notes : &none, &error);
    CHECK_MSG(ok == error.empty(), narrow(error));
    return ok ? out : "";
}

static size_t count(const std::string& s, const char* what)
{
    size_t n = 0;
    for (size_t at = s.find(what); at != std::string::npos; at = s.find(what, at + 1))
        n++;
    return n;
}

// Everything that is compressed inside a PDF, one after the other.
static std::string unpacked(const std::string& pdf)
{
    std::string out;
    for (size_t at = 0; (at = pdf.find("/FlateDecode/Length ", at)) != std::string::npos;) {
        const size_t size = strtoul(pdf.c_str() + at + 20, nullptr, 10);
        at = pdf.find("stream\n", at) + 7;
        if (at + size > pdf.size() || size < 6)
            break;
        CHECK(inflate(pdf.data() + at + 2, size - 6, [&](const uint8_t* p, size_t n) { out.append((const char*)p, n); return true; }, 1 << 26) == InflateStatus::Ok);
        at += size;
        out += '\f';
    }
    return out;
}

static Doc sample()
{
    Doc d;
    d.blocks.push_back(block(BlockKind::Heading, {span("Gda\xC5\x84sk")}));
    d.blocks.push_back(block(BlockKind::Paragraph, {span("\xE6\x9D\xB1\xE4\xBA\xAC "), span("link", kBold, "https://example.com/(a)?q=\xC3\xB1"), span(" bad", 0, "javascript:alert(1)")}));
    d.blocks.push_back(block(BlockKind::PageBreak, {}));
    d.blocks.push_back(block(BlockKind::Code, {span("a\tb\n\nc\n")}));
    return d;
}

TEST_GROUP(pdf_document)
{
    Job job;
    job.input = L"C:\\x\\name.md";
    std::vector<std::wstring> notes;
    const std::string pdf = make(sample(), job, &notes), inside = unpacked(pdf);
    CHECK(pdf.compare(0, 5, "%PDF-") == 0 && count(pdf, "/Type/Page/") == 2 && count(pdf, "/MediaBox[0 0 595.28 841.89]") == 2);
    CHECK(count(pdf, "/FontFile2 ") >= 4 && count(pdf, "+SegoeUI/") + count(pdf, "+Arial/") + count(pdf, "+ArialMT/") > 0);
    CHECK(count(inside, "><0144>") >= 1); // from glyphs to letters
    CHECK(count(inside, "><6771>") == 1 && count(inside, "><4EAC>") == 1);
    CHECK(count(pdf, "/URI(https://example.com/\\(a\\)?q=%C3%B1)") == 1 && count(pdf, "javascript") == 0);
    CHECK(notes.size() == 1 && pdf.size() < 200000);

    job.options.letter = true;
    CHECK(count(make(Doc(), job), "/MediaBox[0 0 612 792]") == 1); // an empty document has a page
}

TEST_GROUP(pdf_tables)
{
    // A row longer than two pages, a cell over several rows, and the header in each page.
    Doc d;
    Block t = block(BlockKind::Table, {});
    t.header = true;
    std::string words;
    for (int i = 0; i < 2000; i++)
        words += "word ";
    const auto cell = [](const std::string& s, int rows = 1) {
        TableCell c;
        c.spans.push_back(span(s.c_str()));
        c.rowspan = (uint16_t)rows;
        return c;
    };
    t.rows.push_back({cell("Q"), cell("two")});
    t.rows.push_back({cell("tall", 60000), cell(words)});
    for (int i = 0; i < 120; i++)
        t.rows.push_back({cell("x")});
    d.blocks.push_back(t);
    const std::string pdf = make(d, Job()), inside = unpacked(pdf);
    const size_t pages = count(pdf, "/Type/Page/");
    CHECK_MSG(pages >= 5 && pages <= 8, std::to_string(pages));

    // The letter Q is only in the header: the code of its glyph is before its meaning.
    const size_t at = inside.find("><0051>");
    CHECK(at != std::string::npos && at > 4);
    if (at != std::string::npos && at > 4)
        CHECK(count(inside, ("[<" + inside.substr(at - 4, 4) + ">]TJ").c_str()) == pages);

    // Nonsense must not hang or fail.
    t.rows[0][0].colspan = 65535;
    t.rows[5][0].colspan = 0;
    t.rows[7].clear();
    d.blocks[0] = t;
    Job narrow_page;
    narrow_page.options.margin_mm = 80;
    CHECK(!make(d, narrow_page).empty());
}

static bool noted(const std::vector<std::wstring>& notes, const wchar_t* start)
{
    return std::any_of(notes.begin(), notes.end(), [&](const std::wstring& n) { return !n.compare(0, wcslen(start), start); });
}

TEST_GROUP(pdf_links)
{
    // An address is in the file once, whatever the number of its links.
    Doc d;
    std::vector<Span> spans;
    for (int i = 0; i < 300; i++)
        spans.push_back(span("word ", i % 2, "https://example.com/same"));
    d.blocks.push_back(block(BlockKind::Paragraph, spans));
    std::string pdf = make(d, Job());
    CHECK(count(pdf, "/URI(https://example.com/same)") == 1 && count(pdf, "/Subtype/Link") > 5);

    const std::string big = "https://example.com/" + std::string(100000, 'a');
    for (Span& s : spans)
        s.link = big;
    d.blocks[0].spans = spans;
    std::vector<std::wstring> notes;
    pdf = make(d, Job(), &notes);
    CHECK_MSG(pdf.size() < 200000 && noted(notes, L"Links with more than 4000"), std::to_string(pdf.size()));

    // With both directions the area goes around all the letters.
    d.blocks[0].spans = {span("\xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D abcdefghijklmnop \xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D", 0, "https://example.com/")};
    pdf = make(d, Job());
    double left = 1e9, right = 0;
    for (size_t at = 0; (at = pdf.find("/Rect[", at)) != std::string::npos; at++) {
        double x0 = 0, y0 = 0, x1 = 0;
        CHECK(sscanf(pdf.c_str() + at, "/Rect[%lf %lf %lf", &x0, &y0, &x1) == 3 && x1 > x0);
        left = std::min(left, x0);
        right = std::max(right, x1);
    }
    CHECK_MSG(right - left > 110 && right - left < 250, std::to_string(right - left));
}

TEST_GROUP(pdf_text)
{
    // A soft hyphen is drawn only where the line ends.
    Doc d;
    std::string text;
    for (int i = 0; i < 40; i++)
        text += "anti\xC2\xAD" "dis\xC2\xAD" "establish\xC2\xADment ";
    d.blocks.push_back(block(BlockKind::Paragraph, {span(text.c_str())}));
    CHECK(count(unpacked(make(d, Job())), "00AD>") >= 1);
    d.blocks[0].spans[0].text = "anti\xC2\xAD" "dis";
    CHECK(count(unpacked(make(d, Job())), "00AD>") == 0);

    // A letter that no font has.
    std::vector<std::wstring> notes;
    d.blocks[0].spans[0].text = "a \xF3\xB1\x88\xB4";
    make(d, Job(), &notes);
    CHECK(notes.size() == 1);

    // Each character of a group from right to left has its own text: shin with two points.
    d.blocks[0].spans[0].text = "\xD7\xA9\xD6\xB8\xD7\x81";
    const std::string inside = unpacked(make(d, Job()));
    CHECK(count(inside, "FEFF05E9>") == 1 && count(inside, "FEFF05B8>") == 1 && count(inside, "FEFF05C1>") == 1);

    // The disk is full, or the user stops.
    std::wstring error;
    CHECK(!write_doc_pdf(Job(), sample(), [](const uint8_t*, size_t) { return false; }, &notes, &error) && !error.empty());
    std::atomic<bool> stop{true};
    Job job;
    job.cancel = &stop;
    error.clear();
    CHECK(!write_doc_pdf(job, sample(), [](const uint8_t*, size_t) { return true; }, &notes, &error) && !error.empty());
}

TEST_GROUP(pdf_images)
{
    static const uint8_t png[] = {
        0x89, 'P', 'N', 'G', 13, 10, 26, 10, 0, 0, 0, 13, 'I', 'H', 'D', 'R', 0, 0, 0, 1, 0, 0, 0, 1, 8, 6, 0, 0, 0, 0x1F, 0x15, 0xC4, 0x89,
        0, 0, 0, 13, 'I', 'D', 'A', 'T', 0x78, 0x9C, 0x63, 0xF8, 0xCF, 0xC0, 0xF0, 0x1F, 0, 5, 0, 1, 0xFF, 0x56, 0xC7, 0x2F, 0x0D,
        0, 0, 0, 0, 'I', 'E', 'N', 'D', 0xAE, 0x42, 0x60, 0x82};
    Doc d;
    d.images.resize(1);
    d.images[0].mime = "image/png";
    d.images[0].data.assign(png, png + sizeof png);
    d.images[0].width = 200;
    d.images[0].height = 300;
    Span picture = span("alt");
    picture.image = 0;

    // A heading is never alone at the end of a page. The letter Q is only in the heading.
    for (int lines = 14; lines < 30; lines++) {
        d.blocks.assign((size_t)lines, block(BlockKind::Paragraph, {span("x")}));
        d.blocks.push_back(block(BlockKind::Heading, {span("Q", 0, "https://example.com/")}));
        d.blocks.back().level = 2;
        d.blocks.push_back(block(BlockKind::Paragraph, {picture}));
        const std::string inside = unpacked(make(d, Job()));
        const size_t meaning = inside.find("><0051>"), image = inside.find(" Do");
        CHECK(meaning != std::string::npos && meaning > 4 && image != std::string::npos);
        if (meaning == std::string::npos || meaning <= 4 || image == std::string::npos)
            break;
        const size_t start = inside.rfind('\f', image) + 1; // of its page; 0 in the first one
        CHECK_MSG(count(inside.substr(start, image - start), ("[<" + inside.substr(meaning - 4, 4) + ">]TJ").c_str()) == 1, std::to_string(lines));
    }

    std::vector<std::wstring> notes;
    d.blocks = {block(BlockKind::Paragraph, {picture})};
    CHECK(count(make(d, Job(), &notes), "/Subtype/Image") >= 1 && notes.empty());
    d.images[0].width = INFINITY; // that size does not count
    d.images[0].height = 1e30f;
    CHECK(count(make(d, Job(), &notes), " Do") == 1 && notes.empty()); // a page this short is not compressed
    d.images[0].data.resize(sizeof png - 12);
    make(d, Job(), &notes);
    CHECK(noted(notes, L"An image is incomplete"));

    // So many parts and rows that nobody could read them.
    Block t = block(BlockKind::Table, {});
    t.rows.resize(60000);
    t.rows[0].resize(20000);
    for (TableCell& c : t.rows[0])
        c.spans = {span("wide")};
    d.blocks = {t};
    std::wstring error;
    CHECK(!write_doc_pdf(Job(), d, [](const uint8_t*, size_t) { return true; }, &notes, &error) && error.find(L"too many columns") != std::wstring::npos);
}

static void write_file(const std::wstring& path, const std::string& data)
{
    const HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    DWORD n = 0;
    CHECK(h != INVALID_HANDLE_VALUE && WriteFile(h, data.data(), (DWORD)data.size(), &n, nullptr));
    CloseHandle(h);
}

// Drawings inside drawings, ten times in each one: 2 KB that need hours.
static std::string endless()
{
    std::string pdf = "%PDF-1.4\n", table = "xref\n0 14\n0000000000 65535 f \n";
    const auto object = [&](int n, const std::string& body) {
        char line[24];
        snprintf(line, sizeof line, "%010u 00000 n \n", (unsigned)pdf.size());
        table += line;
        pdf += std::to_string(n) + " 0 obj\n" + body + "\nendobj\n";
    };
    const auto stream = [](const std::string& head, const std::string& data) {
        return "<<" + head + "/Length " + std::to_string(data.size()) + ">>stream\n" + data + "\nendstream";
    };
    std::string ten;
    for (int i = 0; i < 10; i++)
        ten += "/F Do ";
    object(1, "<</Type/Catalog/Pages 2 0 R>>");
    object(2, "<</Type/Pages/Kids[3 0 R]/Count 1>>");
    object(3, "<</Type/Page/Parent 2 0 R/MediaBox[0 0 595 842]/Contents 4 0 R/Resources<</XObject<</F 5 0 R>>>>>>");
    object(4, stream("", ten));
    for (int i = 5; i < 13; i++)
        object(i, stream("/Type/XObject/Subtype/Form/BBox[0 0 595 842]/Resources<</XObject<</F " + std::to_string(i + 1) + " 0 R>>>>", ten));
    object(13, stream("/Type/XObject/Subtype/Form/BBox[0 0 595 842]", "0 0 m 500 700 l S 0 0 300 300 re f"));
    const size_t at = pdf.size();
    return pdf + table + "trailer<</Size 14/Root 1 0 R>>\nstartxref\n" + std::to_string(at) + "\n%%EOF\n";
}

TEST_GROUP(pdf_stop)
{
    Job job;
    job.output_dir = test_folder();
    job.input = job.output_dir + L"\\endless.pdf";
    job.from = Fmt::Pdf;
    job.to = Fmt::Png;
    write_file(job.input, endless());
    std::atomic<bool> stop{false};
    job.cancel = &stop;
    const HANDLE timer = CreateThread(nullptr, 0, [](void* s) -> DWORD {
        Sleep(400);
        ((std::atomic<bool>*)s)->store(true);
        return 0;
    }, &stop, 0, nullptr);
    const ULONGLONG start = GetTickCount64();
    Result r;
    render_pdf(job, job.input, &r);
    const ULONGLONG time = GetTickCount64() - start;
    WaitForSingleObject(timer, INFINITE);
    CloseHandle(timer);
    CHECK_MSG(!r.ok && r.cancelled && time >= 390 && time < 2400, std::to_string(time) + " " + narrow(r.error));
    WIN32_FIND_DATAW f;
    HANDLE find = FindFirstFileW((job.output_dir + L"\\*~lc*").c_str(), &f);
    CHECK(find == INVALID_HANDLE_VALUE);
    if (find != INVALID_HANDLE_VALUE)
        FindClose(find);

    job.cancel = nullptr;
    write_file(job.input, "%PDF-1.4\nnothing else");
    r = Result();
    render_pdf(job, job.input, &r);
    CHECK(!r.ok && !r.cancelled && !r.error.empty() && r.files.empty());
}

// The process that draws has no rights: this is what makes a hostile PDF less dangerous.
TEST_GROUP(pdf_child_box)
{
    PdfProcess child;
    std::wstring error;
    CHECK_MSG(child.start(&error), narrow(error));
    HANDLE token = nullptr;
    DWORD boxed = 0, integrity[16] = {}, n = 0;
    CHECK(OpenProcessToken(child.process(), TOKEN_QUERY, &token));
    CHECK(GetTokenInformation(token, TokenIsAppContainer, &boxed, sizeof boxed, &n) && boxed);
    TOKEN_GROUPS none{};
    CHECK(GetTokenInformation(token, TokenCapabilities, &none, sizeof none, &n) && !none.GroupCount);
    CHECK(GetTokenInformation(token, TokenIntegrityLevel, integrity, sizeof integrity, &n) && *GetSidSubAuthority(((TOKEN_MANDATORY_LABEL*)integrity)->Label.Sid, 0) == SECURITY_MANDATORY_LOW_RID);
    CloseHandle(token);
}

// A file of 1 KB can say that it has any number of pages.
TEST_GROUP(pdf_many_pages)
{
    std::string pdf = "%PDF-1.4\n", table = "xref\n0 8\n0000000000 65535 f \n";
    for (int i = 1; i < 8; i++) {
        char row[32];
        snprintf(row, sizeof row, "%010d 00000 n \n", (int)pdf.size());
        table += row;
        std::string kids;
        for (int k = 0; k < 10; k++)
            kids += std::to_string(i + 1) + " 0 R ";
        pdf += std::to_string(i) + " 0 obj" + (i == 1 ? "<</Type/Catalog/Pages 2 0 R>>" : i == 7 ? "<</Type/Page/MediaBox[0 0 9 9]>>" : "<</Type/Pages/Kids[" + kids + "]/Count " + std::to_string((int)std::pow(10, 7 - i)) + ">>") + "endobj\n";
    }
    const size_t at = pdf.size();
    Job job;
    job.output_dir = test_folder();
    job.input = job.output_dir + L"\\many.pdf";
    job.from = Fmt::Pdf;
    job.to = Fmt::Png;
    write_file(job.input, pdf + table + "trailer<</Size 8/Root 1 0 R>>\nstartxref\n" + std::to_string(at) + "\n%%EOF\n");
    Result r;
    render_pdf(job, job.input, &r);
    CHECK_MSG(!r.ok && r.error.find(L"100000 pages") != std::wstring::npos, narrow(r.error));
    job.options.pages = L"99998-100000";
    r = Result();
    render_pdf(job, job.input, &r);
    CHECK_MSG(r.ok && r.files.size() == 3, narrow(r.error));
}

TEST_GROUP(pdf_to_images)
{
    Job job;
    job.output_dir = test_folder();
    job.input = job.output_dir + L"\\doc.pdf";
    job.from = Fmt::Pdf;
    job.to = Fmt::Png;
    job.options.dpi = 72;
    write_file(job.input, make(sample(), job));

    double done = 0;
    bool forward = true;
    job.progress = [&](double d) {
        forward = forward && d >= done && d <= 1;
        done = d;
    };
    Result r;
    render_pdf(job, job.input, &r);
    CHECK_MSG(r.ok && r.files.size() == 2, narrow(r.error));
    CHECK(forward && done == 1);
    if (r.files.size() == 2) {
        CHECK(r.files[1] == job.output_dir + L"\\doc\\doc - page 2.png");
        ImageFile image;
        Picture p;
        Bitmap b;
        CHECK(image.open(r.files[0], Fmt::Png, &r.error) && image.load(0, 0, false, &p, &r.error) && read_bitmap(p.pixels.get(), &b) && b.width == 595 && b.height == 842);
        size_t dark = 0;
        for (size_t i = 0; b.pixels && i < b.pixels.size; i += 4)
            dark += b.pixels.data[i + 1] < 100;
        CHECK_MSG(dark > 300 && dark < 5000 && b.pixels.data[0] == 255, std::to_string(dark)); // letters on white
    }

    job.options.pages = L"2";
    job.options.max_side = 300;
    job.to = Fmt::Jpg;
    r = Result();
    render_pdf(job, job.input, &r);
    CHECK(r.ok && r.files.size() == 1 && r.files[0] == job.output_dir + L"\\doc.jpg");
    job.options.pages = L"3";
    r = Result();
    render_pdf(job, job.input, &r);
    CHECK(!r.ok && r.error == L"Page 3 does not exist. The PDF has 2 pages");
    std::atomic<bool> stop{true};
    job.cancel = &stop;
    r = Result();
    render_pdf(job, job.input, &r);
    CHECK(!r.ok && r.cancelled);
}

// What the header of a WebP file says.
struct WebpInfo {
    bool lossless = false;
    int w = 0, h = 0;
};
static WebpInfo webp_info(const std::wstring& path)
{
    WebpInfo i;
    Buffer b;
    if (!read_start(path, &b, 64) || b.size < 30 || memcmp(b.data.get(), "RIFF", 4) || memcmp(b.data.get() + 8, "WEBPVP8", 7))
        return i;
    const uint8_t* d = b.data.get();
    i.lossless = d[15] == 'L';
    const uint32_t bits = i.lossless ? d[21] | d[22] << 8 | d[23] << 16 | (uint32_t)d[24] << 24 : 0;
    i.w = i.lossless ? (int)(bits & 0x3FFF) + 1 : (d[26] | d[27] << 8) & 0x3FFF;
    i.h = i.lossless ? (int)(bits >> 14 & 0x3FFF) + 1 : (d[28] | d[29] << 8) & 0x3FFF;
    return i;
}

// A page with one content, and a gradient with the name S.
static std::string page_of(const std::string& box, const std::string& content)
{
    std::string pdf = "%PDF-1.4\n", table = "xref\n0 5\n0000000000 65535 f \n";
    const std::string objects[] = {
        "<</Type/Catalog/Pages 2 0 R>>",
        "<</Type/Pages/Kids[3 0 R]/Count 1>>",
        "<</Type/Page/Parent 2 0 R/MediaBox[" + box + "]/Contents 4 0 R/Resources<</Shading<</S<</ShadingType 2/ColorSpace/DeviceRGB/Coords[0 0 300 300]/Extend[true true]/Function<</FunctionType 2/Domain[0 1]/C0[1 0 0]/C1[0 1 1]/N 1>>>>>>>>>>",
        "<</Length " + std::to_string(content.size()) + ">>stream\n" + content + "\nendstream"};
    for (int i = 0; i < 4; i++) {
        char row[32];
        snprintf(row, sizeof row, "%010d 00000 n \n", (int)pdf.size());
        table += row;
        pdf += std::to_string(i + 1) + " 0 obj" + objects[i] + "endobj\n";
    }
    const size_t at = pdf.size();
    return pdf + table + "trailer<</Size 5/Root 1 0 R>>\nstartxref\n" + std::to_string(at) + "\n%%EOF\n";
}

TEST_GROUP(pdf_to_webp)
{
    Job job;
    job.output_dir = test_folder();
    job.input = job.output_dir + L"\\doc.pdf";
    job.from = Fmt::Pdf;
    job.to = Fmt::Webp;
    job.options.dpi = 72;
    write_file(job.input, make(sample(), job));
    const auto run = [&] {
        Result r = convert(job);
        CHECK_MSG(r.ok && !r.files.empty(), narrow(r.error));
        r.files.resize(std::max<size_t>(r.files.size(), 1));
        return r;
    };

    // Text loses nothing with any quality: the same pixels as in PNG.
    Result r = run();
    CHECK(r.files.size() == 2 && r.files[0] == job.output_dir + L"\\doc\\doc - page 1.webp");
    const WebpInfo text = webp_info(r.files[0]);
    CHECK_MSG(text.lossless && text.w == 595 && text.h == 842, std::to_string(text.w) + " " + std::to_string(text.h));
    job.to = Fmt::Png;
    const Result png = run();
    for (size_t i = 0; i < std::min(r.files.size(), png.files.size()); i++) {
        ImageFile a, b;
        Picture p, q;
        Bitmap x, y;
        std::wstring error;
        CHECK(b.open(png.files[i], Fmt::Png, &error) && b.load(0, 0, false, &q, &error) && read_bitmap(q.pixels.get(), &y));
        if (!a.open(r.files[i], Fmt::Webp, &error)) // this Windows does not have the extension
            continue;
        CHECK(a.load(0, 0, false, &p, &error) && read_bitmap(p.pixels.get(), &x) && x.pixels.size == y.pixels.size && !memcmp(x.pixels.data.get(), y.pixels.data.get(), x.pixels.size));
    }

    // A page of many colors is a photo: it loses, except with quality 100.
    job.to = Fmt::Webp;
    write_file(job.input, page_of("0 0 300 300", "/S sh"));
    for (const int quality : {90, 100}) {
        job.options.quality = quality;
        const WebpInfo i = webp_info(run().files[0]);
        CHECK(i.lossless == (quality == 100) && i.w == 300 && i.h == 300);
    }

    // As big as the format can have, and it says so.
    write_file(job.input, page_of("0 0 14400 36", "0 0 7000 20 re f"));
    job.options.dpi = 600;
    for (const int quality : {90, 100}) {
        job.options.quality = quality;
        r = run();
        const WebpInfo i = webp_info(r.files[0]);
        CHECK_MSG(i.w == 16383 && i.h == 41 && r.notes.size() == 1 && r.notes[0].find(L"81 dpi") != std::wstring::npos, std::to_string(i.w) + " " + std::to_string(i.h) + " " + narrow(r.notes.empty() ? L"" : r.notes[0]));
    }

    // Without loss it needs more memory, so a page has fewer pixels.
    write_file(job.input, page_of("0 0 1440 1440", "0 0 700 700 re f"));
    r = run();
    const WebpInfo big = webp_info(r.files[0]);
    CHECK_MSG(big.w == big.h && big.w > 7000 && big.w < 7100 && r.notes.size() == 1, std::to_string(big.w));
}

// Every document goes through its pages.
TEST_GROUP(document_to_webp)
{
    Job job;
    job.output_dir = test_folder();
    job.to = Fmt::Webp;
    job.options.dpi = 72;
    const std::pair<Fmt, const wchar_t*> kinds[] = {{Fmt::Md, L"a.md"}, {Fmt::Html, L"b.html"}, {Fmt::Txt, L"c.txt"}};
    for (const auto& k : kinds) {
        job.input = job.output_dir + L"\\" + k.second;
        job.from = k.first;
        write_file(job.input, k.first == Fmt::Html ? "<h1>Title</h1><p>Some text</p>" : "# Title\n\nSome text\n");
        const Result r = convert(job);
        CHECK_MSG(r.ok && r.files.size() == 1, narrow(r.error));
        if (r.ok && r.files.size() == 1) {
            const WebpInfo i = webp_info(r.files[0]);
            CHECK(i.lossless && i.w == 595 && i.h == 842);
        }
    }
}
