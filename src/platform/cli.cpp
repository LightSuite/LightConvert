#include "cli.h"

#include <algorithm>
#include <cwchar>

#include "app_version.h"
#include "files.h"
#include "queue.h"
#include "routes.h"

static const wchar_t kHelp[] =
    L"LightConvert " LIGHTCONVERT_VERSION_WIDE L"\n"
    L"Usage: LightConvert.exe --to FORMAT [options] files...\n\n"
    L"  --to FORMAT          png, jpg, pdf, docx, xlsx, mp3, mp4, zip... (see --formats)\n"
    L"  --from FORMAT        when the file is not recognized\n"
    L"  --out FOLDER         default: next to each file\n"
    L"  --jobs N             conversions at the same time\n"
    L"  --quality 30-100     JPEG, WebP (100 loses nothing) and video (default 90)\n"
    L"  --max-side N         longest side of images, in pixels\n"
    L"  --background COLOR   white or black, behind transparent pixels\n"
    L"  --strip              remove the camera data of photos\n"
    L"  --dpi 72-600         PDF and documents to image (default 150)\n"
    L"  --pages 1-3,5        only these pages of a PDF\n"
    L"  --password TEXT      of the PDF\n"
    L"  --delimiter CHAR     of CSV files: \",\" \";\" \"|\" or tab\n"
    L"  --encoding NAME      utf-8, utf-16le, utf-16be or windows-1252\n"
    L"  --dates dmy|mdy      how to read 03/04/2025 when no other date tells\n"
    L"  --text-only          do not turn text into numbers and dates\n"
    L"  --start S, --end S   seconds of audio and video\n"
    L"  --bitrate KBPS, --rate HZ, --channels 1|2\n"
    L"  --height N, --fps N, --mute\n"
    L"  --size MB|whatsapp   the most that an MP4 can weigh\n"
    L"  --letter, --margin MM, --font 10|11|12    text to PDF\n"
    L"  --formats, --version, --help\n\n"
    L"Writes the path of each new file. Never replaces a file.\n"
    L"The size of the result has no limit but the space of the disk: Ctrl+C stops it.\n"
    L"Exit codes: 0 all converted, 1 some file failed, 2 wrong arguments.\n";

// A program with windows has no console of its own: it uses the one that started it.
static void print(DWORD which, const std::wstring& text)
{
    static const bool attached = AttachConsole(ATTACH_PARENT_PROCESS);
    HANDLE h = GetStdHandle(which);
    DWORD mode = 0, done = 0;
    bool opened = false;
    if ((!h || h == INVALID_HANDLE_VALUE) && attached) {
        h = CreateFileW(L"CONOUT$", GENERIC_WRITE | GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        opened = true;
    }
    if (!h || h == INVALID_HANDLE_VALUE)
        return;
    if (GetConsoleMode(h, &mode)) {
        WriteConsoleW(h, text.c_str(), (DWORD)text.size(), &done, nullptr);
    } else {
        const std::string utf8 = narrow(text);
        WriteFile(h, utf8.data(), (DWORD)utf8.size(), &done, nullptr);
    }
    if (opened)
        CloseHandle(h);
}

static int wrong(const std::wstring& what)
{
    print(STD_ERROR_HANDLE, what + L"\nUse --help to see the options.\n");
    return 2;
}

static std::wstring list_formats()
{
    std::wstring out;
    for (int i = 1; i < (int)Fmt::Count; i++) {
        const FormatInfo& f = format_info((Fmt)i);
        out += f.ext;
        out.append(std::max<size_t>(1, 8 - wcslen(f.ext)), L' ');
        for (const Fmt to : route_targets((Fmt)i))
            out += std::wstring(L" ") + format_info(to).ext;
        out += L"\n";
    }
    return out;
}

int run_cli(const std::vector<std::wstring>& args)
{
    const ComThread com; // or COM would end each time that no thread of the queue is left
    Job base;
    std::vector<std::wstring> files;
    int jobs = 0;
    bool timing = false;
    for (size_t i = 0; i < args.size(); i++) {
        const std::wstring& a = args[i];
        if (a == L"--") { // the rest are files, whatever their names are
            files.insert(files.end(), args.begin() + (ptrdiff_t)i + 1, args.end());
            break;
        }
        if (a.compare(0, 2, L"--") != 0) {
            files.push_back(a);
            continue;
        }
        Options& o = base.options;
        if (a == L"--help" || a == L"--version" || a == L"--formats") {
            print(STD_OUTPUT_HANDLE, a == L"--help" ? kHelp : a == L"--version" ? L"LightConvert " LIGHTCONVERT_VERSION_WIDE L"\n" : list_formats());
            return 0;
        }
        const bool flag = a == L"--strip" || a == L"--text-only" || a == L"--mute" || a == L"--letter" || a == L"--timing";
        if (flag) {
            (a == L"--strip" ? o.strip_metadata : a == L"--mute" ? o.mute : a == L"--letter" ? o.letter : timing) |= a != L"--text-only";
            if (a == L"--text-only")
                o.detect_types = false;
            continue;
        }
        if (i + 1 >= args.size())
            return wrong(L"Missing value for " + a);
        const std::wstring& v = args[++i];
        wchar_t* end = nullptr;
        const double number = wcstod(v.c_str(), &end);
        const bool numeric = end != v.c_str() && !*end;
        struct { const wchar_t* name; int* to; int min, max; } ints[] = {
            {L"--quality", &o.quality, 30, 100}, {L"--max-side", &o.max_side, 1, 65535}, {L"--dpi", &o.dpi, 72, 600},      {L"--bitrate", &o.audio_kbps, 8, 512}, {L"--rate", &o.sample_rate, 8000, 192000},
            {L"--channels", &o.channels, 1, 2},  {L"--height", &o.video_height, 16, 4320}, {L"--fps", &o.fps, 1, 240},     {L"--margin", &o.margin_mm, 0, 80},    {L"--font", &o.font_pt, 6, 24},
            {L"--jobs", &jobs, 1, 256}};
        bool known = false;
        for (const auto& n : ints)
            if (a == n.name) {
                if (!numeric || !(number >= n.min && number <= n.max)) // also "nan"
                    return wrong(a + L" must be a number from " + std::to_wstring(n.min) + L" to " + std::to_wstring(n.max));
                *n.to = (int)number;
                known = true;
            }
        if (known)
            continue;
        if (a == L"--to" || a == L"--from") {
            const Fmt f = format_from_name(v);
            if (f == Fmt::None)
                return wrong(L"Unknown format: " + v);
            (a == L"--to" ? base.to : base.from) = f;
        } else if (a == L"--size" && (v == L"whatsapp" || (numeric && number >= 1 && number <= 1e6))) {
            o.size_for = v == L"whatsapp" ? SizeFor::WhatsApp : SizeFor::Chosen;
            o.size_mb = v == L"whatsapp" ? o.size_mb : (int)number;
        } else if (a == L"--out") {
            base.output_dir = v;
        } else if (a == L"--background" && (v == L"white" || v == L"black")) {
            o.black_background = v == L"black";
        } else if (a == L"--pages") {
            o.pages = v;
        } else if (a == L"--password") {
            o.password = v;
        } else if (a == L"--delimiter" && (v.size() == 1 || v == L"tab")) {
            o.delimiter = v == L"tab" ? '\t' : (char)v[0];
        } else if (a == L"--encoding" && (v == L"utf-8" || v == L"utf-16le" || v == L"utf-16be" || v == L"windows-1252")) {
            o.encoding = v == L"utf-8" ? Encoding::Utf8 : v == L"utf-16le" ? Encoding::Utf16Le : v == L"utf-16be" ? Encoding::Utf16Be : Encoding::Windows1252;
        } else if (a == L"--dates" && (v == L"auto" || v == L"dmy" || v == L"mdy")) {
            o.date_order = v == L"auto" ? DateOrder::Auto : v == L"dmy" ? DateOrder::Dmy : DateOrder::Mdy;
        } else if ((a == L"--start" || a == L"--end") && numeric && number >= 0) {
            (a == L"--start" ? o.start : o.end) = number;
        } else {
            return wrong(L"Unknown option or value: " + a + L" " + v);
        }
    }
    if (base.to == Fmt::None)
        return wrong(L"Missing --to");
    if (files.empty())
        return wrong(L"No files to convert");
    if (base.options.end > 0 && base.options.end <= base.options.start)
        return wrong(L"--end must be after --start");
    if (base.options.size_for != SizeFor::Original && base.to != Fmt::Mp4)
        return wrong(L"--size is only for MP4");

    struct Outcome { Result result; ULONGLONG ms = 0; };
    std::vector<Outcome> outcomes(files.size());
    const ULONGLONG start = GetTickCount64();
    {
        Queue queue(jobs);
        for (size_t i = 0; i < files.size(); i++) {
            Job job = base;
            std::wstring full(32768, 0);
            const DWORD n = GetFullPathNameW(files[i].c_str(), (DWORD)full.size(), &full[0], nullptr);
            full.resize(n < full.size() ? n : 0);
            job.input = full;
            if (!file_exists(full)) {
                outcomes[i].result = fail(L"The file does not exist");
                continue;
            }
            if (job.output_dir.empty())
                job.output_dir = file_folder(full);
            if (job.from == Fmt::None)
                job.from = detect_file(full);
            queue.add(std::move(job), 0, [&outcomes, i](Ticket& t, Result& r) {
                outcomes[i].result = std::move(r);
                outcomes[i].ms = t.took;
            });
        }
        queue.wait();
    }
    bool good = true;
    std::wstring out, err;
    for (size_t i = 0; i < files.size(); i++) {
        const Result& r = outcomes[i].result;
        for (const std::wstring& f : r.files)
            out += f + L"\n";
        for (const std::wstring& n : r.notes)
            err += file_name(files[i]) + L": note: " + n + L"\n";
        if (!r.ok) {
            err += file_name(files[i]) + L": " + r.error + L"\n";
            good = false;
        }
        if (timing)
            err += file_name(files[i]) + L": " + std::to_wstring(outcomes[i].ms) + L" ms\n";
    }
    if (timing)
        err += L"total: " + std::to_wstring(GetTickCount64() - start) + L" ms\n";
    if (!out.empty())
        print(STD_OUTPUT_HANDLE, out);
    if (!err.empty())
        print(STD_ERROR_HANDLE, err);
    return good ? 0 : 1;
}
