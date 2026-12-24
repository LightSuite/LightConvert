#include <algorithm>
#include <cstring>

#include "deflate.h"
#include "document_io.h"
#include "files.h"
#include "image.h"
#include "pdf_pages.h"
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

TEST_GROUP(pdf_to_images)
{
    Job job;
    job.output_dir = test_folder();
    job.input = job.output_dir + L"\\doc.pdf";
    job.from = Fmt::Pdf;
    job.to = Fmt::Png;
    job.options.dpi = 72;
    const std::string pdf = make(sample(), job);
    HANDLE h = CreateFileW(job.input.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    DWORD n = 0;
    CHECK(h != INVALID_HANDLE_VALUE && WriteFile(h, pdf.data(), (DWORD)pdf.size(), &n, nullptr));
    CloseHandle(h);

    Result r;
    render_pdf(job, job.input, &r);
    CHECK_MSG(r.ok && r.files.size() == 2, narrow(r.error));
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
