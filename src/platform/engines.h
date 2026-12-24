#pragma once

#include "job.h"

// Converts one file with the engine of its route. Safe to call from several threads.
// The thread must have COM (ComThread).
Result convert(const Job& job);

Result engine_image(const Job& job);
Result engine_image_pdf(const Job& job);
Result engine_svg(const Job& job);
Result engine_pdf_render(const Job& job);
Result engine_table(const Job& job);
Result engine_document(const Job& job);
Result engine_media(const Job& job);
Result engine_archive(const Job& job);
