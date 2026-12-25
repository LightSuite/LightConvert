#include "engines.h"

#include <new>

#include "files.h"
#include "routes.h"

// A text without letters is a text. The others always have something inside.
static bool may_be_empty(Fmt f)
{
    return f == Fmt::Txt || f == Fmt::Md || f == Fmt::Html || (format_info(f).family == Family::Sheet && f != Fmt::Xlsx);
}

static Result run(const Job& job)
{
    if (!may_be_empty(job.from) && !file_size(job.input))
        return fail(L"The file is empty. Look for another copy of it");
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

// Texts of a file can end in an error or a note, and from there in a terminal, that obeys some
// characters. Others change the order of what is read.
static std::wstring clean(std::wstring s)
{
    for (wchar_t& c : s)
        if (c < 32 || (c >= 0x7F && c < 0xA0) || c == 0x61C || (c >= 0x200B && c < 0x2010) || (c >= 0x2028 && c < 0x202F) || (c >= 0x2060 && c < 0x2070) || c == 0xFEFF)
            c = L' ';
    if (s.size() > 500)
        s = s.substr(0, s[499] >= 0xD800 && s[499] < 0xDC00 ? 499 : 500) + L"\x2026";
    return s;
}

Result convert(const Job& asked)
{
    if (asked.cancelled())
        return stopped();
    OutputCount output;
    Job job = asked;
    job.output = &output;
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
    if (!r.ok && output.refused == OutputCount::DiskFull)
        r.error = L"The disk is almost full, so the conversion stopped. Free some space or choose another folder";
    if (!r.ok && output.refused == OutputCount::TooBig) {
        r.too_big = true;
        r.error = L"The result is bigger than " + std::to_wstring(job.most_output >> 20) + L" MB";
    }
    // HEIC and AVIF open when only half of what they need is there, and fail when they are drawn.
    const Need need = format_info(job.from).read_need;
    if (!r.ok && need != Need::None && r.error == error_text((HRESULT)0xC00D5212)) // MF_E_TOPO_CODEC_NOT_FOUND
        r.error = need_text(need);
    r.error = clean(r.error);
    for (std::wstring& n : r.notes)
        n = clean(n);
    if (r.ok)
        copy_internet_mark(job.input, r.files);
    else if (r.error.empty())
        r.error = L"The conversion failed";
    return r;
}
