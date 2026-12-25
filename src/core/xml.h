#pragma once

#include <string>
#include <utility>
#include <vector>

// Reads XML one piece at a time, for XLSX, DOCX and SVG. It never fails: damaged XML gives
// what can be understood and then ends, maybe before the depth is 0 again. There are no DTD
// entities, so none can expand, and a tag with more than 4096 attributes, that no real file has,
// ends the reading.
class XmlReader {
public:
    enum Token { End, Open, Close, Text };

    XmlReader(const char* data, size_t size) : p_(data), end_(data + size) {}
    explicit XmlReader(const std::string& s) : XmlReader(s.data(), s.size()) {} // s must outlive it
    explicit XmlReader(std::string&&) = delete; // a temporary would not

    // An empty element gives Open and then Close.
    Token next();

    // After Open and Close. local() has no prefix: "w:p" gives "p".
    const std::string& name() const { return name_; }
    const char* local() const;
    bool is(const char* local_name) const;
    int depth() const { return depth_; } // 1 inside the first element

    // After Open. An empty prefix in the search matches any: "id" finds "r:id" if there is no "id".
    const std::string* attribute(const char* name) const;
    std::string get(const char* name, const char* otherwise = "") const;
    const std::vector<std::pair<std::string, std::string>>& attributes() const { return attributes_; }

    const std::string& text() const { return text_; } // after Text; spaces are kept

    // After Open: reads up to the Close of the same element.
    std::string inner_text();
    void skip();

private:
    const char* p_;
    const char* end_;
    std::string name_, text_;
    std::vector<std::pair<std::string, std::string>> attributes_;
    int depth_ = 0;
    bool close_now_ = false;
};

// Replaces "&amp;", "&#233;" and the like.
std::string decode_entities(const char* data, size_t size);
