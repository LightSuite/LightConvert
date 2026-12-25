#include <algorithm>

#include "csv.h"
#include "document_io.h"
#include "engines.h"
#include "files.h"
#include "json.h"
#include "table_io.h"
#include "table_text.h"
#include "xlsx.h"

// A document needs much more memory for each cell, and its own copy of the text.
static const size_t kDocCells = 1000000, kDocText = 64 << 20;

static bool one_of(Fmt f, std::initializer_list<Fmt> list)
{
    for (const Fmt x : list)
        if (x == f)
            return true;
    return false;
}

static TableStep part_of(const Job& job, double from, double to)
{
    return [&job, from, to](double done) {
        job.report(from + (to - from) * done);
        return !job.cancelled();
    };
}

Result engine_table(const Job& job)
{
    Result result;
    Table table;
    const TableStep step = part_of(job, 0, 0.4);
    bool ok;
    if (job.from == Fmt::Xlsx) {
        InputFile file;
        ZipReader zip;
        if (!file.open(job.input, &result.error))
            return result;
        uint8_t head[4] = {};
        file.read_at(0, head, 4);
        if (head[0] == 0xD0 && head[1] == 0xCF && head[2] == 0x11 && head[3] == 0xE0)
            return fail(L"This workbook has a password or is an old XLS. Save it in Excel as XLSX, without a password, and try again");
        const ZipStatus status = zip.open([&file](uint64_t at, void* to, size_t n) { return file.read_at(at, to, n); }, file.size());
        if (status != ZipStatus::Ok)
            return fail(zip_error(status));
        ok = read_xlsx(table, zip, !one_of(job.to, {Fmt::Json, Fmt::Ndjson}), step, &result.error);
    } else {
        Buffer data;
        if (!read_file(job.input, &data, &result.error))
            return result;
        bool damaged = false;
        std::string text = decode_text(data.data.get(), data.size, job.options.encoding, nullptr, false, &damaged);
        data = Buffer();
        if (text.size() > UINT32_MAX) // the most that a cell can have
            return fail(L"The file is too big");
        if (damaged)
            table.notes.push_back(kDamagedText);
        const bool json = one_of(job.from, {Fmt::Json, Fmt::Ndjson});
        if (json && one_of(job.to, {Fmt::Json, Fmt::Ndjson})) {
            OutputFile file;
            if (!file.open(job, &result.error))
                return result;
            // A write that failed says why in commit().
            if (rewrite_json(std::move(text), job.from == Fmt::Ndjson, job.to == Fmt::Ndjson, [&file](const uint8_t* d, size_t n) { return file.write(d, n); }, part_of(job, 0, 1), &result.error) || !file.write("", 0))
                file.commit(&result);
            result.notes = std::move(table.notes);
            return result;
        }
        if (json)
            ok = read_json(table, std::move(text), job.from == Fmt::Ndjson, step, &result.error);
        else
            ok = read_csv(table, std::move(text), job.options.delimiter, job.from == Fmt::Tsv, step, &result.error);
    }
    if (!ok)
        return result;
    save_table(job, table, &result);
    return result;
}

// ---- Output ----

// The key that Windows uses to sort a name, without looking at case.
static std::string fold_name(const std::string& name)
{
    const std::wstring s = widen(name);
    const DWORD how = LCMAP_SORTKEY | NORM_IGNORECASE | NORM_LINGUISTIC_CASING;
    const int size = LCMapStringEx(LOCALE_NAME_INVARIANT, how, s.data(), (int)s.size(), nullptr, 0, nullptr, nullptr, 0);
    std::string key((size_t)size, 0);
    if (size)
        LCMapStringEx(LOCALE_NAME_INVARIANT, how, s.data(), (int)s.size(), (LPWSTR)&key[0], size, nullptr, nullptr, 0);
    return key;
}

static std::wstring name_for_file(const std::string& name)
{
    std::wstring s = widen(name);
    for (wchar_t& c : s)
        // Some characters change the order of what is read: "a<U+202E>gpj.exe" would show as "aexe.jpg".
        if (c < 32 || wcschr(L"<>:\"/\\|?*", c) || (c >= 0x7F && c < 0xA0) || c == 0x61C || c == 0x200E || c == 0x200F || (c >= 0x2028 && c < 0x202F) || (c >= 0x2066 && c < 0x206A))
            c = L'_';
    while (!s.empty() && (s.back() == L'.' || s.back() == L' '))
        s.pop_back();
    return s;
}

static Doc make_doc(const Table& table, const TablePlans& plans, const std::string& title)
{
    Doc doc;
    doc.title = title;
    for (size_t t = 0; t < table.sheets.size(); t++) {
        const Sheet& s = table.sheets[t];
        if (table.sheets.size() > 1) {
            Block h;
            h.kind = BlockKind::Heading;
            h.level = 2;
            h.spans.emplace_back();
            h.spans.back().text = one_line(s.name);
            doc.blocks.push_back(std::move(h));
        }
        doc.blocks.emplace_back();
        Block& b = doc.blocks.back();
        b.kind = BlockKind::Table;
        b.header = s.header;
        b.rows.resize(s.rows());
        for (size_t r = 0; r < s.rows(); r++) {
            b.rows[r].resize(plans[t].size());
            for (size_t i = 0; i < plans[t].size(); i++) {
                TableCell& cell = b.rows[r][i];
                cell.align = plans[t][i].right ? 2 : 0;
                if (i < s.row_size(r) && s.row(r)[i].size) {
                    cell.spans.emplace_back();
                    cell.spans.back().text = s.row(r)[i].str();
                }
            }
        }
    }
    return doc;
}

void save_table(const Job& job, Table& table, Result* result)
{
    result->ok = false;
    const TableStep step = part_of(job, 0.45, 1);
    table.sheets.erase(std::remove_if(table.sheets.begin(), table.sheets.end(), [](const Sheet& s) { return !s.columns(); }), table.sheets.end());
    if (table.sheets.empty()) {
        result->error = L"The file has no data";
        return;
    }
    const std::string stem = narrow(file_stem(job.input));
    TablePlans plans;
    std::vector<std::wstring> notes = std::move(table.notes);
    size_t cells = 0;
    for (Sheet& s : table.sheets) {
        if (s.name.empty())
            s.name = stem;
        if (one_of(job.from, {Fmt::Csv, Fmt::Tsv}))
            s.header = guess_header(s);
        // JSON and XLSX already say what is a number. Their texts can only be dates.
        const bool loose = !one_of(job.from, {Fmt::Xlsx, Fmt::Json, Fmt::Ndjson});
        const bool json = one_of(job.to, {Fmt::Json, Fmt::Ndjson});
        unsigned find = 0;
        if (job.options.detect_types && loose)
            find |= kFindNumbers;
        if (job.options.detect_types && job.to == Fmt::Xlsx)
            find |= kFindDates;
        if (job.options.date_order != DateOrder::Mdy)
            find |= kDayFirst;
        if (job.options.date_order != DateOrder::Dmy)
            find |= kMonthFirst;
        plans.push_back(plan_columns(s, find, job.to == Fmt::Xlsx || json ? &notes : nullptr));
        // A cell in a far corner makes a sheet with millions of cells that are not there.
        const size_t all = s.rows() * plans.back().size();
        if (too_sparse(all, s.cells.size()) && job.to != Fmt::Xlsx) {
            result->error = job.from == Fmt::Xlsx ? L"The cells of this workbook are too far from each other: some are in far rows or columns. Delete them in Excel and try again" : L"The cells of this table are too far from each other for this format. Convert it to XLSX";
            return;
        }
        cells += all;
        if (job.cancelled())
            return;
    }
    job.report(0.45);

    const auto finish = [&] {
        for (const std::wstring& n : notes)
            result->note(n);
    };
    if (job.to == Fmt::Pdf || job.to == Fmt::Docx) {
        size_t text = 0;
        for (const Sheet& s : table.sheets)
            for (const Cell& c : s.cells)
                text += c.size;
        if (cells > kDocCells || text > kDocText) {
            result->error = L"The table is too big for this format: more than 1,000,000 cells or 64 MB of text. Convert it to XLSX or CSV";
            return;
        }
        Doc doc = make_doc(table, plans, stem);
        finish();
        save_document(job, doc, result);
        return;
    }

    const bool one_sheet = one_of(job.to, {Fmt::Csv, Fmt::Tsv, Fmt::Ndjson});
    if (one_sheet) {
        OutputSet set(job);
        std::vector<Sheet> sheets = std::move(table.sheets);
        UniqueNames names(80, fold_name);
        bool formulas = false;
        for (size_t i = 0; i < sheets.size(); i++) {
            const TableStep each = part_of(job, 0.45 + 0.55 * (double)i / (double)sheets.size(), 0.45 + 0.55 * (double)(i + 1) / (double)sheets.size());
            std::wstring path;
            OutputFile file;
            Result one;
            const std::wstring suffix = sheets.size() > 1 ? widen(names.add(narrow(name_for_file(sheets[i].name)))) : L"";
            if (!set.next(suffix, &path, &result->error) || !file.open(file_folder(path), file_stem(path), format_info(job.to).ext, &result->error, true, &job))
                return;
            const ByteSink out = [&file](const uint8_t* d, size_t n) { return file.write(d, n); };
            bool ok;
            if (job.to == Fmt::Ndjson) {
                table.sheets.clear();
                table.sheets.push_back(std::move(sheets[i]));
                ok = write_json(table, {plans[i]}, true, out, each);
            } else {
                // The delimiter of the options is of the CSV that is read, or else of the one that is written.
                const char d = job.to == Fmt::Tsv ? '\t' : job.options.delimiter && job.from != Fmt::Tsv ? job.options.delimiter : ',';
                ok = write_csv(sheets[i], d, out, each, &formulas);
            }
            if (!ok && (job.cancelled() || file.write("", 0))) { // as below
                result->error = L"The table is too big for this format";
                return;
            }
            if (!file.commit(&one)) {
                result->error = one.error;
                return;
            }
        }
        // From one text with separators to another nothing changes: what is a formula now already was one.
        if (formulas && !one_of(job.from, {Fmt::Csv, Fmt::Tsv}))
            notes.push_back(L"Some texts start with = + - or @, and a spreadsheet can take them for formulas when it opens this file");
        finish();
        set.commit(result);
        return;
    }

    OutputFile file;
    if (!file.open(job, &result->error))
        return;
    const ByteSink out = [&file](const uint8_t* d, size_t n) { return file.write(d, n); };
    bool ok = false, joined = false;
    switch (job.to) {
    case Fmt::Xlsx:
        ok = write_xlsx(table, plans, out, [&file](uint64_t at, const void* d, size_t n) { return file.write_at(at, d, n); }, fold_name, step, &notes);
        break;
    case Fmt::Json: ok = write_json(table, plans, false, out, step); break;
    case Fmt::Html: ok = write_table_html(table, plans, stem, out, step); break;
    case Fmt::Md: ok = write_table_markdown(table, plans, out, step); break;
    case Fmt::Txt: ok = write_table_text(table, plans, out, step, &joined); break;
    default:
        result->error = L"A table cannot be written in this format";
        return;
    }
    if (joined)
        notes.push_back(L"The cells with several lines are in one line");
    // A write that failed says why in commit().
    if (!ok && (job.cancelled() || file.write("", 0))) {
        result->error = L"The table is too big for this format";
        return;
    }
    finish();
    file.commit(result);
}
