#pragma once

#include "deflate.h"
#include "doc.h"
#include "job.h"

// Writes the document in the format of the job (PDF, HTML, DOCX, MD, TXT, PNG, JPG) and fills
// the result. Used by every engine that ends in a document.
void save_document(const Job& job, Doc& doc, Result* result);

// The document as a PDF, with its text selectable and its fonts inside. Uses the paper, margin
// and font size of the options. False with a reason when it fails or is cancelled.
bool write_doc_pdf(const Job& job, const Doc& doc, const ByteSink& out, std::vector<std::wstring>* notes, std::wstring* error);

// Pages of a PDF file as images in the format of the job (PNG, JPG), with the pages, dpi and
// password of the options. Used for PDF files and for documents that end as an image.
void render_pdf(const Job& job, const std::wstring& pdf, Result* result);
