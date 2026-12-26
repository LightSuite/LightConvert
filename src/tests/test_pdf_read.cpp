// PDF to documents and tables.
#include <cstring>

#include "deflate.h"
#include "document_io.h"
#include "engines.h"
#include "files.h"
#include "markdown.h"
#include "pdf_read.h"
#include "pdf_text.h"
#include "test_util.h"

namespace {
// Writes a small PDF. The objects are numbered in the order they come, from 1: the catalog is 1 and
// the list of pages is 2.
struct Maker {
    std::vector<std::string> objects = {"<</Type/Catalog/Pages 2 0 R>>", ""};
    std::string pages;
    int count = 0;

    int add(const std::string& body)
    {
        objects.push_back(body);
        return (int)objects.size();
    }
    int stream(const std::string& head, const std::string& data)
    {
        return add("<<" + head + "/Length " + std::to_string(data.size()) + ">>stream\n" + data + "\nendstream");
    }
    // The fonts: /F Helvetica, /B bold and /C Courier.
    void page(const std::string& content, const std::string& more = "", const std::string& resources = "")
    {
        const int c = stream("", content);
        const int n = add("<</Type/Page/Parent 2 0 R/MediaBox[0 0 600 800]/Contents " + std::to_string(c) + " 0 R/Resources<</Font<</F<</Type/Font/Subtype/Type1/BaseFont/Helvetica>>/B<</Type/Font/Subtype/Type1/BaseFont/Helvetica-Bold>>/C<</Type/Font/Subtype/Type1/BaseFont/Courier>>>>" + resources + ">>" + more + ">>");
        pages += std::to_string(n) + " 0 R ";
        count++;
    }
    std::string file(bool table = true)
    {
        objects[1] = "<</Type/Pages/Kids[" + pages + "]/Count " + std::to_string(count) + ">>";
        std::string pdf = "%PDF-1.4\n", places = "xref\n0 " + std::to_string(objects.size() + 1) + "\n0000000000 65535 f \n";
        for (size_t i = 0; i < objects.size(); i++) {
            char line[24];
            snprintf(line, sizeof line, "%010u 00000 n \n", (unsigned)pdf.size());
            places += line;
            pdf += std::to_string(i + 1) + " 0 obj\n" + objects[i] + "\nendobj\n";
        }
        const size_t at = pdf.size();
        return pdf + (table ? places : "") + "trailer<</Size " + std::to_string(objects.size() + 1) + "/Root 1 0 R>>\nstartxref\n" + std::to_string(table ? at : 7) + "\n%%EOF\n";
    }
};
}

static std::string put(int x, int y, const std::string& text, const char* font = "F", int size = 11)
{
    char start[80];
    snprintf(start, sizeof start, "BT /%s %d Tf 1 0 0 1 %d %d Tm (", font, size, x, y);
    return start + text + ") Tj ET\n";
}

static std::string one(const std::string& content, const std::string& more = "")
{
    Maker m;
    m.page(content, more);
    return m.file();
}

struct Got {
    Doc doc;
    std::string text; // as Markdown
    std::wstring error;
};

static Got get(const std::string& pdf, PdfRead what = {})
{
    Got g;
    DocInput in(g.doc);
    // A copy of the exact size, so a tool that looks for errors of memory can see one.
    const std::unique_ptr<char[]> data(new char[pdf.size() + 1]);
    memcpy(data.get(), pdf.data(), pdf.size());
    const bool ok = read_pdf(data.get(), pdf.size(), what, windows_pdf_help(), in, &g.error);
    CHECK_MSG(ok == g.error.empty() || in.too_big, narrow(g.error));
    if (ok)
        g.text = write_markdown(g.doc);
    return g;
}

static bool noted(const Got& g, const wchar_t* what)
{
    for (const std::wstring& n : g.doc.notes)
        if (n.find(what) != std::wstring::npos)
            return true;
    return false;
}

static bool is(const Got& g, const std::string& text)
{
    CHECK_MSG(g.text == text, "\n--- it is\n" + g.text + "\n--- it should be\n" + text + "\n---" + narrow(g.error));
    return g.text == text;
}

TEST_GROUP(pdf_paragraphs)
{
    // The lines of a paragraph are together, and a short line or a bigger space ends it.
    std::string page = put(50, 750, "Report of the year", "B", 20);
    page += put(50, 700, "The first paragraph has a line that goes from one side to the other of the page, and it");
    page += put(50, 686, "ends here.");
    page += put(50, 660, "The second one has a word that is cut at the end of its first line because it is very exten-");
    page += put(50, 646, "sive, and it is of two lines too.");
    page += put(50, 610, "\\267 One point") + put(50, 596, "\\267 Other point") + put(70, 582, "\\267 A point inside");
    page += put(50, 550, "1. First") + put(50, 536, "2. Second");
    page += put(50, 500, "if \\(a\\) {", "C") + put(50, 486, "    b\\(\\);", "C") + put(50, 472, "}", "C");
    is(get(one(page)),
       "# Report of the year\n\nThe first paragraph has a line that goes from one side to the other of the page, and it ends here.\n\n"
       "The second one has a word that is cut at the end of its first line because it is very extensive, and it is of two lines too.\n\n"
       "- One point\n- Other point\n  - A point inside\n\n1. First\n2. Second\n\n```\nif (a) {\n    b();\n}\n```\n");

    // Words that only have space between them, in one string or in many.
    is(get(one("BT /F 11 Tf 50 700 Td [(Two)-300(words, and the l)20(etters t)-20(ogether)] TJ ET")), "Two words, and the letters together\n");
    is(get(one("BT /F 11 Tf 50 700 Td (One) Tj 30 0 Td (two) Tj ET")), "One two\n");

    // A page that is turned, and one that another matrix makes smaller.
    is(get(one("0 1 -1 0 600 0 cm\n" + put(50, 300, "Turned to a side"), "/Rotate 90")), "Turned to a side\n");
    is(get(one("0.5 0 0 0.5 0 0 cm\n" + put(100, 1400, "Half", "F", 22) + put(150, 1400, "size", "F", 22))), "Half size\n");

    // Text that nobody sees is not in the result, but the one of a scanned page is.
    is(get(one(put(50, 700, "Seen") + put(900, 700, "Out of the page"))), "Seen\n");
    is(get(one("BT 3 Tr /F 11 Tf 50 700 Td (From a scanner) Tj ET")), "From a scanner\n");
}

TEST_GROUP(pdf_columns)
{
    static const char* const left[] = {"The first column has a long text that", "goes down to the end of the page and", "after that it goes on in the other", "column, and it is easy to see when they", "are mixed because nothing has sense."};
    static const char* const right[] = {"The second column starts here, with its", "own words, that must come after all of", "the ones of the first column and never", "in the middle of its lines, as when the", "page is read from side to side."};
    std::string page = put(50, 760, "Two columns", "B", 18);
    for (int i = 0; i < 5; i++)
        page += put(50, 700 - 14 * i, left[i]) + put(320, 700 - 14 * i, right[i]);
    is(get(one(page)),
       "# Two columns\n\nThe first column has a long text that goes down to the end of the page and after that it goes on in the other column, and it is easy to see when they are mixed because nothing has sense.\n\n"
       "The second column starts here, with its own words, that must come after all of the ones of the first column and never in the middle of its lines, as when the page is read from side to side.\n");
}

static const char kCities[] = "| City | Country | People |\n| --- | --- | ---: |\n| Santiago | Chile | 6200 |\n| Lima | Peru | 10900 |\n| Quito | Ecuador | 1700 |\n";

static std::string cities(bool lines)
{
    static const char* const rows[][3] = {{"City", "Country", "People"}, {"Santiago", "Chile", "6200"}, {"Lima", "Peru", "10900"}, {"Quito", "Ecuador", "1700"}};
    std::string page;
    for (int r = 0; r < 4; r++) {
        const int y = 700 - 20 * r;
        for (int c = 0; c < 2; c++)
            page += put(55 + 100 * c, y, rows[r][c], r ? "F" : "B");
        page += put(r ? 345 - 6 * (int)strlen(rows[r][2]) : 305, y, rows[r][2], r ? "F" : "B");
    }
    for (int i = 0; lines && i < 5; i++)
        page += "50 " + std::to_string(714 - 20 * i) + " m 350 " + std::to_string(714 - 20 * i) + " l S\n";
    for (const int x : {50, 150, 250, 350})
        if (lines)
            page += std::to_string(x) + " 714 m " + std::to_string(x) + " 634 l S\n";
    return page;
}

TEST_GROUP(pdf_tables_read)
{
    const std::string text = put(50, 760, "Some text that is before the table and is not a part of it.");
    is(get(one(text + cities(true))), "Some text that is before the table and is not a part of it.\n\n" + std::string(kCities));
    is(get(one(text + cities(false))), "Some text that is before the table and is not a part of it.\n\n" + std::string(kCities));

    // Only the tables, when the result is a sheet.
    PdfRead sheet;
    sheet.tables = true;
    const Got g = get(one(text + cities(false)), sheet);
    CHECK(g.doc.blocks.size() == 1 && g.doc.blocks[0].kind == BlockKind::Table && g.doc.blocks[0].rows.size() == 4 && g.doc.blocks[0].header);

    // Cells that are together, and one with two lines.
    std::string page;
    for (const int y : {700, 680, 660, 620})
        page += "50 " + std::to_string(y) + " m 350 " + std::to_string(y) + " l S\n";
    page += "50 700 m 50 620 l S 350 700 m 350 620 l S 200 680 m 200 620 l S\n";
    page += put(55, 686, "Over the two") + put(55, 666, "a") + put(205, 666, "b") + put(55, 646, "two") + put(55, 632, "lines") + put(205, 646, "c");
    const Got j = get(one(page));
    CHECK(j.doc.blocks.size() == 1 && j.doc.blocks[0].rows.size() == 3 && j.doc.blocks[0].rows[0].size() == 1 && j.doc.blocks[0].rows[0][0].colspan == 2);
    CHECK(j.doc.blocks.size() == 1 && j.doc.blocks[0].rows.size() == 3 && j.doc.blocks[0].rows[2].size() == 2 && j.doc.blocks[0].rows[2][0].spans[0].text == "two\nlines");

    // A table that goes on in the next page has its names of the columns only once, and what
    // repeats in all the pages is not a part of it.
    Maker m;
    std::string all;
    for (int p = 0; p < 3; p++) {
        std::string content = put(50, 770, "Bank of nobody") + put(520, 30, "Page " + std::to_string(p + 1)) + put(55, 720, "Date", "B") + put(155, 720, "Detail", "B") + put(355, 720, "Amount", "B");
        for (int r = 0; r < 30; r++) {
            const std::string n = std::to_string(p * 30 + r + 1);
            content += put(55, 700 - 20 * r, "Day " + n) + put(155, 700 - 20 * r, "Something " + n) + put(355, 700 - 20 * r, std::to_string(1000 + p * 30 + r));
            all += "Something " + n + "|";
        }
        m.page(content);
    }
    const Got long_one = get(m.file(), sheet);
    std::string seen;
    if (long_one.doc.blocks.size() == 1)
        for (size_t r = 1; r < long_one.doc.blocks[0].rows.size(); r++)
            if (long_one.doc.blocks[0].rows[r].size() == 3 && !long_one.doc.blocks[0].rows[r][1].spans.empty())
                seen += long_one.doc.blocks[0].rows[r][1].spans[0].text + "|";
    CHECK_MSG(long_one.doc.blocks.size() == 1 && seen == all, std::to_string(long_one.doc.blocks.size()) + " " + seen);
}

static std::string across(int y, int x0 = 40, int x1 = 560)
{
    return std::to_string(x0) + " " + std::to_string(y) + " m " + std::to_string(x1) + " " + std::to_string(y) + " l S\n";
}

// Cards with a number, a title and two texts, with lines only between them.
static std::string cards(int first, int count, bool names = true)
{
    std::string page = names ? put(80, 712, "WHAT IT IS", "B", 8) + put(330, 712, "HOW TO USE IT", "B", 8) + across(700) : "";
    for (int i = 0; i < count; i++) {
        const int y = 680 - 100 * i;
        const std::string n = std::to_string(first + i);
        page += put(40, y, n) + put(80, y, "Title of the card " + n, "B", 14);
        page += put(80, y - 22, "The first line of the text goes to the") + put(80, y - 36, "end, and the card " + n + " ends here.");
        page += put(330, y - 22, "Another text that is at the right and") + put(330, y - 36, "that needs three lines to say what") + put(330, y - 50, "it has to say of " + n + ".");
        page += across(y - 80);
    }
    return page;
}

static std::string cell(const Got& g, size_t block, size_t row, size_t column)
{
    if (block >= g.doc.blocks.size() || row >= g.doc.blocks[block].rows.size() || column >= g.doc.blocks[block].rows[row].size())
        return "nothing";
    std::string out;
    for (const Span& p : g.doc.blocks[block].rows[row][column].spans)
        out += p.text;
    return out;
}

TEST_GROUP(pdf_rows)
{
    PdfRead sheet;
    sheet.tables = true;

    // Each card is a row, and its paragraphs are whole.
    const std::string right = "Another text that is at the right and that needs three lines to say what it has to say of ", left = "The first line of the text goes to the end, and the card ";
    const Got g = get(one(cards(1, 5)));
    CHECK_MSG(g.text.find("| 2 | **Title of the card 2**<br>" + left + "2 ends here. | " + right + "2. |\n") != std::string::npos, g.text);

    // In a sheet the title has its own column, and what goes on after other pages is the same table.
    Maker m;
    m.page(cards(1, 5));
    m.page(cards(6, 3));
    m.page(put(50, 700, "A page that is between two chapters, only with text."));
    m.page(cards(9, 4));
    const Got all = get(m.file(), sheet);
    CHECK_MSG(all.doc.blocks.size() == 1 && all.doc.blocks[0].header && all.doc.blocks[0].rows.size() == 13, std::to_string(all.doc.blocks.size()));
    for (size_t i = 1; i <= 12; i++) {
        const std::string n = std::to_string(i);
        CHECK_MSG(cell(all, 0, i, 0) == n && cell(all, 0, i, 1) == "Title of the card " + n && cell(all, 0, i, 2) == left + n + " ends here." && cell(all, 0, i, 3) == right + n + ".", n + ": " + cell(all, 0, i, 1) + " / " + cell(all, 0, i, 2) + " / " + cell(all, 0, i, 3));
    }

    // Numbers that start again are of another table.
    Maker again;
    again.page(cards(1, 4));
    again.page(put(50, 700, "Another chapter."));
    again.page(cards(1, 4));
    CHECK(get(again.file(), sheet).doc.blocks.size() == 2);

    // A row that is cut by the end of the page: there is no line under it, nor over what is left.
    Maker cut;
    std::string top = put(40, 712, "No", "B") + put(80, 712, "What", "B") + put(330, 712, "How", "B") + across(700);
    for (int i = 1; i < 6; i++)
        top += put(40, 720 - 40 * i, std::to_string(i)) + put(80, 720 - 40 * i, "Something that is here.") + put(330, 720 - 40 * i, "Something else.") + across(700 - 40 * i);
    cut.page(top + put(40, 480, "6") + put(80, 480, "This row has a text that is cut by the") + put(330, 480, "This one is also cut when the page"));
    cut.page(put(80, 752, "end of the page, and it ends here.") + put(330, 752, "comes to its end.") + across(740) + put(40, 720, "7") + put(80, 720, "The next one is whole.") + put(330, 720, "Also this one.") + across(700) + put(40, 680, "8") + put(80, 680, "And the last.") + put(330, 680, "The end.") + across(660));
    const Got c = get(cut.file(), sheet);
    CHECK_MSG(c.doc.blocks.size() == 1 && c.doc.blocks[0].rows.size() == 9 && cell(c, 0, 6, 0) == "6" && cell(c, 0, 6, 1) == "This row has a text that is cut by the end of the page, and it ends here." && cell(c, 0, 6, 2) == "This one is also cut when the page comes to its end." && cell(c, 0, 7, 0) == "7", c.text);

    // Several rows between two lines stay as they are.
    std::string page = across(714) + put(55, 700, "City", "B") + put(155, 700, "Country", "B") + put(305, 700, "People", "B") + across(692);
    for (int i = 0; i < 8; i++)
        page += put(55, 676 - 16 * i, "City " + std::to_string(i)) + put(155, 676 - 16 * i, "Country " + std::to_string(i)) + put(305, 676 - 16 * i, std::to_string(100 + i));
    const Got few = get(one(page + across(550)), sheet);
    CHECK_MSG(few.doc.blocks.size() == 1 && few.doc.blocks[0].rows.size() == 9 && cell(few, 0, 8, 1) == "Country 7", few.text);

    // Without lines, the space between the rows is at the same height in all the columns.
    static const char* const texts[][3] = {{"Construct the floor and the walls as", "separate pieces of the same size.", ""}, {"Open the view of the scene and look at", "the colors of the surfaces, that say", "what is missing."}, {"Move the light and look under the table.", "", ""}, {"Turn the camera to know which errors", "are only of what is on the screen.", ""}};
    page.clear();
    for (int r = 0; r < 4; r++)
        for (int k = 0; k < 3; k++) {
            const int y = 700 - 80 * r - 14 * k;
            if (*texts[r][k])
                page += put(50, y, texts[r][k]);
            if (*texts[(r + 1) % 4][k])
                page += put(320, y, texts[(r + 1) % 4][k]);
        }
    const Got loose = get(one(page), sheet);
    CHECK_MSG(loose.doc.blocks.size() == 1 && loose.doc.blocks[0].rows.size() == 4 && cell(loose, 0, 0, 1) == "Open the view of the scene and look at the colors of the surfaces, that say what is missing." && cell(loose, 0, 2, 0) == texts[2][0], loose.text);

    // Text of one column with lines between its parts is only text.
    page.clear();
    for (int i = 0; i < 5; i++)
        page += across(720 - 90 * i) + put(50, 700 - 90 * i, "A part of the text that goes from one side of the page to the other one, as any") + put(50, 686 - 90 * i, "other text, and that has a line over it.");
    CHECK(get(one(page), sheet).doc.blocks.empty());

    // Two lists of names with the lines of each one cut between them are one table, and what comes after it is not a part of it.
    page.clear();
    for (int i = 0; i < 6; i++)
        page += put(50, 706 - 20 * i, "Name " + std::to_string(i)) + put(260, 706 - 20 * i, std::to_string(10 + i)) + put(310, 706 - 20 * i, "Other " + std::to_string(i)) + put(520, 706 - 20 * i, std::to_string(20 + i)) + across(700 - 20 * i, 50, 290) + across(700 - 20 * i, 310, 550);
    page += put(50, 550, "The next part", "B", 16) + put(50, 520, "It has its own text.");
    const Got lists = get(one(page));
    CHECK_MSG(lists.doc.blocks.size() == 3 && lists.doc.blocks[0].rows.size() == 6 && cell(lists, 0, 5, 0) == "Name 5" && cell(lists, 0, 5, 3) == "25", lists.text);

    // A picture that is larger than what is seen of it does not cover the last card.
    Maker shown;
    const int image = shown.stream("/Type/XObject/Subtype/Image/Width 1/Height 1/ColorSpace/DeviceGray/BitsPerComponent 8", "x");
    shown.page(cards(1, 5) + "q 300 60 260 100 re W n 400 0 0 400 200 0 cm /I Do Q\n" + put(320, 70, "Name of the picture", "C", 7), "", "/XObject<</I " + std::to_string(image) + " 0 R>>");
    const Got photo = get(shown.file(), sheet);
    CHECK_MSG(photo.doc.blocks.size() == 1 && cell(photo, 0, 5, 0) == "5" && cell(photo, 0, 5, 3) == right + "5.", photo.text);
}

TEST_GROUP(pdf_letters)
{
    // Names of letters, and the table that says which ones the codes are.
    Maker m;
    const int map = m.stream("", "1 begincodespacerange <00> <FF> endcodespacerange\n1 beginbfchar <01> <00480069> endbfchar\n2 beginbfrange <02> <04> <0041> <05> <06> [<00F1> <D83DDE00>] endbfrange");
    const std::string fonts = "/ExtGState<<>>/Properties<</P <</ActualText(real)>>>>";
    m.page("BT /G 11 Tf 50 700 Td <0102030405> Tj ET\nBT /H 11 Tf 50 660 Td (a\\200\\201) Tj ET\n/Span<</ActualText<FEFF00660069>>>BDC " + put(50, 620, "xyz") + "EMC\n/Span/P BDC " + put(50, 580, "other") + "EMC\n", "", fonts);
    std::string& page = m.objects.back();
    page.replace(page.find("/F<<"), 0, "/G<</Type/Font/Subtype/TrueType/BaseFont/X/FirstChar 1/Widths[1000 600 600 600 600 600]/ToUnicode " + std::to_string(map) + " 0 R>>/H<</Type/Font/Subtype/Type1/BaseFont/Y/FirstChar 97/LastChar 129/Encoding<</Differences[128/Euro/uni00E9]>>>>");
    is(get(m.file()), "HiABC\xC3\xB1\n\na\xE2\x82\xAC\xC3\xA9\n\nfi\n\nreal\n");

    // A font that does not say what its letters are.
    Maker n;
    n.page("BT /G 11 Tf 50 700 Td <00010002> Tj ET\n" + put(50, 660, "Known text"));
    std::string& other = n.objects.back();
    other.replace(other.find("/F<<"), 0, "/G<</Type/Font/Subtype/Type0/BaseFont/X/Encoding/Identity-H/DescendantFonts[<</Type/Font/Subtype/CIDFontType0/BaseFont/X/CIDSystemInfo<</Registry(Adobe)/Ordering(Identity)/Supplement 0>>>>]>>");
    const Got g = get(n.file());
    CHECK_MSG(g.text.find("Known text") != std::string::npos && noted(g, L"does not say which letters"), g.text);
}

static std::string zlib(const std::string& s)
{
    std::string out = "\x78\x9C";
    Deflater d([&](const uint8_t* p, size_t n) { out.append((const char*)p, n); return true; });
    CHECK(d.write(s.data(), s.size()) && d.finish());
    const uint32_t a = adler32(1, s.data(), s.size());
    for (int i = 24; i >= 0; i -= 8)
        out += (char)(a >> i);
    return out;
}

TEST_GROUP(pdf_files)
{
    const std::string text = put(50, 700, "The same text"), want = "The same text\n";
    // Without its table, with a wrong one, with things before and after, or cut at the end.
    Maker m;
    m.page(text);
    is(get(m.file(false)), want);
    std::string bad = m.file();
    bad.replace(bad.find("0000000009"), 10, "0000000099");
    is(get(bad), want);
    is(get("Things that a server put here\r\n" + m.file() + std::string(3000, ' ')), want);
    is(get(m.file().substr(0, m.file().find("trailer"))), want);

    // Every filter, alone and one after the other.
    const auto filtered = [&](const std::string& head, const std::string& data) {
        Maker f;
        f.page(text);
        f.objects[2] = "<<" + head + "/Length " + std::to_string(data.size()) + ">>stream\n" + data + "\nendstream";
        return get(f.file());
    };
    std::string hex, runs;
    for (const char c : text) {
        char two[4];
        snprintf(two, sizeof two, "%02X", (uint8_t)c);
        hex += two;
        runs += '\0';
        runs += c;
    }
    is(filtered("/Filter/ASCIIHexDecode", hex + ">"), want);
    is(filtered("/Filter/RunLengthDecode", runs + "\x80"), want);
    is(filtered("/Filter/FlateDecode", zlib(text)), want);
    is(filtered("/Filter[/ASCIIHexDecode/RL]", [&] {
        std::string h;
        for (const char c : runs) {
            char two[4];
            snprintf(two, sizeof two, "%02x", (uint8_t)c);
            h += two;
        }
        return h + "80>";
    }()), want);
    is(filtered("/Filter/ASCII85Decode", "6<#'\\7Na]6<+[710H`;.0Ha>*+=KZmB4uC4+D,>2ALSa$C*5rE~>"), "Eighty five\n");
    is(filtered("/Filter[/AHx/LZW]", "80108a82017918403910150cc201a8c0403718438a864100a0986536880b4693b0822f198dc74ae653618cd029849a840452a404>"), "Lem Ziv Lem Ziv Welch\n");

    // Rows with the difference of each byte with the one above, as in a table of places.
    std::string rows;
    std::string wide = text;
    wide.resize((wide.size() + 9) / 10 * 10, ' ');
    for (size_t i = 0; i < wide.size(); i += 10) {
        rows += '\2';
        for (size_t k = i; k < i + 10; k++)
            rows += (char)(wide[k] - (i ? wide[k - 10] : 0));
    }
    is(filtered("/Filter/FlateDecode/DecodeParms<</Predictor 12/Columns 10>>", zlib(rows)), want);

    // The objects inside a compressed one, and the table in other.
    std::string inside, places;
    const std::string kept[] = {"<</Type/Catalog/Pages 2 0 R>>", "<</Type/Pages/Kids[3 0 R]/Count 1>>", "<</Type/Page/Parent 2 0 R/MediaBox[0 0 600 800]/Contents 5 0 R/Resources<</Font<</F<</Type/Font/Subtype/Type1/BaseFont/Helvetica>>>>>>>>"};
    for (int i = 0; i < 3; i++) {
        places += std::to_string(i + 1) + " " + std::to_string(inside.size()) + " ";
        inside += kept[i] + " ";
    }
    const std::string packed = zlib(places + inside);
    std::string pdf = "%PDF-1.5\n", table;
    const auto row = [&](int kind, size_t at, int index) { table += {(char)kind, (char)(at >> 8), (char)at, (char)index}; };
    row(0, 0, 0);
    for (int i = 0; i < 3; i++)
        row(2, 4, i);
    row(1, pdf.size(), 0);
    pdf += "4 0 obj\n<</Type/ObjStm/N 3/First " + std::to_string(places.size()) + "/Filter/FlateDecode/Length " + std::to_string(packed.size()) + ">>stream\n" + packed + "\nendstream\nendobj\n";
    row(1, pdf.size(), 0);
    pdf += "5 0 obj\n<</Length " + std::to_string(text.size()) + ">>stream\n" + text + "\nendstream\nendobj\n";
    const size_t at = pdf.size();
    row(1, at, 0);
    const std::string t = zlib(table);
    pdf += "6 0 obj\n<</Type/XRef/Size 7/W[1 2 1]/Root 1 0 R/Filter/FlateDecode/Length " + std::to_string(t.size()) + ">>stream\n" + t + "\nendstream\nendobj\n";
    is(get(pdf + "startxref\n" + std::to_string(at) + "\n%%EOF"), want);
    is(get(pdf + "startxref\n12\n%%EOF"), want); // it is found again

    // Pages.
    Maker many;
    for (int i = 1; i <= 4; i++)
        many.page(put(50, 700 - 20 * i, std::string((size_t)i, 'x') + " is written here."));
    PdfRead what;
    what.pages = L"2,4";
    is(get(many.file(), what), "xx is written here.\n\n<div style=\"break-after: page\"></div>\n\nxxxx is written here.\n");
    what.pages = L"9";
    CHECK(get(many.file(), what).error == L"Page 9 does not exist. The PDF has 4 pages");

    // Forms, links and fields. A link to a program of the computer does not stay.
    Maker f;
    const int form = f.stream("/Type/XObject/Subtype/Form/BBox[0 0 600 800]/Resources<</Font<</Z<</Type/Font/Subtype/Type1/BaseFont/Helvetica>>>>>>", "BT /Z 11 Tf 50 700 Td (Inside of a form) Tj ET");
    const int look = f.stream("/Type/XObject/Subtype/Form/BBox[0 0 200 20]/Resources<</Font<</Z<</Type/Font/Subtype/Type1/BaseFont/Helvetica>>>>>>", "BT /Z 11 Tf 2 5 Td (Written in a field) Tj ET");
    f.page("/X Do\n" + put(50, 660, "A site") + put(50, 620, "A program"), "/Annots[<</Subtype/Link/Rect[48 655 100 672]/A<</S/URI/URI(https://example.com/a)>>>><</Subtype/Link/Rect[48 615 110 632]/A<</S/URI/URI(file:///c:/x.exe)>>>><</Subtype/Widget/Rect[50 500 250 520]/AP<</N " + std::to_string(look) + " 0 R>>>>]", "/XObject<</X " + std::to_string(form) + " 0 R>>");
    is(get(f.file()), "Inside of a form\n\n[A site](https://example.com/a)\n\nA program\n\nWritten in a field\n");
}

TEST_GROUP(pdf_passwords)
{
    // Of the same page. "user" opens it but does not let to copy its text, and "owner" can do all.
    static const struct { const char* name; size_t size; const char* data; } files[] = {
        {"RC4 of 40 bits", 688,
         "%PDF-1.7\0121 0 obj\012<</Type/Catalog/Pages 2 0 R>>\012endobj\0122 0 obj\012<</Type/Pages/Count 1/Kids[3 0 R]>>\012endobj\0123 0 obj\012<</Type/Page/"
         "Parent 2 0 R/MediaBox[0 0 300 200]/Contents 5 0 R/Resources<</Font<</F 4 0 R>>>>>>\012endobj\0124 0 obj\012<</Type/Font/Subtype/Type1/BaseFont/Helveti"
         "ca>>\012endobj\0125 0 obj\012<</Length 48>>\012stream\012\314ot\207\255N\344@q\011{\361\366\260\352\346m\246\3020\024\231\311\024d\231\2504-\256\305"
         "\0115d\317\213\251q\210\010\341\210C\002\013\316Y\027\012endstream\012endobj\012trailer<</Size 6/Root 1 0 R/ID[<62C39B536FC28D35C2BAC3B5C2BFC29E><983B"
         "31932E9C9A645F0853A34FDC8B55>]/Encrypt<</Filter/Standard/R 2/V 1/Length 40/P -3900/EncryptMetadata true/O<94E8094419662A774442FB072E3D9F19E9D130EC09A4"
         "D0061E78FE920F7AB62F>/U<39D4666B1A1353DE76EAF71E13EE9AE4B9FBCAC526B7BDC5C5030E39E28EFFB9>>>>>"},
        {"RC4 of 128 bits", 689,
         "%PDF-1.7\0121 0 obj\012<</Type/Catalog/Pages 2 0 R>>\012endobj\0122 0 obj\012<</Type/Pages/Count 1/Kids[3 0 R]>>\012endobj\0123 0 obj\012<</Type/Page/"
         "Parent 2 0 R/MediaBox[0 0 300 200]/Contents 5 0 R/Resources<</Font<</F 4 0 R>>>>>>\012endobj\0124 0 obj\012<</Type/Font/Subtype/Type1/BaseFont/Helveti"
         "ca>>\012endobj\0125 0 obj\012<</Length 48>>\012stream\012\327t\243x\362I\337-R\341Z\264\261\231\331\303\333\356\006\242#\261\324\243\303\331\331l\251"
         "\347\317\373\236\213U\255\004\020\332\252*\014\311\355y\242!~\012endstream\012endobj\012trailer<</Size 6/Root 1 0 R/ID[<C3B07BC38F4304C28F1D0AC3906EC2"
         "A6><6F5ED717FD9D168868A7969944423A61>]/Encrypt<</Filter/Standard/R 3/V 2/Length 128/P -3900/EncryptMetadata true/O<0BA3835F88F90388E74E54584125CE142BE"
         "0DE24C6B0D37746E075B891756671>/U<76EE6D82A56971784B9B21671E95FB3328BF4E5E4E758A4164004E56FFFA0108>>>>>"},
        {"AES of 128 bits", 798,
         "%PDF-1.7\0121 0 obj\012<</Type/Catalog/Pages 2 0 R>>\012endobj\0122 0 obj\012<</Type/Pages/Count 1/Kids[3 0 R]>>\012endobj\0123 0 obj\012<</Type/Page/"
         "Parent 2 0 R/MediaBox[0 0 300 200]/Contents 5 0 R/Resources<</Font<</F 4 0 R>>>>>>\012endobj\0124 0 obj\012<</Type/Font/Subtype/Type1/BaseFont/Helveti"
         "ca>>\012endobj\0125 0 obj\012<</Length 80>>\012stream\012\202iwBi\274_3\340h3\226\313\301\026\213\010\030\262\311\015\337A\020\344(\243Q\344\373QYA"
         "\353\251spUL\036\202mSa\304\275<s\035C\222\255=g6T\?s|\275\324\261\336\227\203:\247\361\024\313E\222\022'\356Q\242\017\214\361\012endstream\012endobj"
         "\012trailer<</Size 6/Root 1 0 R/ID[<C2BEC389C294C388C2A770C3B8C29E1F><22C1F02E31D6D42C8A7F5144AC69801D>]/Encrypt<</Filter/Standard/R 4/V 4/Length 128/"
         "P -3900/EncryptMetadata true/StmF/StdCF/StrF/StdCF/CF<</StdCF<</AuthEvent/DocOpen/CFM/AESV2/Length 16>>>>/O<0BA3835F88F90388E74E54584125CE142BE0DE24C6"
         "B0D37746E075B891756671>/U<44AC16E22692C1B713CDB9D1D923EE6128BF4E5E4E758A4164004E56FFFA0108>>>>>"},
        {"AES of 256 bits", 1040,
         "%PDF-1.7\0121 0 obj\012<</Type/Catalog/Pages 2 0 R>>\012endobj\0122 0 obj\012<</Type/Pages/Count 1/Kids[3 0 R]>>\012endobj\0123 0 obj\012<</Type/Page/"
         "Parent 2 0 R/MediaBox[0 0 300 200]/Contents 5 0 R/Resources<</Font<</F 4 0 R>>>>>>\012endobj\0124 0 obj\012<</Type/Font/Subtype/Type1/BaseFont/Helveti"
         "ca>>\012endobj\0125 0 obj\012<</Length 80>>\012stream\012\012\303\361\011\021\353\204I\325f\016G4\356\270\020b\361{\324\211\036;n\222B\014\227\321\275"
         "d2\267\267\345\250\231Szj\275\253G\352t\363\026\?\253\264D \315\257\216\007\365\362\350\251\3373\252\356\366\010\025\327)\246\373\310H@CNVP\206\220"
         "\012endstream\012endobj\012trailer<</Size 6/Root 1 0 R/ID[<6407511DC2BF2DC3A9C394C3B7C2B5C3><EEFF4BF63F56654E47D9E07E9886D4F8>]/Encrypt<</Filter/Stand"
         "ard/R 6/V 5/Length 256/P -3900/EncryptMetadata true/StmF/StdCF/StrF/StdCF/CF<</StdCF<</AuthEvent/DocOpen/CFM/AESV3/Length 32>>>>/O<BA8327FC9B6871A6A79"
         "7064BC828D9FCEFBFD412C604ED40F85118D4D02A3766949E1719F705A325D859AFAEA567BF46>/U<61420423E0D26063466BE321D7FB0EDCD3AC0D155370764E7DF63E3DF9AC8E9B65D13"
         "A8FB7BF633E87C69E251B51A49F>/OE<80D340C3A09CB7271FCE70C64702577002202BFFF16C345192F415D9BEC0F085>/UE<5F8C34AB40618902943CDFB63C3FE46B580F92A5936EFE323"
         "8CD0730DC0F0691>/Perms<F7EF82483334DB3D44129A42997E1D9B>>>>>"},
    };
    for (const auto& f : files) {
        const std::string pdf(f.data, f.size);
        PdfRead what;
        CHECK_MSG(get(pdf, what).error == L"The PDF needs a password", f.name);
        what.password = "other";
        CHECK_MSG(get(pdf, what).error == L"The password of the PDF is not correct", f.name);
        what.password = "user";
        CHECK_MSG(get(pdf, what).error.find(L"does not allow to copy") != std::wstring::npos, f.name);
        what.password = "owner";
        CHECK_MSG(get(pdf, what).text == "A secret of nobody\n", f.name);
    }
}

TEST_GROUP(pdf_pictures)
{
    // Two pixels by two, red, green, blue and white, with a mask that hides the last one.
    Maker m;
    const std::string mask = std::to_string(m.stream("/Type/XObject/Subtype/Image/Width 2/Height 2/ColorSpace/DeviceGray/BitsPerComponent 8", std::string("\xFF\xFF\xFF\x00", 4)));
    const std::string photo = std::to_string(m.stream("/Type/XObject/Subtype/Image/Width 2/Height 2/ColorSpace/DeviceRGB/BitsPerComponent 8/SMask " + mask + " 0 R", std::string("\xFF\0\0\0\xFF\0\0\0\xFF\xFF\xFF\xFF", 12)));
    m.page(put(50, 750, "Before") + "q 100 0 0 100 50 600 cm /P Do Q\n" + put(50, 550, "After"), "", "/XObject<</P " + photo + " 0 R>>");
    const Got g = get(m.file());
    CHECK(g.doc.images.size() == 1 && g.doc.images[0].mime == "image/png" && g.doc.images[0].data.size() > 60 && !memcmp(g.doc.images[0].data.data(), "\x89PNG", 4));
    CHECK(g.doc.images.size() == 1 && g.doc.images[0].data[25] == 6 && g.doc.images[0].width == 100); // with transparency
    CHECK(g.doc.blocks.size() == 3 && g.doc.blocks[1].spans.size() == 1 && g.doc.blocks[1].spans[0].image == 0);
    PdfRead text;
    text.pictures = false;
    CHECK(get(m.file(), text).doc.images.empty());

    // A page that only has a picture has nothing to copy.
    Maker scan;
    const std::string paper = std::to_string(scan.stream("/Type/XObject/Subtype/Image/Width 1/Height 1/ColorSpace/DeviceGray/BitsPerComponent 8", "x"));
    scan.page("q 600 0 0 800 0 0 cm /P Do Q", "", "/XObject<</P " + paper + " 0 R>>");
    CHECK(get(scan.file(), text).error.find(L"has no text") != std::wstring::npos);
}

TEST_GROUP(pdf_hostile)
{
    // What looks in it must end, always with a reason.
    for (const char* bad : {"", "%PDF-", "%PDF-1.4\n%%EOF", "%PDF-1.4\n1 0 obj<</Type/Catalog/Pages 1 0 R>>endobj trailer<</Root 1 0 R>>",
                            "%PDF-1.4\n1 0 obj<</Type/Catalog/Pages 2 0 R>>endobj 2 0 obj<</Kids[2 0 R 2 0 R]/Count 99999999>>endobj trailer<</Root 1 0 R>>",
                            "%PDF-1.4\nxref\n0 4000000000\n0000000000 65535 f \ntrailer<</Root 1 0 R/Prev 9>>startxref\n9\n%%EOF",
                            "%PDF-1.4\n1 0 obj 1 0 R endobj trailer<</Root 1 0 R/Encrypt<</Filter/Standard/V 1e30/R -5>>>>"})
        CHECK_MSG(!get(bad).error.empty(), bad);
    CHECK(get("%PDF-1.4\n1 0 obj" + std::string(300000, '[') + "endobj trailer" + std::string(300000, '<')).text.empty());

    // A form that is inside of itself, and drawings inside of drawings that would need hours.
    Maker loop;
    const std::string self = std::to_string(loop.objects.size() + 1);
    loop.stream("/Type/XObject/Subtype/Form/BBox[0 0 600 800]/Resources<</XObject<</X " + self + " 0 R>>>>", "/X Do /X Do " + put(50, 600, "again"));
    loop.page(put(50, 700, "Good") + "/X Do", "", "/XObject<</X " + self + " 0 R>>");
    CHECK(get(loop.file()).text.find("Good") == 0);
    Maker bomb;
    std::string ten, last = std::to_string(bomb.stream("/Type/XObject/Subtype/Form/BBox[0 0 600 800]", put(50, 600, "x")));
    for (int i = 0; i < 10; i++)
        ten += "/X Do ";
    for (int i = 0; i < 12; i++)
        last = std::to_string(bomb.stream("/Type/XObject/Subtype/Form/BBox[0 0 600 800]/Resources<</XObject<</X " + last + " 0 R>>>>", ten));
    bomb.page(put(50, 700, "Good") + ten, "", "/XObject<</X " + last + " 0 R>>");
    const ULONGLONG start = GetTickCount64();
    CHECK(get(bomb.file()).text.find("Good") == 0 && GetTickCount64() - start < 5000);

    // 1 GB of spaces in 1 MB.
    Maker big;
    big.page("");
    std::string packed = "\x78\x9C";
    Deflater d([&](const uint8_t* p, size_t n) { packed.append((const char*)p, n); return true; });
    const std::string spaces(1 << 20, ' ');
    for (int i = 0; i < 1024; i++)
        d.write(spaces.data(), spaces.size());
    d.finish();
    big.objects[2] = "<</Filter/FlateDecode/Length " + std::to_string(packed.size()) + ">>stream\n" + packed + "\nendstream";
    CHECK(get(big.file()).text.empty());
}

// What this program writes is read again as it was.
TEST_GROUP(pdf_round_trip)
{
    const std::string text =
        "# A title of the document\n\nA paragraph with **bold text**, *slanted text* and [a link](https://example.com/), that is long enough to need more than one line of the page, so the reader has to join the lines again. \xC3\x91" "and\xC3\xBA.\n\n"
        "## Other title\n\n- One\n- Two\n  - Inside\n\n1. First\n2. Second\n\n| Name | Amount |\n| --- | ---: |\n| Something | 12 |\n| Other thing | 3400 |\n\n```\nint a = 1;\n    b();\n```\n\nThe end.\n";
    std::string pdf;
    std::vector<std::wstring> notes;
    std::wstring error;
    Doc doc;
    DocInput in(doc);
    read_markdown(text, in);
    CHECK(write_doc_pdf(Job(), doc, [&](const uint8_t* p, size_t n) { pdf.append((const char*)p, n); return true; }, &notes, &error));
    is(get(pdf), text);
}

TEST_GROUP(pdf_conversions)
{
    Job job;
    job.output_dir = test_folder();
    job.input = job.output_dir + L"\\read.pdf";
    job.from = Fmt::Pdf;
    const std::string pdf = one(put(50, 760, "Some text.") + cities(true));
    const HANDLE h = CreateFileW(job.input.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    DWORD n = 0;
    CHECK(WriteFile(h, pdf.data(), (DWORD)pdf.size(), &n, nullptr));
    CloseHandle(h);
    for (const Fmt to : {Fmt::Docx, Fmt::Xlsx, Fmt::Txt, Fmt::Md, Fmt::Html, Fmt::Csv, Fmt::Tsv, Fmt::Json}) {
        job.to = to;
        const Result r = convert(job);
        CHECK_MSG(r.ok && r.files.size() == 1 && detect_file(r.files[0]) == to, narrow(format_info(to).ext) + narrow(r.error));
        Buffer b;
        std::wstring error;
        if (to == Fmt::Csv && r.ok && read_file(r.files[0], &b, &error))
            CHECK_MSG(std::string((const char*)b.data.get(), b.size).find("Santiago,Chile,6200") != std::string::npos, std::string((const char*)b.data.get(), b.size));
    }
}
