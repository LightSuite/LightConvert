#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

enum class Encoding : uint8_t { Auto, Utf8, Utf16Le, Utf16Be, Windows1252 };

std::wstring widen(const char* s, size_t n);
inline std::wstring widen(const std::string& s) { return widen(s.data(), s.size()); }
std::string narrow(const std::wstring& s);

// Appends one code point as UTF-8. Invalid code points become U+FFFD.
void append_utf8(std::string& out, uint32_t cp);

// Reads one code point and moves p. Invalid bytes give U+FFFD and move one byte.
uint32_t next_utf8(const char*& p, const char* end);

bool valid_utf8(const char* data, size_t size);

// False for binary data.
bool looks_like_text(const uint8_t* data, size_t size);

// Auto looks at the byte order mark, then at the bytes. cut means that the data is only the
// start of a file, so a character split at the end is not an error.
Encoding detect_encoding(const uint8_t* data, size_t size, bool cut = false);

// Any supported encoding to UTF-8, without byte order mark. used tells which one it was, and
// damaged if something was not valid and became U+FFFD.
std::string decode_text(const uint8_t* data, size_t size, Encoding encoding = Encoding::Auto, Encoding* used = nullptr, bool cut = false, bool* damaged = nullptr);

// Escapes for HTML and XML. attribute also escapes quotes.
void append_xml(std::string& out, const char* s, size_t n, bool attribute = false);
inline void append_xml(std::string& out, const std::string& s, bool attribute = false) { append_xml(out, s.data(), s.size(), attribute); }

// A JSON string with its quotes.
void append_json(std::string& out, const char* s, size_t n);
