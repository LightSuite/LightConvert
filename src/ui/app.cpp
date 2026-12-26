#include "app.h"

#include <shlobj.h>
#include <shobjidl.h>
#include <shlwapi.h>

#include <algorithm>

#include "app_version.h"
#include "routes.h"

static const uint64_t kAutomaticLimit = 25u << 20;
static const uint64_t kAutomaticResult = 512u << 20;
static const size_t kMostFiles = 5000;

bool same_options(const Options& a, const Options& b)
{
    return a.quality == b.quality && a.max_side == b.max_side && a.black_background == b.black_background && a.strip_metadata == b.strip_metadata && a.dpi == b.dpi && a.pages == b.pages &&
           a.password == b.password && a.delimiter == b.delimiter && a.encoding == b.encoding && a.detect_types == b.detect_types && a.date_order == b.date_order && a.audio_kbps == b.audio_kbps &&
           a.sample_rate == b.sample_rate && a.channels == b.channels && a.start == b.start && a.end == b.end && a.video_height == b.video_height && a.fps == b.fps && a.size_for == b.size_for && a.size_mb == b.size_mb && a.mute == b.mute &&
           a.letter == b.letter && a.margin_mm == b.margin_mm && a.font_pt == b.font_pt;
}

App::App(HWND window) : window_(window), queue_(new Queue)
{
    settings = load_settings();
    theme = load_theme(settings.theme);
    wchar_t temp[MAX_PATH + 1];
    GetTempPathW(MAX_PATH, temp);
    temp_ = std::wstring(temp) + L"LightConvert\\" + std::to_wstring(GetCurrentProcessId());

    // What a session that ended badly left behind.
    const std::wstring all = file_folder(temp_);
    task([all] {
        WIN32_FIND_DATAW fd;
        const HANDLE h = FindFirstFileW((all + L"\\*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE)
            return;
        do {
            const DWORD pid = wcstoul(fd.cFileName, nullptr, 10);
            if (!pid || pid == GetCurrentProcessId())
                continue;
            const HANDLE p = OpenProcess(SYNCHRONIZE, FALSE, pid);
            if (p)
                CloseHandle(p);
            else if (GetLastError() == ERROR_INVALID_PARAMETER) // there is no such process
                remove_folder(all + L"\\" + fd.cFileName);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    });
}

App::~App()
{
    for (Source& s : sources_)
        for (Card& c : s.cards)
            if (c.ticket)
                c.ticket->stop = true;
    closing_ = true;
    while (saves_) // a file that is being saved must not be cut
        Sleep(5);
    // Some parts of Windows cannot be stopped, and nobody should keep working without a window.
    const ULONGLONG start = GetTickCount64();
    bool ended = queue_->close(3000);
    while (tasks_ && GetTickCount64() - start < 3000)
        Sleep(5);
    ended = ended && !tasks_;
    if (!ended) {
        remove_folder(temp_); // what is still open goes the next time
        save_settings(settings);
        TerminateProcess(GetCurrentProcess(), 0);
    }
    queue_.reset();
    MSG msg;
    while (PeekMessageW(&msg, window_, WM_APP_TASK, WM_APP_TASK, PM_REMOVE))
        delete reinterpret_cast<std::function<void()>*>(msg.lParam);
    remove_folder(temp_);
    save_settings(settings);
}

void App::apply_theme()
{
    theme = load_theme(settings.theme);
    apply_window_theme(window_, theme);
    repaint();
}

struct TaskCall {
    std::function<void()> work;
    std::atomic<int>* count;
};

static void CALLBACK run_task(PTP_CALLBACK_INSTANCE instance, void* context)
{
    CallbackMayRunLong(instance);
    const std::unique_ptr<TaskCall> call(static_cast<TaskCall*>(context));
    {
        const ComThread com;
        try {
            call->work();
        } catch (const std::exception&) { // there is no memory, and the rest can go on
        }
        call->work = nullptr;
    }
    --*call->count;
}

void App::task(std::function<void()> work)
{
    ++tasks_;
    TaskCall* call = new TaskCall{std::move(work), &tasks_};
    if (!TrySubmitThreadpoolCallback(run_task, call, nullptr)) {
        call->work();
        delete call;
        --tasks_;
    }
}

void App::post(std::function<void()> work)
{
    auto* p = new std::function<void()>(std::move(work));
    if (!PostMessageW(window_, WM_APP_TASK, 0, reinterpret_cast<LPARAM>(p)))
        delete p;
}

void App::run_posted(void* work)
{
    const std::unique_ptr<std::function<void()>> f(static_cast<std::function<void()>*>(work));
    (*f)();
    repaint();
}

Source* App::source(uint32_t id)
{
    for (Source& s : sources_)
        if (s.id == id)
            return &s;
    return nullptr;
}

Card* App::card(uint32_t source_id, uint32_t id)
{
    Source* s = source(source_id);
    if (s)
        for (Card& c : s->cards)
            if (c.id == id)
                return &c;
    return nullptr;
}

bool App::busy() const
{
    for (const Source& s : sources_)
        for (const Card& c : s.cards)
            if (c.state == Card::Working || c.saving)
                return true;
    return adding_ > 0;
}

std::wstring App::new_folder()
{
    return temp_ + L"\\" + std::to_wstring(next_id_++);
}

// ---- Files ----

static void list_files(const std::wstring& path, std::vector<std::wstring>& out, int level)
{
    const DWORD a = GetFileAttributesW(long_path(path).c_str());
    if (a == INVALID_FILE_ATTRIBUTES)
        return;
    if (!(a & FILE_ATTRIBUTE_DIRECTORY)) {
        out.push_back(path);
        return;
    }
    const size_t first = out.size();
    WIN32_FIND_DATAW fd;
    const HANDLE h = FindFirstFileExW(long_path(path + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0);
    if (h == INVALID_HANDLE_VALUE)
        return;
    do {
        const std::wstring name = fd.cFileName;
        if (name == L"." || name == L".." || (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_REPARSE_POINT)))
            continue;
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
            out.push_back(path + L"\\" + name);
        else if (level < 8)
            list_files(path + L"\\" + name, out, level + 1);
    } while (out.size() <= kMostFiles && FindNextFileW(h, &fd));
    FindClose(h);
    // "2" before "10", like Explorer.
    std::sort(out.begin() + (ptrdiff_t)first, out.end(), [](const std::wstring& a, const std::wstring& b) { return StrCmpLogicalW(a.c_str(), b.c_str()) < 0; });
}

void App::add_paths(std::vector<std::wstring> paths)
{
    if (paths.empty())
        return;
    adding_++;
    task([this, paths] {
        std::vector<std::wstring> files;
        for (const std::wstring& p : paths) {
            std::wstring full(32768, 0);
            const DWORD n = GetFullPathNameW(p.c_str(), (DWORD)full.size(), &full[0], nullptr);
            full.resize(n < full.size() ? n : 0);
            list_files(full, files, 0);
        }
        const bool too_many = files.size() > kMostFiles;
        if (too_many)
            files.resize(kMostFiles);
        std::vector<Source> found;
        for (size_t i = 0; i < files.size(); i++) {
            Source s;
            s.path = files[i];
            s.format = detect_file(s.path);
            s.size = (uint64_t)std::max<int64_t>(0, file_size(s.path));
            found.push_back(std::move(s));
            if (found.size() == 100 || i + 1 == files.size()) {
                post([this, found] {
                    const bool first = sources_.empty();
                    uint32_t added = 0;
                    for (Source s : found) {
                        bool known = false;
                        for (const Source& o : sources_)
                            known = known || !lstrcmpiW(o.path.c_str(), s.path.c_str());
                        if (known)
                            continue;
                        const uint32_t id = s.id = next_id_++;
                        if (format_info(s.format).family == Family::Image && s.format != Fmt::Svg)
                            thumbs_.push_back(id);
                        sources_.push_back(std::move(s));
                        added = added ? added : id;
                    }
                    next_thumbs();
                    if (!added)
                        return;
                    if (first)
                        select(sources_.size() > 1 ? 0 : added);
                    else if (selected_ && found.size() == 1)
                        select(added);
                });
                found.clear();
            }
        }
        post([this, too_many] {
            adding_--;
            too_many_ = too_many_ || too_many;
        });
    });
}

// A few at a time, because each one has to decode its picture. The ones that the user removes
// while they wait are not made.
void App::next_thumbs()
{
    const int size = MulDiv(40, (int)GetDpiForWindow(window_), 96);
    size_t used = 0;
    for (; used < thumbs_.size() && thumbs_running_ < 6; used++) {
        const uint32_t id = thumbs_[used];
        const Source* s = source(id);
        if (!s)
            continue;
        const std::wstring path = s->path;
        const Fmt format = s->format;
        thumbs_running_++;
        task([this, id, path, format, size] {
            const std::shared_ptr<Preview> p = make_preview(path, format, size, size, L"", &closing_);
            post([this, id, p] {
                thumbs_running_--;
                if (Source* s = source(id))
                    s->thumb = p;
                next_thumbs();
            });
        });
    }
    thumbs_.erase(thumbs_.begin(), thumbs_.begin() + (ptrdiff_t)used);
}

void App::choose_files()
{
    Com<IFileOpenDialog> d;
    Com<IShellItemArray> items;
    DWORD n = 0;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, __uuidof(IFileOpenDialog), d.put_void())))
        return;
    d->SetOptions(FOS_ALLOWMULTISELECT | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST);
    if (FAILED(d->Show(window_)) || FAILED(d->GetResults(items.put())) || FAILED(items->GetCount(&n)))
        return;
    std::vector<std::wstring> paths;
    for (DWORD i = 0; i < n; i++) {
        Com<IShellItem> item;
        wchar_t* path = nullptr;
        if (SUCCEEDED(items->GetItemAt(i, item.put())) && SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)))
            paths.push_back(path);
        CoTaskMemFree(path);
    }
    add_paths(std::move(paths));
}

void App::select(uint32_t id)
{
    // Pictures of files that are not on the screen only take memory.
    if (Source* old = source(selected_))
        if (id != selected_)
            for (Card& c : old->cards) {
                c.preview.reset();
                c.big.reset();
                c.preview_asked = c.big_asked = false;
            }
    selected_ = id;
    detail_ = 0;
    page_scroll_ = 0;
    filter_.clear();
    if (Source* s = source(id))
        suggest(*s);
}

void App::drop_temp(Card& c)
{
    if (c.ticket) {
        const std::shared_ptr<Ticket> t = c.ticket;
        c.ticket.reset();
        queue_->cancel(t);
    }
    if (!c.folder.empty() && !c.saving) {
        const std::wstring folder = c.folder;
        task([folder] { remove_folder(folder); });
    }
    c.folder.clear();
    c.result = Result();
    c.preview.reset();
    c.big.reset();
    c.preview_asked = c.big_asked = c.saved = c.save_next = false;
    c.save_error.clear();
}

void App::remove(uint32_t id)
{
    for (size_t i = 0; i < sources_.size(); i++) {
        if (sources_[i].id != id)
            continue;
        for (Card& c : sources_[i].cards)
            drop_temp(c);
        sources_.erase(sources_.begin() + (ptrdiff_t)i);
        if (selected_ == id)
            select(sources_.empty() ? 0 : sources_[std::min(i, sources_.size() - 1)].id);
        else if (sources_.size() == 1)
            select(sources_[0].id);
        return;
    }
}

void App::clear()
{
    for (Source& s : sources_)
        for (Card& c : s.cards)
            drop_temp(c);
    sources_.clear();
    too_many_ = false;
    batch_to_ = Fmt::None;
    select(0);
}

void App::set_format(uint32_t id, Fmt format)
{
    Source* s = source(id);
    if (!s || s->format == format)
        return;
    for (Card& c : s->cards)
        drop_temp(c);
    s->cards.clear();
    s->failed.clear();
    s->format = format;
    s->suggested = false;
    detail_ = 0;
    suggest(*s);
}

// ---- Conversions ----

Card& App::add_card(Source& s, Fmt to, bool automatic)
{
    Card c;
    c.id = next_id_++;
    c.to = to;
    c.automatic = automatic;
    s.cards.push_back(std::move(c));
    return s.cards.back();
}

void App::suggest(Source& s)
{
    if (s.suggested)
        return;
    s.suggested = true;
    for (const Fmt to : suggested_targets(s.format)) {
        bool have = false;
        for (const Card& c : s.cards)
            have = have || c.to == to;
        if (have)
            continue;
        Card& c = add_card(s, to, true);
        if (s.size < kAutomaticLimit && !find_route(s.format, to).heavy)
            start(s, c);
    }
}

void App::open_card(uint32_t source_id, Fmt to)
{
    Source* s = source(source_id);
    if (!s)
        return;
    Card* c = nullptr;
    for (Card& have : s->cards)
        if (have.to == to)
            c = &have;
    if (!c)
        c = &add_card(*s, to, false);
    if (c->state == Card::Idle || c->state == Card::Failed)
        start(*s, *c);
    detail_ = c->id;
    page_scroll_ = 0;
    want_focus_ = control_id("back");
}

void App::start(Source& s, Card& c)
{
    drop_temp(c);
    c.folder = new_folder();
    c.state = Card::Working;
    Job job;
    job.input = s.path;
    job.output_dir = c.folder;
    job.from = s.format;
    job.to = c.to;
    job.options = c.used = c.options;
    job.most_output = c.automatic ? kAutomaticResult : 0;
    const std::wstring folder = c.folder;
    const uint32_t source_id = s.id, card_id = c.id, run = c.run = next_id_++;
    // What the user asked for goes before the suggestions.
    c.ticket = queue_->add(std::move(job), c.automatic ? 0 : 1, [this, source_id, card_id, run, folder](Ticket& t, Result& r) {
        if (t.stop) { // nobody wants it, and it could have been writing until now
            remove_folder(folder);
            return;
        }
        uint64_t size = 0;
        for (const std::wstring& f : r.files)
            size += (uint64_t)std::max<int64_t>(0, file_size(f));
        const Result result = std::move(r);
        post([this, source_id, card_id, run, result, size] {
            Card* c = card(source_id, card_id);
            if (c && c->ticket && c->run == run) // it could have started again
                finished(source_id, card_id, result, size);
        });
    });
}

void App::stop(Card& c)
{
    drop_temp(c);
    c.state = Card::Idle;
    c.automatic = false;
}

void App::finished(uint32_t source_id, uint32_t card_id, Result result, uint64_t size)
{
    Source* s = source(source_id);
    Card* c = card(source_id, card_id);
    c->ticket.reset();
    if (result.too_big) { // it waits for the user, like the ones of a big file
        stop(*c);
        return;
    }
    c->size = size;
    c->state = result.ok ? Card::Done : Card::Failed;
    c->result = std::move(result);
    if (c->state == Card::Done && c->save_next) {
        c->save_next = false;
        save(source_id, card_id, c->save_folder, c->save_stem);
    }
    if (c->state != Card::Failed || !c->automatic || detail_ == c->id)
        return;
    // Another suggestion takes its place, if there is any left.
    s->failed.push_back(c->to);
    for (const Fmt to : route_targets(s->format)) {
        bool used = std::find(s->failed.begin(), s->failed.end(), to) != s->failed.end();
        for (const Card& k : s->cards)
            used = used || k.to == to;
        if (used)
            continue;
        c->to = to;
        c->options = Options();
        c->state = Card::Idle;
        if (s->size < kAutomaticLimit && !find_route(s->format, to).heavy)
            start(*s, *c);
        return;
    }
}

void App::start_batch(Fmt to)
{
    batch_to_ = to;
    batch_used_ = batch_options_;
    page_scroll_ = 0;
    if (to == Fmt::None)
        return;
    for (Source& s : sources_) {
        if (find_route(s.format, to).engine == Engine::None)
            continue;
        Card* c = nullptr;
        for (Card& have : s.cards)
            if (have.to == to)
                c = &have;
        if (!c)
            c = &add_card(s, to, false);
        c->options = batch_options_;
        c->automatic = false;
        start(s, *c);
    }
}

// ---- Saving ----

void App::save(uint32_t source_id, uint32_t card_id, std::wstring folder, std::wstring stem)
{
    Source* s = source(source_id);
    Card* c = card(source_id, card_id);
    if (!c || c->state != Card::Done || c->saving)
        return;
    if (is_old(*c)) {
        // What is saved is what the options say now.
        c->automatic = false;
        start(*s, *c);
        c->save_next = true;
        c->save_folder = folder;
        c->save_stem = stem;
        return;
    }
    if (folder.empty())
        folder = settings.save_to.empty() ? file_folder(s->path) : settings.save_to;
    if (stem.empty())
        stem = file_stem(s->path);
    c->saving = true;
    c->save_error.clear();
    std::vector<std::wstring> files = c->result.files;
    const bool copy = c->saved;
    const uint32_t run = c->run;
    const std::wstring temp = copy ? new_folder() : L"";
    ++saves_;
    task([this, source_id, card_id, run, files, folder, stem, copy, temp]() mutable {
        std::wstring error;
        bool good = true;
        if (copy) {
            // The user already has the first one: this is another.
            good = make_folder(temp);
            for (std::wstring& f : files) {
                const std::wstring to = temp + L"\\" + file_name(f);
                good = good && CopyFileW(long_path(f).c_str(), long_path(to).c_str(), TRUE);
                f = to;
            }
            if (!good)
                error = last_error_text();
        }
        good = good && place_result(&files, folder, stem, &error);
        if (copy)
            remove_folder(temp);
        --saves_;
        post([this, source_id, card_id, run, files, error, good] {
            Card* c = card(source_id, card_id);
            if (!c)
                return;
            c->saving = false;
            if (c->run != run) // it was converted again: this one is not saved
                return;
            c->save_error = error;
            if (good) {
                c->saved = true;
                c->result.files = files;
            }
        });
    });
}

static std::wstring ask_folder(HWND owner, const wchar_t* title)
{
    Com<IFileOpenDialog> d;
    Com<IShellItem> item;
    wchar_t* path = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, __uuidof(IFileOpenDialog), d.put_void())))
        return L"";
    d->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    d->SetTitle(title);
    std::wstring out;
    if (SUCCEEDED(d->Show(owner)) && SUCCEEDED(d->GetResult(item.put())) && SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)))
        out = path;
    CoTaskMemFree(path);
    return out;
}

void App::save_as(uint32_t source_id, uint32_t card_id)
{
    Source* s = source(source_id);
    Card* c = card(source_id, card_id);
    if (!c || c->state != Card::Done)
        return;
    if (c->result.files.size() > 1) {
        const std::wstring folder = ask_folder(window_, L"Save the folder in");
        if (!folder.empty())
            save(source_id, card_id, folder, L"");
        return;
    }
    Com<IFileSaveDialog> d;
    Com<IShellItem> item;
    wchar_t* path = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, __uuidof(IFileSaveDialog), d.put_void())))
        return;
    const FormatInfo& f = format_info(c->to);
    const std::wstring pattern = std::wstring(L"*.") + f.ext, name = file_stem(s->path) + L"." + f.ext;
    const COMDLG_FILTERSPEC spec{f.name, pattern.c_str()};
    d->SetFileTypes(1, &spec);
    d->SetFileName(name.c_str());
    d->SetDefaultExtension(f.ext);
    d->SetOptions(FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST); // an existing file is never replaced
    if (SUCCEEDED(d->Show(window_)) && SUCCEEDED(d->GetResult(item.put())) && SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)))
        save(source_id, card_id, file_folder(path), file_stem(path));
    CoTaskMemFree(path);
}

void App::save_batch(bool ask)
{
    const std::wstring folder = ask ? ask_folder(window_, L"Save all the files in") : L"";
    if (ask && folder.empty())
        return;
    const bool again = !same_options(batch_options_, batch_used_);
    if (again)
        start_batch(batch_to_);
    for (Source& s : sources_)
        for (Card& c : s.cards) {
            if (c.to != batch_to_)
                continue;
            if (again && c.state == Card::Working) {
                c.save_next = true;
                c.save_folder = folder;
                c.save_stem.clear();
            } else if (c.state == Card::Done && !c.saved) {
                save(s.id, c.id, folder, L"");
            }
        }
}

void App::show_in_folder(const std::wstring& path)
{
    task([path] {
        PIDLIST_ABSOLUTE item = ILCreateFromPathW(path.c_str());
        if (item) {
            SHOpenFolderAndSelectItems(item, 0, nullptr, 0);
            ILFree(item);
        }
    });
}

// ---- Keyboard, wheel and menu ----

void App::wheel(POINT at, int delta)
{
    if (PtInRect(&side_view_, at))
        side_scroll_ = std::max(0, std::min(side_max_, side_scroll_ - MulDiv(delta, MulDiv(56, (int)GetDpiForWindow(window_), 96), WHEEL_DELTA)));
    else
        page_scroll_ = std::max(0, std::min(page_max_, page_scroll_ - MulDiv(delta, page_step_, WHEEL_DELTA)));
    repaint();
}

void App::reveal(const Control& c)
{
    if (!c.area)
        return;
    const bool side = c.area == 1;
    const RECT& view = side ? side_view_ : page_view_;
    int& scroll = side ? side_scroll_ : page_scroll_;
    const int margin = MulDiv(8, (int)GetDpiForWindow(window_), 96);
    const int up = c.whole.top - view.top - margin, down = c.whole.bottom - view.bottom + margin;
    if (up < 0 || down > 0)
        scroll += up < 0 ? up : std::min(up, down);
    scroll = std::max(0, std::min(side ? side_max_ : page_max_, scroll));
}

bool App::key(UINT vk)
{
    const bool ctrl = GetKeyState(VK_CONTROL) < 0;
    if (ctrl && vk == 'O') {
        choose_files();
    } else if (ctrl && vk == 'F') {
        detail_ = 0;
        repaint();
        focus_control(control_id("filter"));
    } else if (ctrl && vk == 'V') {
        if (!OpenClipboard(window_))
            return true;
        const HDROP drop = static_cast<HDROP>(GetClipboardData(CF_HDROP));
        std::vector<std::wstring> paths;
        for (UINT i = 0, n = drop ? DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0) : 0; i < n; i++) {
            std::wstring p(DragQueryFileW(drop, i, nullptr, 0) + 1, 0);
            p.resize(DragQueryFileW(drop, i, &p[0], (UINT)p.size()));
            paths.push_back(p);
        }
        CloseClipboard();
        add_paths(std::move(paths));
    } else if (vk == VK_ESCAPE || vk == VK_BROWSER_BACK || vk == VK_BACK) {
        if (!detail_ && filter_.empty())
            return false;
        want_focus_ = detail_ ? control_id("card", detail_) : 0;
        detail_ = 0;
        filter_.clear();
        page_scroll_ = 0;
    } else if (vk == VK_DELETE && selected_) {
        remove(selected_);
    } else {
        return false;
    }
    repaint();
    return true;
}

void App::app_menu(const RECT& at)
{
    const std::wstring here = settings.save_to.empty() ? L"" : file_name(settings.save_to);
    const std::vector<std::wstring> items = {L"\x01Theme", settings.theme == ThemeMode::System ? L"\x02Same as Windows" : L"Same as Windows", settings.theme == ThemeMode::Light ? L"\x02Light" : L"Light",
                                             settings.theme == ThemeMode::Dark ? L"\x02" L"Dark" : L"Dark", L"-", L"\x01Save files", settings.save_to.empty() ? L"\x02Next to the original" : L"Next to the original",
                                             here.empty() ? L"In a folder..." : L"\x02In \"" + here + L"\"...", L"-", L"\x01LightConvert " LIGHTCONVERT_VERSION_WIDE};
    const int i = menu(at, items, -1);
    if (i >= 1 && i <= 3) {
        settings.theme = (ThemeMode)(i - 1);
        apply_theme();
    } else if (i == 6) {
        settings.save_to.clear();
    } else if (i == 7) {
        const std::wstring folder = ask_folder(window_, L"Save the new files in");
        if (!folder.empty())
            settings.save_to = folder;
    }
    if (i >= 0)
        save_settings(settings);
}
