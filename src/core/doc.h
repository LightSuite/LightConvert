#pragma once

#include <cstdint>
#include <string>
#include <vector>

// A document in memory, between any reader (Markdown, HTML, text, DOCX, a table) and any
// writer (the same ones and PDF). All text is UTF-8.

enum SpanStyle : uint8_t {
    kBold = 1,
    kItalic = 2,
    kCode = 4,
    kStrike = 8,
    kUnderline = 16,
    kSuper = 32,
    kSub = 64
};

struct Span {
    std::string text;       // "\n" is a line break inside the paragraph
    uint8_t style = 0;      // SpanStyle
    std::string link;       // empty when it is not a link
    int image = -1;         // index in Doc::images; text is then its description
};

struct TableCell {
    std::vector<Span> spans;
    uint8_t align = 0;      // 0 left, 1 center, 2 right
    uint16_t colspan = 1;
    uint16_t rowspan = 1;
};

enum class BlockKind : uint8_t { Paragraph, Heading, ListItem, Code, Rule, Table, PageBreak };

struct Block {
    BlockKind kind = BlockKind::Paragraph;
    uint8_t level = 0;      // Heading: 1 to 6. ListItem: 0 is the outer list
    uint8_t quote = 0;      // how many quotes it is inside of
    uint8_t align = 0;      // 0 left, 1 center, 2 right, 3 justified
    bool ordered = false;   // ListItem
    int number = 0;         // ListItem of an ordered list
    int8_t check = -1;      // ListItem of a task list: 0 pending, 1 done
    std::string info;       // Code: language
    std::vector<Span> spans; // Code has one span with all its lines
    std::vector<std::vector<TableCell>> rows;
    bool header = false;    // Table: the first row is a header
};

struct DocImage {
    std::string mime;               // "image/png", "image/jpeg"...
    std::vector<uint8_t> data;
    float width = 0, height = 0;    // points; 0 uses the size of the image
};

struct Doc {
    std::string title;
    std::vector<Block> blocks;
    std::vector<DocImage> images;
    std::vector<std::wstring> notes; // what the reader could not keep
};
