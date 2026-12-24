#pragma once

#include "doc_util.h"

class ZipWriter;

// Word documents. data must be alive while it reads.
bool read_docx(const void* data, size_t size, DocInput& in, std::wstring* error);

// PNG, JPEG, GIF, BMP and TIFF go inside; other images must be converted before.
bool docx_image(const std::string& mime);
bool write_docx(const Doc& doc, bool letter, ZipWriter& zip, const std::function<bool()>& stop, std::vector<std::wstring>* notes = nullptr);
