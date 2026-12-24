#include "engines.h"

#include <new>

#include "files.h"
#include "routes.h"

static Result run(const Job& job)
{
    switch (find_route(job.from, job.to).engine) {
    case Engine::Image: return engine_image(job);
    case Engine::ImagePdf: return engine_image_pdf(job);
    case Engine::Svg: return engine_svg(job);
    case Engine::PdfRender: return engine_pdf_render(job);
    case Engine::Table: return engine_table(job);
    case Engine::Document: return engine_document(job);
    case Engine::Media: return engine_media(job);
    case Engine::Archive: return engine_archive(job);
    default: break;
    }
    if (job.from == Fmt::None)
        return fail(L"LightConvert does not recognize this file");
    return fail(std::wstring(L"There is no conversion from ") + format_info(job.from).name + L" to " + format_info(job.to).name);
}

Result convert(const Job& job)
{
    if (job.cancelled())
        return stopped();
    Result r;
    try {
        r = run(job);
    } catch (const std::bad_alloc&) {
        r = fail(L"There is not enough memory for this file");
    } catch (const std::exception&) {
        r = fail(L"The file is damaged or incomplete");
    }
    if (!r.ok && job.cancelled())
        return stopped();
    if (r.ok)
        copy_internet_mark(job.input, r.files);
    else if (r.error.empty())
        r.error = L"The conversion failed";
    return r;
}
