#pragma once

#include <string>

// Takes the end mark out of a complete deflate stream, so another one can follow it. This way
// several threads can write only one stream. False when it is not a stream of our Deflater.
bool open_deflate_end(std::string& stream);

// What goes after the last one.
const char kDeflateEnd[2] = {3, 0};
