#include <algorithm>
#include <cstring>

#include "document_io.h"
#include "docx.h"
#include "engines.h"
#include "html.h"
#include "image.h"
#include "markdown.h"
#include "plain.h"
#include "table_io.h"
#include "zip.h"

static const uint64_t kMostText = 256u << 20;   // bytes of a Markdown, HTML or text file
static const uint64_t kMostDocx = 1024u << 20;
static const uint64_t kMostImage = 64u << 20;   // bytes of each image next to the document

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
    if (!name.compare(0, 9, "windows-1") && name != "windows-1252")
        return (UINT)atoi(name.c_str() + 8);
    if (!name.compare(0, 9, "iso-8859-") && name != "iso-8859-1")
        return 28590 + (UINT)atoi(name.c_str() + 9);
    return 0;
}

static std::string decode_page(const Buffer& data, Encoding wanted)
{
    if (wanted != Encoding::Auto)
        return decode_text(data.data.get(), data.size, wanted);
    const uint8_t* d = data.data.get();
    const bool mark = data.size > 2 && ((d[0] == 0xEF && d[1] == 0xBB) || (d[0] == 0xFF && d[1] == 0xFE) || (d[0] == 0xFE && d[1] == 0xFF));
    const std::string name = mark ? "" : html_charset(d, data.size);
    if (name == "iso-8859-1" || name == "windows-1252" || name == "us-ascii" || name == "latin1")
        return decode_text(d, data.size, Encoding::Windows1252);
    if (name == "utf-8" || name == "utf8") {
        // One bad character must not change all the others. But if most are bad, the page says
        // something that is not true.
        bool damaged = false;
        std::string text = decode_text(d, data.size, Encoding::Utf8, nullptr, false, &damaged);
        size_t bad = 0, all = 0;
        for (size_t at = 0; damaged && (at = text.find("\uFFFD", at)) != std::string::npos; at += 3)
            bad++;
        for (const char c : text)
            all += (uint8_t)c >= 0xC0;
        if (bad * 2 <= all)
            return text;
    }
    const UINT page = code_page(name);
    const int n = page && data.size ? MultiByteToWideChar(page, 0, (const char*)d, (int)data.size, nullptr, 0) : 0;
    if (n <= 0)
        return decode_text(d, data.size);
    std::wstring wide((size_t)n, 0);
    MultiByteToWideChar(page, 0, (const char*)d, (int)data.size, &wide[0], n);
    return narrow(wide);
}

static bool read_document(const Job& job, Doc* doc, std::wstring* error)
{
    Buffer data;
    if (!read_file(job.input, &data, error, job.from == Fmt::Docx ? kMostDocx : kMostText))
        return false;
    DocInput in(*doc);
    const std::wstring folder = file_folder(job.input);
    in.stop = [&job] { return job.cancelled(); };
    in.load = [&](const std::string& path, std::vector<uint8_t>* out) { return load_near(folder, path, in.image_room, out); };
    if (job.from == Fmt::Docx) {
        if (!read_docx(data.data.get(), data.size, in, error))
            return false;
    } else {
        const std::string text = job.from == Fmt::Html ? decode_page(data, job.options.encoding) : decode_text(data.data.get(), data.size, job.options.encoding);
        data = Buffer();
        (job.from == Fmt::Html ? read_html : job.from == Fmt::Md ? read_markdown : read_plain)(text, in);
    }
    if (in.too_big)
        *error = L"The document is too big: it has millions of paragraphs, cells or pieces of text. Split it and try again";
    return !in.too_big;
}

// ---- Tables of a page ----

static Result save_page_tables(const Job& job, const Doc& doc)
{
    Table t;
    t.notes = doc.notes;
    bool merged = false;
    for (const Block& b : doc.blocks) {
        if (b.kind != BlockKind::Table)
            continue;
        if (job.cancelled())
            return stopped();
        const Grid g = make_grid(b);
        merged = merged || g.merged;
        t.sheets.emplace_back();
        Sheet& s = t.sheets.back();
        s.name = "Table " + std::to_string(t.sheets.size());
        s.header = b.header;
        for (size_t r = 0; r < g.rows.size(); r++) {
            if (!(r & 1023) && job.cancelled())
                return stopped();
            s.row_start.push_back(s.cells.size());
            for (size_t c = 0; c < g.columns; c++) {
                const GridCell cell = g.at(r, c);
                std::string text = cell.first ? plain_text(cell.cell->spans) : "";
                for (size_t at = 0; (at = text.find("\xC2\xA0", at)) != std::string::npos;)
                    text.replace(at, 2, " ");
                s.cells.push_back(t.make(text.empty() ? CellType::Empty : CellType::Text, text));
            }
        }
    }
    if (t.sheets.empty())
        return fail(L"The page has no tables. Convert it to PDF, Word or text instead");
    if (t.sheets.size() == 1)
        t.sheets[0].name = "Table";
    if (merged)
        t.notes.push_back(L"Merged cells were separated. Their text is in the first one");
    Result r;
    save_table(job, t, &r);
    return r;
}

// ---- Writing ----

// Word cannot show WebP, AVIF or TIFF, and browsers cannot show TIFF.
static void convert_images(const Job& job, Doc& doc, Result* result)
{
    Options options;
    for (DocImage& i : doc.images) {
        if (job.cancelled())
            return;
        if (job.to == Fmt::Docx ? docx_image(i.mime) : i.mime != "image/tiff")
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
            p.pixels = to_format(frame.get(), GUID_WICPixelFormat32bppBGRA);
            p.width = (int)w;
            p.height = (int)h;
            p.alpha = true;
            ok = p.pixels && SUCCEEDED(CreateStreamOnHGlobal(nullptr, TRUE, out.put())) && encode_picture(p, Fmt::Png, options, out.get(), &ignored) && SUCCEEDED(out->Seek(start, STREAM_SEEK_CUR, &size)) && SUCCEEDED(GetHGlobalFromStream(out.get(), &memory));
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
    std::string pdf;
    std::vector<std::wstring> notes;
    if (!write_doc_pdf(job, doc, [&pdf](const uint8_t* d, size_t n) { pdf.append((const char*)d, n); return true; }, &notes, &result->error))
        return;
    for (const std::wstring& n : notes)
        result->note(n);
    OutputFile f; // never committed, so it always disappears
    if (!f.open(job.output_dir, file_stem(job.input), L"pdf", &result->error, false))
        return;
    const HANDLE h = CreateFileW(long_path(f.temp_path()).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY, nullptr);
    bool ok = h != INVALID_HANDLE_VALUE;
    for (size_t at = 0; ok && at < pdf.size();) {
        DWORD n = 0;
        ok = WriteFile(h, pdf.data() + at, (DWORD)std::min<size_t>(pdf.size() - at, 1u << 28), &n, nullptr) && n;
        at += n;
    }
    if (!ok)
        result->error = last_error_text();
    if (h != INVALID_HANDLE_VALUE)
        CloseHandle(h);
    pdf = std::string();
    if (ok)
        render_pdf(job, f.temp_path(), result);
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
    if (job.cancelled())
        return;
    if (job.to == Fmt::Docx || job.to == Fmt::Html || job.to == Fmt::Md)
        convert_images(job, doc, result);
    const Stop stop = [&job] { return job.cancelled(); };
    switch (job.to) {
    case Fmt::Pdf: save_pdf(job, doc, result); return;
    case Fmt::Png:
    case Fmt::Jpg: save_images(job, doc, result); return;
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
    const std::string out = job.to == Fmt::Html ? write_html(doc, stop, &result->notes) : job.to == Fmt::Md ? write_markdown(doc, stop, &result->notes) : write_plain(doc, stop);
    if (!job.cancelled())
        save_file(job, out.data(), out.size(), result);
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
