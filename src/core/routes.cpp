#include "routes.h"

#include <algorithm>

// Order of the cards. For documents it is the order people ask for; the rest goes from the
// same family to the others.
static const Fmt kDocumentOrder[] = {Fmt::Pdf, Fmt::Html, Fmt::Docx, Fmt::Md, Fmt::Txt, Fmt::Png, Fmt::Xlsx, Fmt::Csv, Fmt::Tsv, Fmt::Json, Fmt::Jpg, Fmt::Webp};
static const Fmt kPdfOrder[] = {Fmt::Docx, Fmt::Xlsx, Fmt::Jpg, Fmt::Png, Fmt::Txt, Fmt::Md, Fmt::Html, Fmt::Csv, Fmt::Webp, Fmt::Tsv, Fmt::Json};
static const Fmt kSheetOrder[] = {Fmt::Xlsx, Fmt::Csv, Fmt::Json, Fmt::Html, Fmt::Pdf, Fmt::Md, Fmt::Tsv, Fmt::Ndjson, Fmt::Txt, Fmt::Docx};
static const Fmt kImageOrder[] = {Fmt::Jpg, Fmt::Png, Fmt::Webp, Fmt::Pdf, Fmt::Gif, Fmt::Ico, Fmt::Tiff, Fmt::Bmp, Fmt::Dds, Fmt::Mp4, Fmt::Wmv};
static const Fmt kAudioOrder[] = {Fmt::Mp3, Fmt::M4a, Fmt::Wav, Fmt::Flac, Fmt::Wma};
static const Fmt kVideoOrder[] = {Fmt::Mp4, Fmt::Mp3, Fmt::Gif, Fmt::Jpg, Fmt::M4a, Fmt::Wav, Fmt::Wmv, Fmt::Png, Fmt::Flac, Fmt::Wma};
static const Fmt kArchiveOrder[] = {Fmt::Zip, Fmt::Tgz, Fmt::SevenZ, Fmt::Tar, Fmt::Txt, Fmt::Csv, Fmt::Json};

static bool one_of(Fmt f, std::initializer_list<Fmt> list)
{
    return std::find(list.begin(), list.end(), f) != list.end();
}

static Engine engine_for(Fmt from, Fmt to)
{
    const FormatInfo &a = format_info(from), &b = format_info(to);
    if (!a.read || !b.write)
        return Engine::None;
    switch (a.family) {
    case Family::Image:
        if (from == Fmt::Svg)
            return one_of(to, {Fmt::Png, Fmt::Jpg, Fmt::Webp, Fmt::Bmp, Fmt::Ico, Fmt::Pdf}) ? Engine::Svg : Engine::None;
        if (to == Fmt::Pdf)
            return Engine::ImagePdf;
        if (from == Fmt::Gif && b.family == Family::Video)
            return Engine::Media;
        return b.family == Family::Image ? Engine::Image : Engine::None;
    case Family::Document:
        if (one_of(to, {Fmt::Png, Fmt::Jpg, Fmt::Webp}))
            return from == Fmt::Pdf ? Engine::PdfRender : Engine::Document;
        if ((from == Fmt::Html || from == Fmt::Pdf) && one_of(to, {Fmt::Xlsx, Fmt::Csv, Fmt::Tsv, Fmt::Json}))
            return Engine::Document;
        return b.family == Family::Document && from != to ? Engine::Document : Engine::None;
    case Family::Sheet:
        if (from == to)
            return Engine::None;
        return b.family == Family::Sheet || b.family == Family::Document ? Engine::Table : Engine::None;
    case Family::Audio:
        return b.family == Family::Audio && !(from == Fmt::Wma && to == Fmt::Wma) ? Engine::Media : Engine::None;
    case Family::Video:
        return b.family == Family::Video || b.family == Family::Audio || one_of(to, {Fmt::Gif, Fmt::Png, Fmt::Jpg}) ? Engine::Media : Engine::None;
    case Family::Archive:
        return from != to && (b.family == Family::Archive || one_of(to, {Fmt::Txt, Fmt::Csv, Fmt::Json})) ? Engine::Archive : Engine::None;
    default:
        return Engine::None;
    }
}

Route find_route(Fmt from, Fmt to)
{
    Route r;
    r.from = from;
    r.to = to;
    r.engine = engine_for(from, to);
    const Family target = format_info(to).family;
    // The pages of a document are already drawn for PNG and JPG. With 121 pages, all that is not
    // heavy takes 17 s of processor, and WebP would add 9.
    const bool pages = format_info(from).family == Family::Document && to == Fmt::Webp;
    r.heavy = pages || (r.engine == Engine::Media && (target == Family::Video || to == Fmt::Gif)) || (r.engine == Engine::Archive && target == Family::Archive);
    return r;
}

template <size_t N> static std::vector<Fmt> pick(Fmt from, const Fmt (&order)[N])
{
    std::vector<Fmt> out;
    for (const Fmt to : order)
        if (engine_for(from, to) != Engine::None)
            out.push_back(to);
    // The same format goes last: it only changes size or quality.
    const auto same = std::find(out.begin(), out.end(), from);
    if (same != out.end())
        std::rotate(same, same + 1, out.end());
    // Only games use it.
    const auto rare = std::find(out.begin(), out.end(), Fmt::Dds);
    if (rare != out.end())
        std::rotate(rare, rare + 1, out.end());
    return out;
}

std::vector<Fmt> route_targets(Fmt from)
{
    switch (format_info(from).family) {
    case Family::Image: return pick(from, kImageOrder);
    case Family::Document: return from == Fmt::Pdf ? pick(from, kPdfOrder) : pick(from, kDocumentOrder);
    case Family::Sheet: return pick(from, kSheetOrder);
    case Family::Audio: return pick(from, kAudioOrder);
    case Family::Video: return pick(from, kVideoOrder);
    case Family::Archive: return pick(from, kArchiveOrder);
    default: return {};
    }
}

std::vector<Fmt> suggested_targets(Fmt from, size_t count)
{
    std::vector<Fmt> out = route_targets(from);
    if (out.size() > count)
        out.resize(count);
    return out;
}

std::vector<Fmt> common_targets(const std::vector<Fmt>& from)
{
    std::vector<Fmt> out;
    if (from.empty())
        return out;
    for (const Fmt to : route_targets(from[0])) {
        bool all = true;
        for (const Fmt f : from)
            all = all && engine_for(f, to) != Engine::None;
        if (all)
            out.push_back(to);
    }
    return out;
}
