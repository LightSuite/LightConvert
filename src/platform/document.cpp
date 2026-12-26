#include <algorithm>
#include <cstring>

#include "document_io.h"
#include "docx.h"
#include "engines.h"
#include "epub.h"
#include "html.h"
#include "image.h"
#include "jpeg_info.h"
#include "markdown.h"
#include "pdf_text.h"
#include "plain.h"
#include "table_io.h"
#include "zip.h"

static const uint64_t kMostText = 160u << 20;   // bytes of a Markdown, HTML or text file
static const uint64_t kMostDocx = 1024u << 20;   // and of a book
static const uint64_t kMostImage = 64u << 20;   // bytes of each image next to the document
static const uint64_t kMostWritten = 768u << 20; // bytes of a document
static const wchar_t kTooBig[] = L"The document is too big: it has too much text, or millions of paragraphs, cells or pieces of text. Split it and try again";

// ---- Images next to the document ----

static std::wstring final_path(HANDLE h)
{
    std::wstring s(32768, 0);
    s.resize(std::min<size_t>(GetFinalPathNameByHandleW(h, &s[0], (DWORD)s.size(), FILE_NAME_NORMALIZED), 32767));
    return s;
}

// Reads an image that is in the folder of the document or below. The path comes from the
// document, so it could point anywhere: the last word is the real place of the open file.
static bool load_near(const std::wstring& folder, const std::string& address, size_t room, std::vector<uint8_t>* out)
{
    std::wstring path = widen(unescape_url(address.substr(0, address.find_first_of("?#"))));
    std::replace(path.begin(), path.end(), L'/', L'\\');
    if (path.empty() || path[0] == L'\\' || path.size() > 1000)
        return false;
    for (const wchar_t c : path)
        if (c < 32 || wcschr(L":*?\"<>|", c))
            return false;
    if ((L"\\" + path + L"\\").find(L"\\..\\") != std::wstring::npos)
        return false;

    const HANDLE dir = CreateFileW(long_path(folder).c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (dir == INVALID_HANDLE_VALUE)
        return false;
    std::wstring root = final_path(dir);
    CloseHandle(dir);
    // A link in the path can lead to another place, so it stops there without opening anything.
    std::wstring part = folder;
    for (size_t at = 0; at < path.size();) {
        const size_t e = std::min(path.find(L'\\', at), path.size());
        part += L"\\" + path.substr(at, e - at);
        const DWORD a = GetFileAttributesW(long_path(part).c_str());
        if (a == INVALID_FILE_ATTRIBUTES || (a & FILE_ATTRIBUTE_REPARSE_POINT))
            return false;
        at = e + 1;
    }
    const HANDLE h = CreateFileW(long_path(part).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    if (!root.empty() && root.back() != L'\\')
        root += L'\\';
    const std::wstring real = final_path(h);
    LARGE_INTEGER size;
    bool ok = GetFileType(h) == FILE_TYPE_DISK && root.size() > 1 && real.size() > root.size() && !_wcsnicmp(real.c_str(), root.c_str(), root.size()) && GetFileSizeEx(h, &size) && size.QuadPart > 0 &&
              (uint64_t)size.QuadPart <= std::min<uint64_t>(kMostImage, room);
    if (ok) {
        out->resize((size_t)size.QuadPart);
        DWORD n = 0;
        ok = ReadFile(h, out->data(), (DWORD)out->size(), &n, nullptr) && n == out->size() && image_mime(out->data(), out->size());
    }
    CloseHandle(h);
    return ok;
}

// ---- Reading ----

// The encodings of old pages, that Windows knows how to read.
static UINT code_page(const std::string& name)
{
    static const struct { const char* name; UINT page; } known[] = {{"shift_jis", 932}, {"shift-jis", 932}, {"x-sjis", 932}, {"windows-31j", 932}, {"gb2312", 936}, {"gbk", 936}, {"gb18030", 54936}, {"big5", 950}, {"euc-jp", 20932},
                                                                    {"iso-2022-jp", 50220}, {"euc-kr", 949}, {"ks_c_5601-1987", 949}, {"koi8-r", 20866}, {"koi8-u", 21866}, {"windows-874", 874}, {"tis-620", 874}};
    for (const auto& k : known)
        if (name == k.name)
            return k.page;
    const int windows = name.compare(0, 8, "windows-") ? 0 : atoi(name.c_str() + 8), iso = name.compare(0, 9, "iso-8859-") ? 0 : atoi(name.c_str() + 9);
    return windows >= 1250 && windows <= 1258 ? (UINT)windows : iso >= 2 && iso <= 15 ? 28590 + (UINT)iso : 0;
}

static std::string decode_page(const uint8_t* d, size_t size, Encoding wanted)
{
    if (wanted != Encoding::Auto)
        return decode_text(d, size, wanted);
    const bool mark = size > 2 && ((d[0] == 0xEF && d[1] == 0xBB) || (d[0] == 0xFF && d[1] == 0xFE) || (d[0] == 0xFE && d[1] == 0xFF));
    const std::string name = mark ? "" : html_charset(d, size);
    if (name == "iso-8859-1" || name == "windows-1252" || name == "us-ascii" || name == "latin1")
        return decode_text(d, size, Encoding::Windows1252);
    if (name == "utf-8" || name == "utf8") {
        // One bad character must not change all the others. But if most are bad, the page says
        // something that is not true.
        bool damaged = false;
        std::string text = decode_text(d, size, Encoding::Utf8, nullptr, false, &damaged);
        size_t bad = 0, all = 0;
        for (size_t at = 0; damaged && (at = text.find("\uFFFD", at)) != std::string::npos; at += 3)
            bad++;
        for (const char c : text)
            all += (uint8_t)c >= 0xC0;
        if (bad * 2 <= all)
            return text;
    }
    const UINT page = code_page(name);
    const int n = page && size ? MultiByteToWideChar(page, 0, (const char*)d, (int)size, nullptr, 0) : 0;
    if (n <= 0)
        return decode_text(d, size);
    std::wstring wide((size_t)n, 0);
    MultiByteToWideChar(page, 0, (const char*)d, (int)size, &wide[0], n);
    return narrow(wide);
}

static bool read_document(const Job& job, Doc* doc, std::wstring* error)
{
    DocInput in(*doc);
    in.stop = [&job] { return job.cancelled(); };
    if (job.from == Fmt::Pdf) {
        const bool good = read_pdf_document(job, in, error);
        if (in.too_big)
            *error = kTooBig;
        return good && !in.too_big;
    }
    if (job.from == Fmt::Docx || job.from == Fmt::Epub) {
        FileView file;
        if (!file.open(job.input, error, kMostDocx))
            return false;
        // A small file that expands to a lot of images is not a document.
        in.image_room = std::min<uint64_t>(in.image_room, (192u << 20) + 2 * (uint64_t)file.size());
        EpubRead what;
        what.decode = [](const uint8_t* d, size_t n) { return decode_page(d, n, Encoding::Auto); };
        what.breaks = job.to != Fmt::Txt && job.to != Fmt::Md;
        what.progress = [&job](double done) { job.report(done / 2); };
        const bool good = job.from == Fmt::Docx ? read_docx(file.data(), file.size(), in, error) : read_epub(file.data(), file.size(), what, in, error);
        if (in.too_big)
            *error = kTooBig;
        return good && !in.too_big;
    }
    Buffer data;
    if (!read_file(job.input, &data, error, kMostText))
        return false;
    const std::wstring folder = file_folder(job.input);
    std::vector<std::wstring> near_names;
    in.load = [&](const std::string& path, std::vector<uint8_t>* out) {
        if (!load_near(folder, path, in.image_room, out))
            return false;
        const std::wstring name = widen(unescape_url(path));
        if (std::find(near_names.begin(), near_names.end(), name) == near_names.end())
            near_names.push_back(name);
        return true;
    };
    const std::string text = job.from == Fmt::Html ? decode_page(data.data.get(), data.size, job.options.encoding) : decode_text(data.data.get(), data.size, job.options.encoding);
    data = Buffer();
    (job.from == Fmt::Html ? read_html : job.from == Fmt::Md ? read_markdown : read_plain)(text, in);
    // The document chooses them, and can show them so small that nobody sees them.
    if (!near_names.empty() && job.to != Fmt::Txt && format_info(job.to).family != Family::Sheet) {
        std::wstring list;
        for (size_t i = 0; i < std::min<size_t>(near_names.size(), 5); i++)
            list += (i ? L", " : L"") + near_names[i];
        if (near_names.size() > 5)
            list += L" and " + std::to_wstring(near_names.size() - 5) + L" more";
        in.note((L"Images of the folder of the document are inside the result: " + list).c_str());
    }
    if (in.too_big)
        *error = kTooBig;
    return !in.too_big;
}

// ---- Tables of a page ----

static Result save_page_tables(const Job& job, Doc& doc)
{
    // Each one is a file, or a sheet: a workbook with more than 10,000 cannot be read again.
    const size_t most = job.to == Fmt::Csv || job.to == Fmt::Tsv ? 500 : job.to == Fmt::Xlsx ? 10000 : SIZE_MAX;
    size_t left_out = 0;
    Table t;
    t.notes = doc.notes;
    bool merged = false;
    for (Block& block : doc.blocks) {
        if (block.kind != BlockKind::Table)
            continue;
        if (t.sheets.size() >= most) {
            left_out++;
            continue;
        }
        if (job.cancelled())
            return stopped();
        const Block b = std::move(block); // its memory is free after each one
        const Grid g = make_grid(b);
        merged = merged || g.merged;
        t.sheets.emplace_back();
        Sheet& s = t.sheets.back();
        s.name = "Table " + std::to_string(t.sheets.size());
        s.header = b.header;
        s.paragraphs = true;
        for (size_t r = 0; r < g.rows.size(); r++) {
            if (job.cancelled())
                return stopped();
            s.row_start.push_back(s.cells.size());
            for (size_t c = 0; c < g.columns; c++) {
                const GridCell cell = g.at(r, c);
                std::string text;
                if (cell.first)
                    for (const Span& span : cell.cell->spans)
                        for (size_t at = 0, e; at < span.text.size(); at = e + 2) { // hard spaces are normal ones here
                            e = std::min(span.text.find("\xC2\xA0", at), span.text.size());
                            text.append(span.text, at, e - at);
                            if (e < span.text.size())
                                text += ' ';
                        }
                s.cells.push_back(t.make(text.empty() ? CellType::Empty : CellType::Text, text));
            }
        }
    }
    if (t.sheets.empty())
        return fail(job.from == Fmt::Pdf ? L"No tables were found in the PDF. Convert it to Word or text instead" : L"The page has no tables. Convert it to PDF, Word or text instead");
    if (t.sheets.size() == 1)
        t.sheets[0].name = "Table";
    if (left_out) {
        std::string note;
        cat(note, {"Only the first ", most, " tables were converted: ", left_out, " were left out", job.to == Fmt::Xlsx ? "" : ". XLSX and JSON have room for more"});
        t.notes.push_back(widen(note));
    }
    if (merged)
        t.notes.push_back(L"Merged cells were separated. Their text is in the first one");
    Result r;
    save_table(job, t, &r);
    return r;
}

// ---- Writing ----

// Pixels that end when the user cancels: to write a big picture takes a second.
struct StopPixels final : IWICBitmapSource {
    IWICBitmapSource* from;
    const Job& job;
    StopPixels(IWICBitmapSource* f, const Job& j) : from(f), job(j) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override
    {
        *out = id == __uuidof(IUnknown) || id == __uuidof(IWICBitmapSource) ? this : nullptr;
        return *out ? S_OK : E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; } // it lives in convert_images
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE GetSize(UINT* w, UINT* h) override { return from->GetSize(w, h); }
    HRESULT STDMETHODCALLTYPE GetPixelFormat(WICPixelFormatGUID* f) override { return from->GetPixelFormat(f); }
    HRESULT STDMETHODCALLTYPE GetResolution(double* x, double* y) override { return from->GetResolution(x, y); }
    HRESULT STDMETHODCALLTYPE CopyPalette(IWICPalette* p) override { return from->CopyPalette(p); }
    HRESULT STDMETHODCALLTYPE CopyPixels(const WICRect* r, UINT stride, UINT size, BYTE* to) override { return job.cancelled() ? E_ABORT : from->CopyPixels(r, stride, size, to); }
};

// Takes out of a picture what says who, where and with what it was made, but not how it is turned.
// False when it cannot.
static bool strip_image(DocImage& i)
{
    const std::vector<uint8_t>& d = i.data;
    const std::string all(d.begin(), d.end());
    std::string out;
    JpegInfo info;
    // EXIF data that says only how it is turned.
    const auto turned = [&] { return std::string("MM\0*\0\0\0\x08\0\1\1\x12\0\3\0\0\0\1\0", 19) + (char)(info.orientation > 8 ? 1 : info.orientation) + std::string(6, 0); };
    if (i.mime == "image/jpeg") {
        if (!read_jpeg_info(d.data(), d.size(), &info))
            return false;
        out = strip_jpeg(d.data(), d.size());
        if (info.orientation > 1)
            out.insert(2, std::string("\xFF\xE1\0\x22" "Exif\0\0", 10) + turned());
    } else if (i.mime == "image/png") {
        out = all.substr(0, 8);
        for (size_t at = 8, n; at + 12 <= d.size(); at += n) {
            n = std::min(12 + (size_t)((uint32_t)d[at] << 24 | (uint32_t)d[at + 1] << 16 | (uint32_t)d[at + 2] << 8 | d[at + 3]), d.size() - at);
            const std::string kind = all.substr(at + 4, 4);
            if (kind == "eXIf") {
                read_exif(&d[at + 8], n - 12, &info);
                const std::string data = kind + turned();
                const uint32_t crc = crc32(0, data.data(), data.size());
                out += std::string("\0\0\0\x1A", 4) + data + (char)(crc >> 24) + (char)(crc >> 16) + (char)(crc >> 8) + (char)crc;
            } else if (kind != "tEXt" && kind != "zTXt" && kind != "iTXt" && kind != "tIME") {
                out.append(all, at, n);
            }
            if (kind == "IEND") // what follows is not of the picture
                break;
        }
    } else if (i.mime == "image/webp") {
        out = all.substr(0, 12);
        for (size_t at = 12, n; at + 8 <= d.size(); at += n) {
            n = std::min(8 + (size_t)(d[at + 4] | (uint32_t)d[at + 5] << 8 | (uint32_t)d[at + 6] << 16 | (uint32_t)d[at + 7] << 24) + (d[at + 4] & 1), d.size() - at);
            const std::string kind = all.substr(at, 4);
            if (kind == "EXIF") {
                const size_t skip = all.compare(at + 8, 6, std::string("Exif\0\0", 6)) ? 8 : 14;
                read_exif(&d[at] + skip, n - std::min(n, skip), &info);
                out += std::string("EXIF\x1A\0\0\0", 8) + turned();
            } else if (kind != "XMP ") {
                out.append(all, at, n);
                if (kind == "VP8X" && n > 8)
                    out[out.size() - n + 8] &= ~4; // the bit of XMP
            }
        }
        for (int k = 0; k < 4; k++)
            out[4 + (size_t)k] = (char)((out.size() - 8) >> (8 * k));
    } else {
        return i.mime != "image/avif"; // the others have no such data, or are written again
    }
    i.data.assign(out.begin(), out.end());
    return true;
}

// Word cannot show WebP, AVIF or TIFF, and browsers cannot show TIFF.
static void convert_images(const Job& job, Doc& doc, Result* result)
{
    Options options;
    for (DocImage& i : doc.images) {
        if (job.cancelled())
            return;
        const bool shown = job.to == Fmt::Docx ? docx_image(i.mime) : i.mime != "image/tiff";
        if (shown && job.options.strip_metadata && !strip_image(i))
            result->note(L"The camera data of some images could not be removed");
        if (shown)
            continue;
        Com<IStream> in = Com<IStream>(), out = Com<IStream>();
        Com<IWICBitmapDecoder> decoder;
        Com<IWICBitmapFrameDecode> frame;
        Picture p;
        UINT w = 0, h = 0;
        std::wstring ignored;
        HGLOBAL memory = nullptr;
        LARGE_INTEGER start{};
        ULARGE_INTEGER size{};
        ULONG n = 0;
        bool ok = i.mime != "image/svg+xml" && wic() && SUCCEEDED(CreateStreamOnHGlobal(nullptr, TRUE, in.put())) && SUCCEEDED(in->Write(i.data.data(), (ULONG)i.data.size(), &n)) && SUCCEEDED(in->Seek(start, STREAM_SEEK_SET, nullptr)) &&
                  SUCCEEDED(wic()->CreateDecoderFromStream(in.get(), nullptr, WICDecodeMetadataCacheOnDemand, decoder.put())) && SUCCEEDED(decoder->GetFrame(0, frame.put())) && SUCCEEDED(frame->GetSize(&w, &h)) && w && h && (uint64_t)w * h < 100000000;
        if (ok) {
            StopPixels pixels(frame.get(), job);
            p.pixels = to_format(&pixels, GUID_WICPixelFormat32bppBGRA);
            p.width = (int)w;
            p.height = (int)h;
            p.alpha = true;
            ok = p.pixels && SUCCEEDED(CreateStreamOnHGlobal(nullptr, TRUE, out.put())) && encode_picture(p, Fmt::Png, options, out.get(), &ignored) && SUCCEEDED(out->Seek(start, STREAM_SEEK_CUR, &size)) && SUCCEEDED(GetHGlobalFromStream(out.get(), &memory));
            p = Picture(); // it uses pixels
        }
        if (!ok) {
            result->note(job.to == Fmt::Docx ? L"Some images cannot go in a Word document (SVG and others). Their description is in their place" : L"Some images are damaged TIFF files, that browsers do not show");
            continue;
        }
        const uint8_t* d = (const uint8_t*)GlobalLock(memory);
        i.data.assign(d, d + size.QuadPart);
        GlobalUnlock(memory);
        i.mime = "image/png";
    }
}

static bool has_image(const Doc& doc)
{
    for (const Block& b : doc.blocks) {
        for (const Span& s : b.spans)
            if (s.image >= 0)
                return true;
        for (const auto& row : b.rows)
            for (const TableCell& c : row)
                for (const Span& s : c.spans)
                    if (s.image >= 0)
                        return true;
    }
    return false;
}

static bool has_merged(const Doc& doc)
{
    for (const Block& b : doc.blocks)
        for (const auto& row : b.rows)
            for (const TableCell& c : row)
                if (c.colspan > 1 || c.rowspan > 1)
                    return true;
    return false;
}

static bool save_pdf(const Job& job, const Doc& doc, Result* result)
{
    OutputFile f;
    if (!f.open(job, &result->error))
        return false;
    std::vector<std::wstring> notes;
    if (!write_doc_pdf(job, doc, [&f](const uint8_t* d, size_t n) { return f.write(d, n); }, &notes, &result->error))
        return false;
    for (const std::wstring& n : notes)
        result->note(n);
    return f.commit(result);
}

// Windows draws PDF files only from the disk, so there is one for a moment.
static void save_images(const Job& job, const Doc& doc, Result* result)
{
    std::vector<std::wstring> notes;
    OutputFile f; // never committed, so it always disappears
    if (!f.open(job.output_dir, file_stem(job.input), L"pdf", &result->error, false))
        return;
    const HANDLE h = CreateFileW(long_path(f.temp_path()).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        result->error = last_error_text();
        return;
    }
    DWORD done = 0; // in pieces smaller than 4 GB, because each one is an object of the PDF
    uint64_t all = 0;
    const bool ok = write_doc_pdf(job, doc, [&](const uint8_t* d, size_t n) { return (all += n) < kMostWritten && WriteFile(h, d, (DWORD)n, &done, nullptr) && done == n; }, &notes, &result->error);
    CloseHandle(h);
    for (const std::wstring& n : notes)
        result->note(n);
    if (ok)
        render_pdf(job, f.temp_path(), result);
    else if (all >= kMostWritten)
        result->error = L"The pages of the document have more than 768 MB. Split the document and try again";
}

static void write_document(const Job& job, Doc& doc, Result* result)
{
    for (const std::wstring& n : doc.notes)
        result->note(n);
    if (doc.title.empty())
        for (const Block& b : doc.blocks)
            if (b.kind == BlockKind::Heading && !b.spans.empty()) {
                doc.title = plain_text(b.spans);
                std::replace(doc.title.begin(), doc.title.end(), '\n', ' ');
                break;
            }
    if (doc.title.empty())
        doc.title = narrow(file_stem(job.input));
    if (job.to == Fmt::Docx || job.to == Fmt::Html || job.to == Fmt::Md)
        convert_images(job, doc, result);
    if (job.cancelled()) // some images are missing
        return;
    const Stop stop = [&job] { return job.cancelled(); };
    switch (job.to) {
    case Fmt::Pdf: save_pdf(job, doc, result); return;
    case Fmt::Png:
    case Fmt::Jpg:
    case Fmt::Webp: save_images(job, doc, result); return;
    case Fmt::Docx: {
        OutputFile f;
        if (!f.open(job, &result->error))
            return;
        ZipWriter zip([&f](const uint8_t* d, size_t n) { return f.write(d, n); }, [&f](uint64_t at, const void* d, size_t n) { return f.write_at(at, d, n); });
        if (write_docx(doc, job.options.letter, zip, stop, &result->notes))
            f.commit(result);
        else if (!job.cancelled())
            result->error = last_error_text();
        return;
    }
    case Fmt::Md:
    case Fmt::Txt:
        if (has_merged(doc))
            result->note(L"Merged cells were separated. Their text is in the first one");
        if (job.to == Fmt::Txt && has_image(doc))
            result->note(L"Images were left out. Their description is in their place");
        break;
    default: break;
    }
    OutputFile f;
    if (!f.open(job, &result->error))
        return;
    uint64_t all = 0;
    const TextSink sink = [&](const std::string& s) { return (all += s.size()) <= kMostWritten && f.write(s.data(), s.size()); };
    const std::string rest = (job.to == Fmt::Html ? write_html : job.to == Fmt::Md ? write_markdown : write_plain)(doc, stop, &result->notes, sink);
    if (job.cancelled())
        return;
    if (sink(rest))
        f.commit(result);
    else
        result->error = all > kMostWritten ? L"The result would have more than 768 MB. Split the document and try again" : last_error_text();
}

void save_document(const Job& job, Doc& doc, Result* result)
{
    finish_doc(doc);
    write_document(job, doc, result);
}

Result engine_document(const Job& job)
{
    Doc doc;
    Result r;
    if (!read_document(job, &doc, &r.error))
        return r;
    if (job.cancelled())
        return stopped();
    job.report(0.5);
    if (format_info(job.to).family == Family::Sheet)
        return save_page_tables(job, doc);
    write_document(job, doc, &r); // the readers did finish_doc
    return r;
}
