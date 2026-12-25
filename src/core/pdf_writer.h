#pragma once

#include <string>
#include <vector>

#include "deflate.h"

// Writes a PDF one object at a time. Numbers of objects start at 1.
class PdfWriter {
public:
    explicit PdfWriter(ByteSink out);

    int reserve();                                // number for an object written later
    void object(int id, const std::string& body);
    int object(const std::string& body);

    // dict has the entries without "<<", Length or Filter. deflate compresses the data.
    void stream(int id, const std::string& dict, const void* data, size_t size, bool deflate);
    int stream(const std::string& dict, const void* data, size_t size, bool deflate);

    // Size in points. resources is the body of the dictionary, without "<<".
    void page(double width, double height, const std::string& content, const std::string& resources, const std::string& annotations = "");
    int pages() const { return (int)pages_.size(); }

    bool finish(const std::string& title); // UTF-8
    bool ok() const { return ok_; }
    bool too_big() const { return at_ >= kMost; }

private:
    static const uint64_t kMost = 10000000000; // the table at the end has ten digits for each place
    void put(const std::string& s) { put(s.data(), s.size()); }
    void put(const void* data, size_t size);

    ByteSink out_;
    bool ok_ = true;
    uint64_t at_ = 0;
    std::vector<uint64_t> offset_;
    std::vector<int> pages_;
    int tree_;
};

std::string pdf_number(double v);               // short, never with an exponent
std::string pdf_string(const std::string& utf8); // with its delimiters

// Puts strings and numbers one after the other. Much less code than adding std::string.
struct PdfText {
    std::string s;
    PdfText& operator<<(const char* text);
    PdfText& operator<<(const std::string& text);
    PdfText& operator<<(double v);
};
