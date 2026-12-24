#include "document_io.h"
#include "engines.h"

Result engine_pdf_render(const Job& job)
{
    Result r;
    render_pdf(job, job.input, &r);
    return r;
}

void render_pdf(const Job&, const std::wstring&, Result* result)
{
    result->error = L"Not implemented yet";
}
