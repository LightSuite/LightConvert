#include <algorithm>
#include <cstdio>
#include <cstring>

#include "docx.h"
#include "text.h"
#include "zip.h"

static const char kXml[] = "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n";
#define OFFICE "http://schemas.openxmlformats.org/"
#define RELS OFFICE "officeDocument/2006/relationships"
#define MAIN "xmlns:w=\"" OFFICE "wordprocessingml/2006/main\""

static const int kQuoteStyles = 9;

static const char* extension(const std::string& mime)
{
    return mime == "image/png" ? "png" : mime == "image/jpeg" ? "jpeg" : mime == "image/gif" ? "gif" : mime == "image/bmp" ? "bmp" : nullptr;
}

bool docx_image(const std::string& mime) { return extension(mime) != nullptr; }

static std::string styles()
{
    std::string s = kXml;
    s += "<w:styles " MAIN "><w:docDefaults><w:rPrDefault><w:rPr><w:rFonts w:ascii=\"Calibri\" w:hAnsi=\"Calibri\" w:cs=\"Calibri\"/><w:sz w:val=\"22\"/><w:szCs w:val=\"22\"/></w:rPr></w:rPrDefault>"
         "<w:pPrDefault><w:pPr><w:spacing w:after=\"140\" w:line=\"264\" w:lineRule=\"auto\"/></w:pPr></w:pPrDefault></w:docDefaults>";
    const auto style = [&](const char* type, const char* id, const char* name, const char* based, const char* rest) {
        cat(s, {"<w:style w:type=\"", type, based ? "\" w:styleId=\"" : "\" w:default=\"1\" w:styleId=\"", id, "\"><w:name w:val=\"", name, "\"/>"});
        if (based)
            cat(s, {"<w:basedOn w:val=\"", based, "\"/>"});
        if (!strncmp(id, "Head", 4))
            s += "<w:next w:val=\"Normal\"/>";
        cat(s, {"<w:qFormat/>", rest, "</w:style>"});
    };
    style("paragraph", "Normal", "Normal", nullptr, "");
    style("character", "DefaultParagraphFont", "Default Paragraph Font", nullptr, "");
    style("table", "TableNormal", "Normal Table", nullptr, "<w:tblPr><w:tblInd w:w=\"0\" w:type=\"dxa\"/><w:tblCellMar><w:top w:w=\"0\" w:type=\"dxa\"/><w:left w:w=\"108\" w:type=\"dxa\"/><w:bottom w:w=\"0\" w:type=\"dxa\"/><w:right w:w=\"108\" w:type=\"dxa\"/></w:tblCellMar></w:tblPr>");
    static const int sizes[6] = {36, 30, 26, 24, 22, 22};
    char id[16], name[16], rest[360];
    for (int i = 0; i < 6; i++) {
        snprintf(id, sizeof id, "Heading%d", i + 1);
        snprintf(name, sizeof name, "heading %d", i + 1);
        snprintf(rest, sizeof rest, "<w:pPr><w:keepNext/><w:keepLines/><w:spacing w:before=\"%d\" w:after=\"100\"/><w:outlineLvl w:val=\"%d\"/></w:pPr><w:rPr><w:b/><w:color w:val=\"1F3864\"/><w:sz w:val=\"%d\"/><w:szCs w:val=\"%d\"/></w:rPr>", 320 - i * 30, i, sizes[i], sizes[i]);
        style("paragraph", id, name, "Normal", rest);
    }
    for (int i = 1; i <= kQuoteStyles; i++) {
        snprintf(id, sizeof id, i > 1 ? "Quote%d" : "Quote", i);
        snprintf(name, sizeof name, i > 1 ? "Quote %d" : "Quote", i);
        snprintf(rest, sizeof rest, "<w:pPr><w:pBdr><w:left w:val=\"single\" w:sz=\"18\" w:space=\"10\" w:color=\"BFBFBF\"/></w:pBdr><w:ind w:left=\"%d\"/></w:pPr><w:rPr><w:color w:val=\"595959\"/></w:rPr>", 360 * i);
        style("paragraph", id, name, "Normal", rest);
    }
    style("paragraph", "ListParagraph", "List Paragraph", "Normal", "<w:pPr><w:contextualSpacing/></w:pPr>");
    style("paragraph", "Code", "Code", "Normal",
          "<w:pPr><w:keepLines/><w:shd w:val=\"clear\" w:color=\"auto\" w:fill=\"F2F2F2\"/><w:spacing w:line=\"240\" w:lineRule=\"auto\"/></w:pPr><w:rPr><w:rFonts w:ascii=\"Consolas\" w:hAnsi=\"Consolas\" w:cs=\"Consolas\"/><w:noProof/><w:sz w:val=\"19\"/><w:szCs w:val=\"19\"/></w:rPr>");
    style("character", "CodeChar", "Code Char", "DefaultParagraphFont", "<w:rPr><w:rFonts w:ascii=\"Consolas\" w:hAnsi=\"Consolas\" w:cs=\"Consolas\"/><w:noProof/><w:shd w:val=\"clear\" w:color=\"auto\" w:fill=\"F2F2F2\"/></w:rPr>");
    style("character", "Hyperlink", "Hyperlink", "DefaultParagraphFont", "<w:rPr><w:color w:val=\"0563C1\"/><w:u w:val=\"single\"/></w:rPr>");
#define SIDE(name) "<w:" name " w:val=\"single\" w:sz=\"4\" w:space=\"0\" w:color=\"BFBFBF\"/>"
    style("table", "DocumentTable", "Document Table", "TableNormal",
          "<w:pPr><w:spacing w:before=\"40\" w:after=\"40\" w:line=\"240\" w:lineRule=\"auto\"/></w:pPr><w:tblPr><w:tblBorders>" SIDE("top") SIDE("left") SIDE("bottom") SIDE("right") SIDE("insideH") SIDE("insideV")
          "</w:tblBorders></w:tblPr><w:tblStylePr w:type=\"firstRow\"><w:rPr><w:b/></w:rPr><w:tcPr><w:shd w:val=\"clear\" w:color=\"auto\" w:fill=\"F2F2F2\"/></w:tcPr></w:tblStylePr>");
    return s + "</w:styles>";
}

// What Word accepts as an address. One bad character makes it say that the file is damaged.
static std::string safe_target(const std::string& link)
{
    static const char hex[] = "0123456789ABCDEF";
    const auto digit = [](char c) { return (c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'f'); };
    std::string out;
    bool place = false;
    for (size_t i = 0; i < link.size(); i++) {
        const uint8_t c = (uint8_t)link[i];
        if (c <= 32 || c == 127 || strchr("\"<>\\^`{|}", c) || (c == '#' && place) || (c == '%' && !(i + 2 < link.size() && digit(link[i + 1]) && digit(link[i + 2])))) {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 15];
        } else {
            place = place || c == '#';
            out += (char)c;
        }
    }
    return out;
}

namespace {

struct DocxWriter final : InlineSink {
    const Doc& doc;
    ZipWriter& zip;
    std::string out, rels, nums;
    Names links;    // to the number of its relationship
    Names headings; // name to block
    int next_rel = 10, next_id = 1, next_num = 2;
    double page_width = 0, room = 0; // points
    bool in_link = false, header = false;
    int count[kMaxListLevel + 1] = {}; // as Word will count them
    int ordered_num = 0;
    size_t steps = 0;
    bool failed = false; // or cancelled

    std::vector<std::wstring>* notes;

    DocxWriter(const Doc& d, ZipWriter& z, const Stop& s, std::vector<std::wstring>* n) : doc(d), zip(z), notes(n) { stop = &s; }

    void note(const wchar_t* text)
    {
        if (notes && std::find(notes->begin(), notes->end(), text) == notes->end())
            notes->push_back(text);
    }

    bool flush(size_t limit)
    {
        failed = failed || (!(++steps & 63) && *stop && (*stop)());
        if (!failed && out.size() < limit)
            return true;
        failed = failed || !zip.write(out.data(), out.size());
        out.clear();
        return !failed;
    }

    void open(uint8_t style, const Span& s) override
    {
        if (style != kLinkBit)
            return;
        if (s.link[0] == '#') {
            const auto to = headings.find(s.link.substr(1));
            if (to == headings.end())
                return;
            cat(out, {"<w:hyperlink w:anchor=\"_h", to->second, "\">"});
        } else {
            const std::string target = safe_target(s.link);
            // Word does not open a file with one of these in the name of a server.
            const size_t server = target.find("://");
            if (server != std::string::npos && target.substr(server + 3, target.find_first_of("/?#", server + 3) - server - 3).find('%') != std::string::npos) {
                note(L"Some links have addresses that Word does not accept, and are plain text now");
                return;
            }
            const auto known = links.emplace(target, next_rel);
            if (known.second) {
                cat(rels, {"<Relationship Id=\"rId", next_rel++, "\" Type=\"" RELS "/hyperlink\" Target=\""});
                append_xml(rels, target, true);
                rels += "\" TargetMode=\"External\"/>";
            }
            cat(out, {"<w:hyperlink r:id=\"rId", known.first->second, "\">"});
        }
        in_link = true;
    }
    void close(uint8_t style) override
    {
        if (style == kLinkBit && in_link) {
            out += "</w:hyperlink>";
            in_link = false;
        }
    }

    void run_start(const Span& s)
    {
        out += "<w:r>";
        const uint8_t st = s.style;
        if (!st && !in_link)
            return;
        out += "<w:rPr>";
        if (in_link)
            out += "<w:rStyle w:val=\"Hyperlink\"/>";
        else if (st & kCode)
            out += "<w:rStyle w:val=\"CodeChar\"/>";
        if (in_link && (st & kCode))
            out += "<w:rFonts w:ascii=\"Consolas\" w:hAnsi=\"Consolas\" w:cs=\"Consolas\"/>";
        if (st & kBold)
            out += "<w:b/>";
        if (st & kItalic)
            out += "<w:i/>";
        if (st & kStrike)
            out += "<w:strike/>";
        if (st & kUnderline)
            out += "<w:u w:val=\"single\"/>";
        if (st & (kSuper | kSub))
            out += st & kSuper ? "<w:vertAlign w:val=\"superscript\"/>" : "<w:vertAlign w:val=\"subscript\"/>";
        out += "</w:rPr>";
    }

    void write_text(const char* p, size_t n)
    {
        const char* end = p + n;
        while (p < end) {
            if (*p == '\n' || *p == '\t') {
                out += *p++ == '\n' ? "<w:br/>" : "<w:tab/>";
                continue;
            }
            const char* e = p;
            while (e < end && *e != '\n' && *e != '\t')
                e++;
            out += "<w:t xml:space=\"preserve\">";
            append_xml(out, p, (size_t)(e - p));
            out += "</w:t>";
            p = e;
        }
    }

    void text(const Span& s) override
    {
        flush(1 << 20); // the next one after the paragraph sees the error
        run_start(s);
        float w = 0, h = 0;
        if (s.image >= 0 && (size_t)s.image < doc.images.size() && docx_image(doc.images[(size_t)s.image].mime) && image_points(doc.images[(size_t)s.image], &w, &h)) {
            const double scale = std::min(1.0, std::min(room / w, 680.0 / h));
            const std::string size = "cx=\"" + std::to_string(std::max(1, (int)(w * scale * 12700))) + "\" cy=\"" + std::to_string(std::max(1, (int)(h * scale * 12700))) + "\"";
            std::string alt;
            append_xml(alt, s.text, true);
            const std::string id = std::to_string(next_id++);
            cat(out, {"<w:drawing><wp:inline distT=\"0\" distB=\"0\" distL=\"0\" distR=\"0\"><wp:extent ", size, "/><wp:docPr id=\"", id, "\" name=\"Image ", id, "\" descr=\"", alt,
                   "\"/><a:graphic><a:graphicData uri=\"" OFFICE "drawingml/2006/picture\"><pic:pic><pic:nvPicPr><pic:cNvPr id=\"", id, "\" name=\"Image ", id,
                   "\"/><pic:cNvPicPr/></pic:nvPicPr><pic:blipFill><a:blip r:embed=\"rImg", s.image, "\"/><a:stretch><a:fillRect/></a:stretch></pic:blipFill><pic:spPr><a:xfrm><a:off x=\"0\" y=\"0\"/><a:ext ", size,
                   "/></a:xfrm><a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom></pic:spPr></pic:pic></a:graphicData></a:graphic></wp:inline></w:drawing>"});
        } else if (s.image >= 0) {
            const std::string alt = "[" + (s.text.empty() ? std::string("image") : s.text) + "]";
            write_text(alt.data(), alt.size());
        } else {
            write_text(s.text.data(), s.text.size());
        }
        out += "</w:r>";
    }

    // The number of the list for Word. Its count goes on by itself, so another list is needed
    // only when it would not give the number of the item. 0 when there is no place for more
    // lists: Word opens a file with more than 2046, and shows the last ones without numbers.
    int list_number(const Block& b, int level)
    {
        if (!b.ordered)
            return 1;
        const int number = std::max(0, std::min(b.number, 32767));
        if (!ordered_num || count[level] + 1 != number) {
            if (next_num > 2040) {
                ordered_num = 0;
                note(L"Word has a limit of about 2000 numbered lists. The numbers of the last ones are plain text");
                return 0;
            }
            const int id = next_num++;
            cat(nums, {"<w:num w:numId=\"", id, "\"><w:abstractNumId w:val=\"1\"/><w:lvlOverride w:ilvl=\"", level, "\"><w:startOverride w:val=\"", number, "\"/></w:lvlOverride></w:num>"});
            ordered_num = id;
        }
        count[level] = number;
        for (int i = level + 1; i <= kMaxListLevel; i++)
            count[i] = 0;
        return ordered_num;
    }

    void align(uint8_t a)
    {
        if (a)
            out += a == 1 ? "<w:jc w:val=\"center\"/>" : a == 2 ? "<w:jc w:val=\"right\"/>" : "<w:jc w:val=\"both\"/>";
    }

    void paragraph(const Block& b, size_t index)
    {
        out += "<w:p><w:pPr>";
        const int quote = std::min<int>(b.quote, kQuoteStyles), level = std::min<int>(b.level, kMaxListLevel);
        const bool item = b.kind == BlockKind::ListItem, head = b.kind == BlockKind::Heading, code = b.kind == BlockKind::Code;
        const std::string quote_style = quote > 1 ? "Quote" + std::to_string(quote) : "Quote";
        if (head)
            cat(out, {"<w:pStyle w:val=\"Heading", std::max(1, std::min<int>(b.level, 6)), "\"/>"});
        else if (code || quote || item)
            cat(out, {"<w:pStyle w:val=\"", (code ? "Code" : quote ? quote_style : "ListParagraph"), "\"/>"});
        const int num = item ? list_number(b, level) : 0;
        if (num)
            cat(out, {"<w:numPr><w:ilvl w:val=\"", level, "\"/><w:numId w:val=\"", num, "\"/></w:numPr>"});
        if (quote && (head || code))
            out += "<w:pBdr><w:left w:val=\"single\" w:sz=\"18\" w:space=\"10\" w:color=\"BFBFBF\"/></w:pBdr>";
        const int inside = num || head ? 0 : item ? level + 1 : b.level;
        if (inside || (quote && (head || code)))
            cat(out, {"<w:ind w:left=\"", 360 * (inside + quote), "\"/>"});
        align(b.align);
        out += "</w:pPr>";
        if (head) {
            const std::string id = std::to_string(index);
            cat(out, {"<w:bookmarkStart w:id=\"", id, "\" w:name=\"_h", id, "\"/>"});
        }
        if (item && !num)
            cat(out, {"<w:r><w:t xml:space=\"preserve\">", b.number, ". </w:t></w:r>"});
        if (b.check >= 0)
            out += b.check ? "<w:r><w:t xml:space=\"preserve\">\u2612 </w:t></w:r>" : "<w:r><w:t xml:space=\"preserve\">\u2610 </w:t></w:r>";
        room = page_width - 18 * (inside + quote + (item ? level + 1 : 0));
        walk_spans(b.spans, *this);
        if (head)
            cat(out, {"<w:bookmarkEnd w:id=\"", index, "\"/>"});
        out += "</w:p>";
    }

    // Word stops at 63 columns and 32767 rows, so a bigger table goes in pieces.
    bool table(const Block& b)
    {
        static const size_t kColumns = 60, kRows = 30000;
        const Grid g = make_grid(b);
        const std::string indent = std::to_string(360 * (std::min<int>(b.quote, kMaxQuote) + b.level));
        if (g.columns > kColumns || g.rows.size() > kRows)
            note(L"Word has a limit of 63 columns and 32767 rows, so big tables are in several pieces");
        for (size_t r0 = 0; r0 < g.rows.size(); r0 += kRows)
            for (size_t c0 = 0; c0 < g.columns; c0 += kColumns) {
                const size_t c1 = std::min(c0 + kColumns, g.columns), r1 = std::min(r0 + kRows, g.rows.size());
                const bool first = b.header && !r0;
                cat(out, {"<w:tbl><w:tblPr><w:tblStyle w:val=\"DocumentTable\"/><w:tblW w:w=\"0\" w:type=\"auto\"/><w:tblInd w:w=\"", indent, "\" w:type=\"dxa\"/><w:tblLook w:val=\"", (first ? "0020" : "0000"), "\" w:firstRow=\"", (first ? "1" : "0"),
                       "\" w:lastRow=\"0\" w:firstColumn=\"0\" w:lastColumn=\"0\" w:noHBand=\"1\" w:noVBand=\"1\"/></w:tblPr><w:tblGrid>"});
                // Width by the longest text, from the first rows.
                std::vector<double> width(c1 - c0, 4);
                double total = 0;
                for (size_t c = c0; c < c1; c++) {
                    for (size_t r = r0; r < std::min(r1, r0 + 200); r++) {
                        const GridCell cell = g.at(r, c);
                        if (cell.first && cell.cell->colspan < 2)
                            width[c - c0] = std::max(width[c - c0], std::min<double>(40, (double)plain_text(cell.cell->spans).size()));
                    }
                    total += width[c - c0];
                }
                for (const double w : width)
                    cat(out, {"<w:gridCol w:w=\"", (int)(w / total * page_width * 20), "\"/>"});
                out += "</w:tblGrid>";
                for (size_t r = r0; r < r1; r++) {
                    out += first && !r ? "<w:tr><w:trPr><w:cantSplit/><w:tblHeader/></w:trPr>" : "<w:tr>";
                    for (size_t c = c0; c < c1;) {
                        const TableCell* cell = g.at(r, c).cell;
                        size_t e = c + 1;
                        double w = width[c - c0];
                        for (; cell && e < c1 && g.at(r, e).cell == cell; e++)
                            w += width[e - c0];
                        const bool above = cell && r > r0 && g.at(r - 1, c).cell == cell, below = cell && r + 1 < r1 && g.at(r + 1, c).cell == cell;
                        cat(out, {"<w:tc><w:tcPr><w:tcW w:w=\"", (int)(w / total * page_width * 20), "\" w:type=\"dxa\"/>"});
                        if (e - c > 1)
                            cat(out, {"<w:gridSpan w:val=\"", e - c, "\"/>"});
                        if (above || below)
                            out += above ? "<w:vMerge/>" : "<w:vMerge w:val=\"restart\"/>";
                        out += "</w:tcPr><w:p>";
                        if (g.at(r, c).first) {
                            if (cell->align) {
                                out += "<w:pPr>";
                                align(cell->align);
                                out += "</w:pPr>";
                            }
                            room = std::max(20.0, w / total * page_width - 11);
                            walk_spans(cell->spans, *this);
                        }
                        out += "</w:p></w:tc>";
                        c = e;
                    }
                    out += "</w:tr>";
                    if (!flush(1 << 18))
                        return false;
                }
                // Without a paragraph between them, Word joins two tables.
                out += "</w:tbl><w:p><w:pPr><w:spacing w:after=\"0\"/></w:pPr></w:p>";
            }
        return true;
    }

    bool code(const Block& b)
    {
        const std::string t = plain_text(b.spans);
        Block part;
        part.kind = BlockKind::Code;
        part.level = b.level;
        part.quote = b.quote;
        // A paragraph with thousands of lines takes Word a very long time.
        for (size_t at = 0; at <= t.size();) {
            size_t e = at;
            for (int lines = 0; lines < 200 && e != std::string::npos; lines++)
                e = t.find('\n', e + (lines > 0));
            if (e == std::string::npos)
                e = t.size();
            part.spans.clear();
            add_text(part.spans, t.data() + at, e - at);
            paragraph(part, 0);
            if (!flush(1 << 18))
                return false;
            at = e + 1;
        }
        return true;
    }
};

} // namespace

bool write_docx(const Doc& doc, bool letter, ZipWriter& zip, const Stop& stop, std::vector<std::wstring>* notes)
{
    DocxWriter w(doc, zip, stop, notes);
    w.page_width = (letter ? 12240 : 11906) / 20.0 - 2 * 56.7;
    std::string s;
    const auto part = [&](const char* name, std::initializer_list<Piece> parts) {
        s = kXml;
        cat(s, parts);
        return zip.add(name, s);
    };
    append_xml(s, doc.title);
    const std::string title = s;
#define WORD "application/vnd.openxmlformats-officedocument.wordprocessingml."
#define IMAGE(kind) "<Default Extension=\"" kind "\" ContentType=\"image/" kind "\"/>"
    if (!part("[Content_Types].xml", {"<Types xmlns=\"" OFFICE "package/2006/content-types\"><Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/><Default Extension=\"xml\" ContentType=\"application/xml\"/>"
                                      IMAGE("png") IMAGE("jpeg") IMAGE("gif") IMAGE("bmp")
                                      "<Override PartName=\"/word/document.xml\" ContentType=\"" WORD "document.main+xml\"/><Override PartName=\"/word/styles.xml\" ContentType=\"" WORD "styles+xml\"/><Override PartName=\"/word/settings.xml\" ContentType=\"" WORD
                                      "settings+xml\"/><Override PartName=\"/word/numbering.xml\" ContentType=\"" WORD "numbering+xml\"/><Override PartName=\"/docProps/core.xml\" ContentType=\"application/vnd.openxmlformats-package.core-properties+xml\"/></Types>"}) ||
        !part("_rels/.rels", {"<Relationships xmlns=\"" OFFICE "package/2006/relationships\"><Relationship Id=\"rId1\" Type=\"" RELS "/officeDocument\" Target=\"word/document.xml\"/><Relationship Id=\"rId2\" Type=\"" OFFICE
                              "package/2006/relationships/metadata/core-properties\" Target=\"docProps/core.xml\"/></Relationships>"}) ||
        !part("docProps/core.xml", {"<cp:coreProperties xmlns:cp=\"" OFFICE "package/2006/metadata/core-properties\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\"><dc:title>", title, "</dc:title></cp:coreProperties>"}) || !zip.add("word/styles.xml", styles()) ||
        !part("word/settings.xml", {"<w:settings " MAIN "><w:defaultTabStop w:val=\"720\"/><w:compat><w:compatSetting w:name=\"compatibilityMode\" w:uri=\"http://schemas.microsoft.com/office/word\" w:val=\"15\"/></w:compat></w:settings>"}) ||
        !zip.begin("word/document.xml"))
        return false;

    const std::vector<std::string> names = heading_names(doc);
    for (size_t i = 0; i < names.size(); i++)
        if (!names[i].empty())
            w.headings.emplace(names[i], (int)i);
    w.out = kXml;
    w.out += "<w:document " MAIN " xmlns:r=\"" RELS "\" xmlns:wp=\"" OFFICE "drawingml/2006/wordprocessingDrawing\" xmlns:a=\"" OFFICE "drawingml/2006/main\" xmlns:pic=\"" OFFICE "drawingml/2006/picture\"><w:body>";
    for (size_t i = 0; i < doc.blocks.size(); i++) {
        const Block& b = doc.blocks[i];
        if (!w.flush(1 << 18))
            return false;
        switch (b.kind) {
        case BlockKind::Rule: w.out += "<w:p><w:pPr><w:pBdr><w:bottom w:val=\"single\" w:sz=\"6\" w:space=\"1\" w:color=\"BFBFBF\"/></w:pBdr></w:pPr></w:p>"; break;
        case BlockKind::PageBreak: w.out += "<w:p><w:r><w:br w:type=\"page\"/></w:r></w:p>"; break;
        case BlockKind::Table:
            if (!w.table(b))
                return false;
            break;
        case BlockKind::Code:
            if (i && doc.blocks[i - 1].kind == BlockKind::Code)
                w.out += "<w:p><w:pPr><w:spacing w:after=\"0\"/></w:pPr></w:p>";
            if (!w.code(b))
                return false;
            break;
        default: w.paragraph(b, i);
        }
    }
    w.out += std::string("<w:sectPr><w:pgSz w:w=\"") + (letter ? "12240\" w:h=\"15840" : "11906\" w:h=\"16838") + "\"/><w:pgMar w:top=\"1134\" w:right=\"1134\" w:bottom=\"1134\" w:left=\"1134\" w:header=\"567\" w:footer=\"567\" w:gutter=\"0\"/></w:sectPr></w:body></w:document>";
    if (!w.flush(0) || !zip.end())
        return false;

    // Bullets and numbers, each with nine levels.
    s = kXml;
    s += "<w:numbering " MAIN ">";
    for (int kind = 0; kind < 2; kind++) {
        cat(s, {"<w:abstractNum w:abstractNumId=\"", kind, "\"><w:multiLevelType w:val=\"hybridMultilevel\"/>"});
        for (int i = 0; i <= kMaxListLevel; i++) {
            static const char* const bullets[3] = {"\u2022", "\u25E6", "\u25AA"};
            const std::string n = std::to_string(i);
            cat(s, {"<w:lvl w:ilvl=\"", n, "\"><w:start w:val=\"1\"/><w:numFmt w:val=\"", (kind ? "decimal" : "bullet"), "\"/><w:lvlText w:val=\"", (kind ? "%" + std::to_string(i + 1) + "." : std::string(bullets[i % 3])),
                 "\"/><w:lvlJc w:val=\"left\"/><w:pPr><w:ind w:left=\"", 360 * (i + 1), "\" w:hanging=\"360\"/></w:pPr></w:lvl>"});
        }
        s += "</w:abstractNum>";
    }
    cat(s, {"<w:num w:numId=\"1\"><w:abstractNumId w:val=\"0\"/></w:num>", w.nums, "</w:numbering>"});
    if (!zip.add("word/numbering.xml", s))
        return false;

    s = kXml;
    s += "<Relationships xmlns=\"" OFFICE "package/2006/relationships\">";
    int id = 1;
    for (const char* part : {"styles", "settings", "numbering"})
        cat(s, {"<Relationship Id=\"rId", id++, "\" Type=\"" RELS "/", part, "\" Target=\"", part, ".xml\"/>"});
    for (size_t i = 0; i < doc.images.size(); i++)
        if (const char* kind = extension(doc.images[i].mime)) {
            const std::string n = std::to_string(i), file = "media/image" + n + "." + kind;
            cat(s, {"<Relationship Id=\"rImg", n, "\" Type=\"" RELS "/image\" Target=\"", file, "\"/>"});
            const std::vector<uint8_t>& d = doc.images[i].data;
            if ((stop && stop()) || !zip.begin("word/" + file, doc.images[i].mime == "image/bmp" ? 5 : 0) || !zip.write(d.data(), d.size()) || !zip.end())
                return false;
        }
    cat(s, {w.rels, "</Relationships>"});
    return zip.add("word/_rels/document.xml.rels", s) && zip.finish();
}
