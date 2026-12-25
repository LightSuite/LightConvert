#pragma once

#include "doc.h"
#include "pdf_file.h"

// What a page of a PDF shows: words, straight lines and pictures, each one with its place.
// Places are in points from the top left corner of the page, as it is seen.

struct PageFont {
    uint8_t style = 0;       // SpanStyle
    bool wide = false;       // codes of two bytes
    uint32_t code_page = 0;  // of an old Asian encoding
    double scale = 0.001;    // of the widths
    float missing = 0;       // width of what has none
    struct Range { uint32_t first, last, value; };
    std::vector<Range> widths;   // the value is a float for wide fonts
    std::vector<Range> unicode;  // the value is a character, or kInPool and a place in the pool
    std::vector<Range> glyphs;   // from code to glyph, when they are not the same
    std::string pool;
    bool one_byte[256] = {};     // for wide fonts, codes that have only one
    float width[256] = {};
    uint32_t letter[256] = {};   // as in unicode, 0 when nobody knows
};
static const uint32_t kInPool = 0x80000000;

// The fonts of a file, while there are pages that use them.
class PageFonts {
public:
    explicit PageFonts(PdfFile& f) : file_(f) {}
    const PageFont* get(const PdfVal& ref);
    void trim(); // with PdfFile::trim

private:
    PdfFile& file_;
    struct Known { uint32_t object; const char* place; bool used; std::unique_ptr<PageFont> font; };
    std::vector<Known> known_;
    void load(const PdfVal& dict, PageFont& f);
    void load_map(const PdfVal& stream, PageFont& f, bool unicode);
    void load_simple(const PdfVal& dict, const PdfVal& about, PageFont& f);
};

struct PdfWord {
    float x0, x1, y, size;     // y is where the letters stand
    uint32_t text, count;      // in PageView::text
    uint16_t link;             // 0 for none, or 1 + index in PageView::links
    uint8_t style;
    uint8_t turn;              // 0 to 3 quarters of a turn, 4 for the others. Its place is after turning it
    bool space;                // there is one before it
};

struct PdfRule {
    float from, to, at;
    bool vertical;
    bool edge; // of an area with color, not a line
};

struct PdfDot { // small enough to be the bullet of a list
    float x0, x1, y;
};

struct PdfPicture {
    uint32_t object;
    float x0, y0, x1, y1;
};

struct PageView {
    float width = 0, height = 0;
    std::string text;
    std::vector<PdfWord> words;
    std::vector<PdfRule> rules;
    std::vector<PdfDot> dots;
    std::vector<PdfPicture> pictures;
    std::vector<std::string> links;
    size_t letters = 0, unknown = 0; // unknown: the font does not say which ones they are
    size_t drawn = 0;                // curves and slanted lines
    bool cut = false;                // it has too much, so it is not complete
};

// False when stopped.
bool read_pdf_page(PdfFile& file, PageFonts& fonts, uint32_t object, const std::function<bool()>& stop, PageView* out);

// For the tests: the text of the name of a letter, "eacute" or "uni00E9".
std::string pdf_letter(const std::string& name);
