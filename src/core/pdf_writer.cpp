#include "pdf_writer.h"

#include <cmath>
#include <cstdio>

#include "text.h"

std::string pdf_number(double v)
{
    // By hand, because printf is slow for the hundreds of thousands of numbers of a big table.
    long long n = std::fabs(v) < 1e9 ? std::llround(std::fabs(v) * 10000) : 0;
    const bool minus = v < 0 && n;
    char b[24];
    char* p = b + sizeof b;
    int places = 4;
    while (places && n % 10 == 0) {
        n /= 10;
        places--;
    }
    if (places) {
        for (; places; places--, n /= 10)
            *--p = (char)('0' + n % 10);
        *--p = '.';
    }
    do
        *--p = (char)('0' + n % 10);
    while (n /= 10);
    if (minus)
        *--p = '-';
    return std::string(p, b + sizeof b);
}

PdfText& PdfText::operator<<(const char* text)
{
    s += text;
    return *this;
}

PdfText& PdfText::operator<<(const std::string& text)
{
    s += text;
    return *this;
}

PdfText& PdfText::operator<<(double v)
{
    s += pdf_number(v);
    return *this;
}

std::string pdf_string(const std::string& utf8)
{
    bool plain = true;
    for (const char c : utf8)
        plain = plain && c >= 32 && c < 127;
    std::string out;
    if (plain) {
        out = "(";
        for (const char c : utf8) {
            if (c == '(' || c == ')' || c == '\\')
                out += '\\';
            out += c;
        }
        return out + ")";
    }
    out = "<FEFF";
    char b[8];
    for (const wchar_t c : widen(utf8)) {
        snprintf(b, sizeof b, "%04X", (unsigned)c);
        out += b;
    }
    return out + ">";
}

PdfWriter::PdfWriter(ByteSink out) : out_(std::move(out))
{
    // The second line tells other programs that the file is binary.
    put("%PDF-1.7\n%\xE2\xE3\xCF\xD3\n");
    tree_ = reserve();
}

void PdfWriter::put(const void* data, size_t size)
{
    at_ += size;
    ok_ = ok_ && !too_big() && out_((const uint8_t*)data, size);
}

int PdfWriter::reserve()
{
    offset_.push_back(0);
    return (int)offset_.size();
}

void PdfWriter::object(int id, const std::string& body)
{
    offset_[id - 1] = at_;
    put(std::to_string(id) + " 0 obj\n" + body + "\nendobj\n");
}

int PdfWriter::object(const std::string& body)
{
    const int id = reserve();
    object(id, body);
    return id;
}

void PdfWriter::stream(int id, const std::string& dict, const void* data, size_t size, bool deflate)
{
    std::string packed;
    if (deflate) {
        // zlib format: header, data and checksum.
        packed = "\x78\x9C";
        Deflater d([&](const uint8_t* p, size_t n) {
            packed.append((const char*)p, n);
            return true;
        });
        d.write(data, size);
        d.finish();
        const uint32_t sum = adler32(1, data, size);
        for (int i = 24; i >= 0; i -= 8)
            packed += (char)(sum >> i);
        data = packed.data();
        size = packed.size();
    }
    offset_[id - 1] = at_;
    put(std::to_string(id) + " 0 obj\n<<" + dict + (deflate ? "/Filter/FlateDecode" : "") + "/Length " + std::to_string(size) + ">>\nstream\n");
    put(data, size);
    put("\nendstream\nendobj\n");
}

int PdfWriter::stream(const std::string& dict, const void* data, size_t size, bool deflate)
{
    const int id = reserve();
    stream(id, dict, data, size, deflate);
    return id;
}

void PdfWriter::page(double width, double height, const std::string& content, const std::string& resources, const std::string& annotations)
{
    const int body = stream("", content.data(), content.size(), content.size() > 200);
    pages_.push_back(object("<</Type/Page/Parent " + std::to_string(tree_) + " 0 R/MediaBox[0 0 " + pdf_number(width) + " " + pdf_number(height) + "]/Contents " +
                            std::to_string(body) + " 0 R/Resources<<" + resources + ">>" + (annotations.empty() ? "" : "/Annots[" + annotations + "]") + ">>"));
}

bool PdfWriter::finish(const std::string& title)
{
    std::string kids;
    for (const int p : pages_)
        kids += std::to_string(p) + " 0 R ";
    object(tree_, "<</Type/Pages/Count " + std::to_string(pages_.size()) + "/Kids[" + kids + "]>>");
    const int info = object("<</Producer(LightConvert)" + (title.empty() ? std::string() : "/Title" + pdf_string(title)) + ">>");
    const int root = object("<</Type/Catalog/Pages " + std::to_string(tree_) + " 0 R" + (title.empty() ? "" : "/ViewerPreferences<</DisplayDocTitle true>>") + ">>");

    const uint64_t xref = at_;
    char line[32];
    std::string table = "xref\n0 " + std::to_string(offset_.size() + 1) + "\n0000000000 65535 f \n";
    for (const uint64_t o : offset_) {
        snprintf(line, sizeof line, "%010llu 00000 n \n", (unsigned long long)o);
        table += line;
    }
    put(table + "trailer\n<</Size " + std::to_string(offset_.size() + 1) + "/Root " + std::to_string(root) + " 0 R/Info " + std::to_string(info) + " 0 R>>\nstartxref\n" +
        std::to_string(xref) + "\n%%EOF\n");
    return ok_;
}
