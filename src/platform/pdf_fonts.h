#pragma once

#include <dwrite_2.h>

#include <initializer_list>
#include <map>
#include <string>
#include <vector>

#include "pdf_writer.h"
#include "win.h"

// Letters of one run, ready for a page.
struct PdfRun {
    PdfText text;         // operators for a BT block, after its position
    PdfText outline;      // shapes, for fonts that cannot go in the file. Empty for almost all
    float x = 0;          // left side, from the start of the run given by DirectWrite
    float width = 0;
    int font = 0;
    bool slant = false;   // the font has no italics of its own
};

// Turns the glyphs of DirectWrite into text of a PDF, and embeds only the glyphs that were
// used. The fonts are written at the end, so pages can be written before them.
class PdfFonts {
public:
    PdfFonts(PdfWriter& pdf, std::vector<std::wstring>* notes) : pdf_(pdf), notes_(notes) {}
    ~PdfFonts();
    bool init(std::wstring* error);
    IDWriteFactory2* factory() const { return dwrite_.get(); }

    // The first of the families that this computer has and that allows embedding.
    std::wstring family(std::initializer_list<const wchar_t*> names);
    Com<IDWriteFontFace> face(const std::wstring& family, bool bold);

    // color is an operator like "0 g".
    PdfRun run(const DWRITE_GLYPH_RUN& r, const DWRITE_GLYPH_RUN_DESCRIPTION& d, const char* color);

    std::string resource(int font) const; // "/F1 5 0 R"
    bool finish(std::wstring* error);     // before PdfWriter::finish

private:
    enum Way : uint8_t { Subset, Whole, Outline, Blocked };
    struct Font {
        Com<IDWriteFontFace> face;
        Com<IDWriteFontFileStream> stream; // keeps data alive
        void* context = nullptr;
        const uint8_t* data = nullptr;
        uint64_t size = 0;
        std::string key;
        Way way = Subset;
        bool color = false;
        int id = 0;
        double upem = 1000;
        std::vector<int> width;    // thousandths of the size; -1 until it is needed
        std::vector<uint8_t> used;
        std::vector<wchar_t> text; // what each glyph means; 0 when it is not one unit
        std::map<uint16_t, std::wstring> longer;
    };

    int find(IDWriteFontFace* face);
    Way way(Font& f);
    int width(Font& f, uint16_t glyph);
    bool means(Font& f, uint16_t glyph, const std::wstring& text);
    void glyphs(Font& f, const DWRITE_GLYPH_RUN& r, const DWRITE_GLYPH_RUN_DESCRIPTION* d, PdfText& out);
    bool color_glyphs(Font& f, const DWRITE_GLYPH_RUN& r, const DWRITE_GLYPH_RUN_DESCRIPTION& d, const char* color, PdfText& out);
    PdfRun other_font(const DWRITE_GLYPH_RUN& r, const DWRITE_GLYPH_RUN_DESCRIPTION& d, const char* color);
    std::string subset(Font& f, const std::vector<uint16_t>& keep);
    bool write(Font& f, int index);

    PdfWriter& pdf_;
    std::vector<std::wstring>* notes_;
    Com<IDWriteFactory2> dwrite_;
    Com<IDWriteFontCollection> system_;
    std::vector<Font> fonts_;
    bool missing_ = false; // a character without a font
    std::vector<std::pair<Com<IDWriteFontFace>, int>> known_;
};
