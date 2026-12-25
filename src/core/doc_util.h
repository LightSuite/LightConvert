#pragma once

#include <functional>
#include <map>
#include <string>
#include <vector>

#include "doc.h"

// What the readers and writers of documents share.

using Names = std::map<std::string, int>;
using Stop = std::function<bool()>;

int& remember(Names& names, const std::string& name, int value); // the value of a new name, or the one it had
void add_note(std::vector<std::wstring>* notes, const wchar_t* text); // once

static const int kMaxQuote = 16;    // deeper quotes and lists stay at this depth
static const int kMaxListLevel = 8; // 0 to 8, as in Word

// More or less what the pieces of a Doc use in memory, for DocInput::used.
static const size_t kSpanBytes = 100, kCellBytes = 40;

// What a reader works with. It never opens anything by itself.
struct DocInput {
    Doc& doc;
    Stop stop;
    // An image file next to the document. False when it is not there or not allowed.
    std::function<bool(const std::string& path, std::vector<uint8_t>* data)> load;
    Names images;  // already loaded
    Names anchors; // name of a place in the document, to the block where it is
    size_t room = 64u << 20;        // for the copies of long addresses and descriptions
    size_t image_room = 448u << 20; // for the images
    size_t used = 0;                // memory of what is read, without the blocks and the images
    int tried = 0;                  // files that load() was asked for
    bool too_big = false;           // the document needs too much memory, so it is not complete

    explicit DocInput(Doc& d) : doc(d) {}
    void note(const wchar_t* text) { add_note(&doc.notes, text); }
    // True when the reader must end. open are the pieces of text that are not in the document yet.
    bool stopped(size_t open = 0);
    void anchor(const std::string& name); // the next block has this name
    // Each piece of text has a copy of its address, so a small file with a long one could use
    // all the memory.
    bool fits(size_t size);
    const std::string& link(const std::string& url);
};

void append_spans(std::vector<Span>& to, std::vector<Span>&& from);
std::string plain_text(const std::vector<Span>& spans);

// Appends texts and numbers. Much less code than a chain of "+".
struct Piece {
    const char* s;
    size_t n; // the number itself when s is nullptr, and kToEnd when s ends in zero
    static const size_t kToEnd = (size_t)-1;
    Piece(const char* t) : s(t), n(kToEnd) {}
    Piece(const std::string& t) : s(t.data()), n(t.size()) {}
    Piece(const char* t, size_t size) : s(t), n(size) {}
    Piece(int v) : s(nullptr), n((size_t)v) {}
    Piece(size_t v) : s(nullptr), n(v) {}
};
void cat(std::string& out, std::initializer_list<Piece> parts);

// Appends text, to the last span if it looks the same.
extern const std::string kNoLink;
void add_text(std::vector<Span>& spans, Piece text, uint8_t style = 0, const std::string& link = kNoLink);

// An image from a data: address or from a file next to the document. A remote one becomes a
// link, and one that cannot be read becomes its description. Sizes in points, 0 if unknown.
// known keeps the result for the next use of the same data: address, and starts as kNotRead.
static const int kNotRead = -2;
void add_image(DocInput& in, std::vector<Span>& spans, const std::string& src, const std::string& alt, uint8_t style, const std::string& link, float width = 0, float height = 0, int* known = nullptr);
int add_image_data(DocInput& in, std::vector<uint8_t>&& data, float width, float height); // -1 if it is not an image

const char* image_mime(const uint8_t* data, size_t size); // nullptr if it is not an image
bool image_points(const DocImage& image, float* width, float* height);

void append_base64(std::string& out, const uint8_t* data, size_t size);
std::string code_language(const std::string& s); // the first word, without what could end a block of code
std::string unescape_url(const std::string& s); // "%20" to a space

// Decodes the HTML entity at p ("&eacute;", "&#233;"). Returns its length, 0 if it is not one.
// Some work without ";" in HTML, but not in Markdown.
size_t html_entity(const char* p, const char* end, std::string& out, bool strict = false);

// The last step of every reader and the first of every writer: removes links that are not
// safe and line breaks at the ends, and limits what the merged cells of a table can cover.
void finish_doc(Doc& doc);

// Points the links to "#name" at the headings they lead to. The others lose the link.
void resolve_anchors(DocInput& in);

// The name that GitHub gives to each heading. Empty for the other blocks.
std::vector<std::string> heading_names(const Doc& doc);

// The cells of a table by row and column, with merged cells in every place that they cover.
struct GridCell {
    const TableCell* cell = nullptr; // nullptr where the row has no cell
    bool first = false;              // the top left corner
};
struct Grid {
    size_t columns = 0;
    std::vector<std::vector<GridCell>> rows; // some rows can be shorter
    std::vector<uint8_t> align;              // of each column: the one of its first cell with text
    bool merged = false;
    bool too_big = false; // almost all of it would be empty, so it is not complete
    GridCell at(size_t r, size_t c) const { return c < rows[r].size() ? rows[r][c] : GridCell(); }
};
Grid make_grid(const Block& table, size_t most = (size_t)-1);

// Walks the spans opening and closing styles in the right order.
static const uint8_t kLinkBit = 128;
struct InlineSink {
    virtual void open(uint8_t style, const Span& s) = 0; // one bit of SpanStyle, or kLinkBit
    virtual void close(uint8_t style) = 0;
    virtual void text(const Span& s) = 0;
    const Stop* stop = nullptr;
protected:
    ~InlineSink() = default;
};
void walk_spans(const std::vector<Span>& spans, InlineSink& to);
const char* style_tag(uint8_t bit); // "strong", "em"...

// Where a writer leaves its text while it works. False when it cannot be written.
using TextSink = std::function<bool(const std::string&)>;
// For the writers, that look here often: true when they must end. Gives the text that is ready to
// the sink, except the last byte, because they look at it.
static const size_t kMuchText = 1u << 20;
bool halt(const Stop& stop, std::string& out, const TextSink& sink);
// append_xml in pieces, for text of any size. flush is halt() with its values.
void append_long(std::string& out, const char* s, size_t n, const Stop* flush);
static const size_t kMostImageText = 256u << 20; // bytes of images written as text

// The quotes and lists that are open at some point of the document. Turns the flat list of
// blocks into opening and closing.
struct Nesting {
    struct Level {
        bool quote;
        bool ordered;
        int level;   // of the list, as in Block
        int number;  // of the open item
        int width;   // for the writer: columns of the marker
        char marker;
    };
    std::vector<Level> levels;

    // Closes what does not hold the block, then opens the quotes it needs. For an item, true
    // means that it follows the item that is on top: same list.
    bool move_to(const Block& b, const std::function<void(const Level&)>& opened, const std::function<void(const Level&)>& closed);
    int quotes() const;
    std::string prefix(size_t count) const; // what goes before a line that is inside of them, in text files
};

// Position of a name in a sorted list of names, or -1.
int find_name(const char* const* names, int count, const char* s, size_t n);
