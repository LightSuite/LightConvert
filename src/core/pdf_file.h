#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// The objects of a PDF file. They are read where they are each time that they are needed: what
// stays in memory is the table that says where each one is.

enum class PdfKind : uint8_t { None, Null, Number, String, Name, Array, Dict, Ref, Word };

struct PdfVal {
    const char* p = nullptr;     // its first byte. For a name, the one after "/"
    size_t n = 0;                // bytes, with the brackets of a list, a dictionary or a string
    const char* limit = nullptr; // where the data that it is in ends
    double number = 0;           // Number, and the object that a Ref leads to
    uint32_t object = 0;         // the one it is in, 0 when nothing in it is encrypted
    PdfKind kind = PdfKind::None;

    explicit operator bool() const { return kind != PdfKind::None && kind != PdfKind::Null; }
    bool is(const char* text) const; // a name or a word
    std::string name() const;
};

// Reads one value after another.
struct PdfLex {
    const char* p;
    const char* end;
    uint32_t object = 0;
    bool refs = true; // "5 0 R" exists. Not in the content of a page
    PdfLex(const char* from, const char* to, uint32_t o = 0, bool r = true) : p(from), end(to), object(o), refs(r) {}
    PdfLex(const PdfVal& list); // what is inside of a list or a dictionary
    PdfVal next();

private:
    void space();
    void skip_string();
};

// What Windows does better than some more code here.
struct PdfHelp {
    // MD5 (128), or SHA-2 (256, 384, 512)
    std::function<bool(int bits, const void* data, size_t size, uint8_t* out)> hash;
    // AES of whole blocks, CBC
    std::function<bool(bool encrypt, const uint8_t* key, size_t key_size, const uint8_t* iv, uint8_t* data, size_t size)> aes;
    // Text of an old Asian encoding to UTF-8
    std::function<std::string(uint32_t code_page, const char* s, size_t n)> decode;
};

// The file can have any number: these ones are not negative and always fit.
inline int pdf_int(double v) { return v > 0 ? (int)(v < 2e9 ? v : 2e9) : 0; }
inline uint64_t pdf_place(double v) { return v > 0 && v < 7e13 ? (uint64_t)v : 0; }

class PdfFile {
public:
    // The data must stay until the end. False with a reason.
    bool open(const char* data, size_t size, const std::string& password, const PdfHelp& help, const std::function<bool()>& stop, std::wstring* error);

    std::vector<uint32_t> pages; // their objects

    PdfVal object(uint32_t number);
    PdfVal resolve(PdfVal v);
    PdfVal raw(const PdfVal& dict, const char* key);
    PdfVal get(const PdfVal& dict, const char* key) { return resolve(raw(dict, key)); }
    double number(const PdfVal& dict, const char* key, double otherwise = 0);
    std::string bytes(const PdfVal& string);   // without escapes nor encryption
    std::string text(const PdfVal& string);    // one that is not in the content of a page, as UTF-8
    PdfVal info(const char* key) { return get(get(trailer_, "Info"), key); }
    PdfVal root(const char* key);

    // The data of a stream. With picture, stops at a filter of images and says which one it is.
    bool stream(const PdfVal& v, std::string* out, size_t most, std::string* picture = nullptr, PdfVal* parms = nullptr);

    // Between pages: what is no longer needed. No PdfVal can be used after it.
    void trim();

    uint64_t work = 0; // bytes that were looked at, to give up in time with a hostile file
    bool can_copy = true;
    const PdfHelp* help = nullptr;

private:
    struct Entry {
        uint64_t at : 46;  // place in the file, or the stream that has it
        uint64_t gen : 16; // or its index in the stream
        uint64_t kind : 2; // 0 unknown, 1 in the file, 2 in a stream, 3 free
    };
    struct Pack {
        uint32_t number;
        std::string data;
        std::vector<std::pair<uint32_t, uint32_t>> places; // object and where it starts
    };

    const char* data_ = nullptr;
    const char* end_ = nullptr;
    std::vector<Entry> entries_;
    std::vector<std::unique_ptr<Pack>> packs_;
    size_t packed_ = 0; // bytes of them
    PdfVal trailer_;
    uint32_t catalog_ = 0;
    bool rebuilt_ = false;
    int opening_ = 0;
    std::string key_;
    enum Cipher : uint8_t { Plain, Rc4, Aes, Aes256 } streams_ = Plain, strings_ = Plain;
    std::function<bool()> stop_;

    void set(uint32_t number, uint64_t at, uint64_t gen, uint64_t kind, bool replace);
    bool read_table(size_t at);
    bool read_table_stream(const PdfVal& v);
    bool rebuild();
    Pack* pack(uint32_t number);
    bool find_pages();
    bool unlock(const std::string& password, std::wstring* error);
    void decrypt(std::string& s, uint32_t object, Cipher cipher);
};
