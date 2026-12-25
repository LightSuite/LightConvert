#pragma once

#include "pdf_file.h"

enum class PictureStatus : uint8_t { Ok, Unknown, Damaged };

// A picture of a PDF as a file: a JPEG as it is, a fax as TIFF and the others as PNG.
PictureStatus pdf_picture(PdfFile& file, uint32_t object, size_t most, std::vector<uint8_t>* out);
