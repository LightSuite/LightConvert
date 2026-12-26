#include <algorithm>
#include <cstdlib>
#include <cwchar>

#include "app.h"
#include "routes.h"

// Everything that the window shows. Distances are 4, 8, 12, 16 and 20 logical pixels.

static std::wstring size_text(uint64_t n)
{
    wchar_t b[32];
    if (n < 1024)
        return std::to_wstring(n) + (n == 1 ? L" byte" : L" bytes");
    double v = (double)n / 1024;
    const wchar_t* const units[] = {L"KB", L"MB", L"GB", L"TB"};
    int u = 0;
    while (v >= 1000 && u < 3) {
        v /= 1024;
        u++;
    }
    swprintf(b, 32, v < 10 ? L"%.1f %ls" : L"%.0f %ls", v, units[u]);
    return b;
}

static const wchar_t* family_icon(Family f)
{
    switch (f) {
    case Family::Image: return icon::Image;
    case Family::Document: return icon::Document;
    case Family::Sheet: return icon::Sheet;
    case Family::Audio: return icon::Audio;
    case Family::Video: return icon::Video;
    case Family::Archive: return icon::Archive;
    default: return icon::Unknown;
    }
}

static std::wstring upper_ext(Fmt f)
{
    std::wstring s = format_info(f).ext;
    CharUpperW(&s[0]);
    return s;
}

static std::wstring lower(std::wstring s)
{
    CharLowerW(&s[0]);
    return s;
}

static RECT inset(RECT r, int d)
{
    return RECT{r.left + d, r.top + d, r.right - d, r.bottom - d};
}

void App::frame(Ui& ui, int width, int height)
{
    ui.t = &theme;
    ui.controls.clear();
    ui.area = 0;
    if (want_focus_)
        ui.focus = want_focus_;
    want_focus_ = 0;
    page_step_ = ui.s(72);
    const RECT all{0, 0, width, height};
    ui.clip = all;
    if (sources_.empty()) {
        side_view_ = page_view_ = RECT{};
        page_max_ = side_max_ = 0;
        empty_page(ui, all);
        return;
    }
    const int side_w = std::min(ui.s(300), width / 3);
    const RECT page{side_w, 0, width, height};
    side(ui, RECT{0, 0, side_w, height});
    Source* s = source(selected_);
    Card* c = s ? card(s->id, detail_) : nullptr;
    if (c)
        detail_page(ui, page, *s, *c);
    else if (s)
        source_page(ui, page, *s);
    else
        batch_page(ui, page);
}

void App::empty_page(Ui& ui, const RECT& r)
{
    Canvas& c = *ui.c;
    const int gap = ui.s(20);
    const RECT box = inset(r, gap);
    // A dashed border says that files can be dropped here.
    const COLORREF line = blend(theme.bg, theme.text, 0.35);
    const int dash = ui.s(8), thick = std::max(1, ui.s(1));
    for (int x = box.left; x < box.right; x += dash * 2) {
        const int e = std::min<int>(x + dash, box.right);
        c.fill(RECT{x, box.top, e, box.top + thick}, line);
        c.fill(RECT{x, box.bottom - thick, e, box.bottom}, line);
    }
    for (int y = box.top; y < box.bottom; y += dash * 2) {
        const int e = std::min<int>(y + dash, box.bottom);
        c.fill(RECT{box.left, y, box.left + thick, e}, line);
        c.fill(RECT{box.right - thick, y, box.right, e}, line);
    }
    int y = (r.top + r.bottom) / 2 - ui.s(120);
    c.text(Font::IconBig, icon::Drop, RECT{box.left, y, box.right, y + ui.s(48)}, theme.accent, Align::Center);
    y += ui.s(64);
    ui.label(Font::Title, adding_ ? L"Reading the files..." : L"Drop files here", RECT{box.left, y, box.right, y + ui.s(28)}, theme.text, Align::Center);
    y += ui.s(36);
    ui.label(Font::Body, L"Images, documents, spreadsheets, audio, video and archives", RECT{box.left, y, box.right, y + ui.s(20)}, theme.text2, Align::Center);
    y += ui.s(36);
    const int w = ui.button_width(icon::Add, L"Choose files"), x = (r.left + r.right - w) / 2;
    ui.button(control_id("add"), RECT{x, y, x + w, y + ui.s(36)}, icon::Add, L"Choose files", Look::Accent, [this] { choose_files(); });
    y += ui.s(56);
    ui.label(Font::Small, L"Everything happens on this computer. Your files are not sent anywhere.", RECT{box.left, y, box.right, y + ui.s(18)}, theme.text2, Align::Center);
    const int m = ui.s(32);
    const RECT menu_r{box.right - gap / 2 - m, box.top + gap / 2, box.right - gap / 2, box.top + gap / 2 + m};
    ui.button(control_id("menu"), menu_r, icon::More, L"", Look::Quiet, [this, menu_r] { app_menu(menu_r); }, true, L"Settings");
}

// ---- List of files ----

void App::side(Ui& ui, const RECT& r)
{
    Canvas& c = *ui.c;
    const int m = ui.s(12), row = ui.s(56), top = r.top + ui.s(60);
    const bool all_row = sources_.size() > 1;
    const int rows = (int)sources_.size() + (all_row ? 1 : 0);
    const RECT list{r.left + m, top, r.right - ui.s(4), r.bottom};
    side_max_ = std::max(0, rows * row + m - (int)(list.bottom - list.top));
    side_scroll_ = std::min(side_scroll_, side_max_);
    ui.clip = side_view_ = list;
    ui.area = 1;
    // One more at each end, so the arrows have where to go.
    const int first = std::max(0, side_scroll_ / row - 1), last = std::min(rows, (side_scroll_ + (int)(list.bottom - list.top)) / row + 2);
    for (int i = first; i < last; i++) {
        const int y = top + i * row - side_scroll_;
        const RECT q{list.left, y, list.right - ui.s(8), y + row - ui.s(4)};
        const Source* s = all_row && !i ? nullptr : &sources_[(size_t)(i - (all_row ? 1 : 0))];
        const uint32_t id = s ? s->id : 0;
        const bool on = selected_ == id;

        Control k;
        k.id = control_id("file", id);
        k.role = Role::Item;
        k.r = q;
        k.on = on;
        k.group = 1;
        k.name = s ? file_name(s->path) : L"All files";
        k.click = [this, id] { select(id); };
        const uint32_t close_id = control_id("remove", id);
        const Ui::State st = ui.put(std::move(k));
        const bool over = st.hover || ui.hover == close_id;
        const COLORREF back = on ? blend(theme.bg, theme.text, 0.09) : over ? blend(theme.bg, theme.text, 0.05) : theme.bg;
        c.round(q, ui.s(4), back);
        if (on)
            c.round(RECT{q.left, q.top + ui.s(16), q.left + ui.s(3), q.bottom - ui.s(16)}, ui.s(1), theme.accent);

        const int side = ui.s(36), x = q.left + ui.s(12), mid = (q.top + q.bottom) / 2;
        const RECT pic{x, mid - side / 2, x + side, mid + side - side / 2};
        if (s && s->thumb && s->thumb->image.pixels) {
            const Bitmap& b = s->thumb->image;
            c.bitmap(b, x + (side - b.width) / 2, mid - b.height / 2, s->thumb->checkers);
        } else {
            c.round(pic, ui.s(4), blend(theme.bg, theme.text, 0.07));
            c.text(Font::Icon, s ? family_icon(format_info(s->format).family) : icon::Files, pic, theme.text2, Align::Center);
        }
        const int tx = pic.right + ui.s(12), right = q.right - ui.s(over && s ? 36 : 8);
        std::wstring info;
        if (s) {
            int ready = 0, working = 0;
            for (const Card& k2 : s->cards) {
                ready += k2.state == Card::Done;
                working += k2.state == Card::Working;
            }
            info = (s->format == Fmt::None ? L"Unknown" : upper_ext(s->format)) + L" \u00B7 " + size_text(s->size);
            if (working && !on)
                info += L" \u00B7 converting";
            else if (ready && !on)
                info += L" \u00B7 " + std::to_wstring(ready) + L" ready";
        } else {
            info = too_many_ ? L"Only the first ones were added" : std::to_wstring(sources_.size()) + L" files, one format";
        }
        c.text(Font::Strong, c.middle(Font::Strong, s ? file_name(s->path) : L"All files", right - tx), RECT{tx, q.top + ui.s(7), right + ui.s(2), q.top + ui.s(27)}, theme.text);
        c.text(Font::Small, info, RECT{tx, q.top + ui.s(27), right, q.bottom - ui.s(6)}, theme.text2);
        if (st.focus)
            ui.focus_ring(inset(q, ui.s(2)), ui.s(4));
        if (s && over) {
            const int b = ui.s(28);
            ui.button(close_id, RECT{q.right - b - ui.s(4), mid - b / 2, q.right - ui.s(4), mid + b / 2}, icon::Close, L"", Look::Quiet, [this, id] { remove(id); }, true, L"Remove from the list");
        }
    }
    ui.scrollbar(RECT{list.left, list.top, list.right, list.bottom - ui.s(4)}, rows * row + m, side_scroll_);

    ui.clip = r;
    ui.area = 0;
    c.fill(RECT{r.left, r.top, r.right, top}, theme.bg);
    const int h = ui.s(32), y = r.top + m;
    const RECT menu_r{r.right - m - h, y, r.right - m, y + h};
    int right = menu_r.left - ui.s(8);
    if (sources_.size() > 1) {
        ui.button(control_id("clear"), RECT{right - ui.button_width(nullptr, L"Clear"), y, right, y + h}, nullptr, L"Clear", Look::Quiet, [this] { clear(); }, true, L"Remove all the files from the list");
        right -= ui.button_width(nullptr, L"Clear") + ui.s(4);
    }
    ui.button(control_id("add"), RECT{r.left + m, y, right, y + h}, icon::Add, adding_ ? L"Reading..." : L"Add files", Look::Normal, [this] { choose_files(); });
    ui.button(control_id("menu"), menu_r, icon::More, L"", Look::Quiet, [this, menu_r] { app_menu(menu_r); }, true, L"Settings");
}

// The title stays while the rest moves below it.
void App::header(Ui& ui, const RECT& r, const std::wstring& title, const std::wstring& info)
{
    ui.c->fill(r, theme.bg);
    ui.clip = r;
    ui.label(Font::Title, title, RECT{r.left + ui.s(20), r.top + ui.s(14), r.right - ui.s(20), r.top + ui.s(42)}, theme.text);
    ui.label(Font::Body, info, RECT{r.left + ui.s(20), r.top + ui.s(42), r.right - ui.s(20), r.top + ui.s(62)}, theme.text2);
}

// ---- Cards of one file ----

void App::preview_view(Ui& ui, const RECT& r, Source& s, Card& c, bool big)
{
    Canvas& cv = *ui.c;
    const Family family = format_info(c.to).family;
    const int w = r.right - r.left, h = r.bottom - r.top;
    std::shared_ptr<Preview>& have = big ? c.big : c.preview;
    bool& asked = big ? c.big_asked : c.preview_asked;
    if (c.state == Card::Done && !asked && !c.result.files.empty() && !c.saving) {
        asked = true;
        const uint32_t source_id = s.id, card_id = c.id, run = c.run;
        const std::wstring file = c.result.files[0], temp = new_folder();
        const Fmt to = c.to;
        task([=, this] {
            const std::shared_ptr<Preview> p = make_preview(file, to, w, h, temp, &closing_);
            remove_folder(temp);
            post([=, this] {
                Card* c = card(source_id, card_id);
                if (c && c->run == run)
                    (big ? c->big : c->preview) = p;
            });
        });
    }
    // The small one does while the big one arrives.
    const Preview* p = have ? have.get() : c.preview.get();
    if (c.state == Card::Done && p && p->image.pixels) {
        const Bitmap& b = p->image;
        cv.bitmap(b, r.left + (w - b.width) / 2, r.top + (h - b.height) / 2, p->checkers);
        return;
    }
    if (c.state == Card::Done && p && !p->text.empty()) {
        const RECT t = inset(r, ui.s(10));
        cv.paragraph(Font::Mono, p->text, t, theme.text, false, Align::Left, false);
        return;
    }
    if (c.state == Card::Failed) {
        const RECT t = inset(r, ui.s(12));
        const int used = std::min<int>(t.bottom - t.top, cv.paragraph(Font::Small, c.result.error, t, theme.text, true, Align::Center));
        const int y = std::max<int>(t.top, (t.top + t.bottom - used - ui.s(32)) / 2);
        cv.text(Font::Icon, icon::Warning, RECT{t.left, y, t.right, y + ui.s(24)}, theme.bad, Align::Center);
        cv.paragraph(Font::Small, c.result.error, RECT{t.left, y + ui.s(32), t.right, t.bottom}, theme.text, false, Align::Center);
        return;
    }
    cv.text(Font::IconBig, family_icon(family), r, blend(theme.bg, theme.text, 0.35), Align::Center);
}

static std::wstring result_text(const Source& s, const Card& c)
{
    std::wstring out = size_text(c.size);
    if (c.result.files.size() > 1)
        return std::to_wstring(c.result.files.size()) + L" files \u00B7 " + out;
    // Against the original it only means something for the same kind of file, and for documents
    // and tables nobody converts to save space.
    const Family family = format_info(c.to).family;
    if (s.size && format_info(s.format).family == family && family != Family::Document && family != Family::Sheet && c.size < s.size * 95 / 100)
        out += L" \u00B7 " + std::to_wstring(100 - c.size * 100 / s.size) + L"% smaller";
    return out;
}

void App::card_view(Ui& ui, const RECT& r, Source& s, Card& c)
{
    Canvas& cv = *ui.c;
    const uint32_t source_id = s.id, id = c.id;
    const Fmt to = c.to;
    std::wstring status;
    COLORREF ink = theme.text2;
    if (c.state == Card::Done) {
        status = result_text(s, c);
        if (!c.save_error.empty()) {
            status = c.save_error;
            ink = theme.bad;
        }
    } else if (c.state == Card::Idle) {
        status = format_info(to).name;
    } else if (c.state == Card::Failed) {
        status = L"Not converted";
        ink = theme.bad;
    } else {
        status = c.ticket && c.ticket->state == Ticket::Waiting ? L"Waiting" : L"Converting";
    }
    Control k;
    k.id = control_id("card", id);
    k.role = Role::Item;
    k.r = r;
    k.name = std::wstring(L"Convert to ") + format_info(to).name;
    if (c.state != Card::Idle)
        k.name += L". " + status + (c.state == Card::Failed ? L". " + c.result.error : c.saved ? L". Saved" : L"");
    k.click = [this, id] {
        detail_ = id;
        page_scroll_ = 0;
        want_focus_ = control_id("back");
    };
    const Ui::State st = ui.put(std::move(k));
    cv.box(r, ui.s(8), st.hover ? blend(theme.card, theme.text, 0.03) : theme.card, st.hover ? blend(theme.border, theme.text, 0.2) : theme.border);
    const int m = ui.s(8);
    const RECT pic{r.left + m, r.top + m, r.right - m, r.bottom - ui.s(84)};
    cv.round(pic, ui.s(4), blend(theme.card, theme.bg, theme.dark ? 0.7 : 1.0));
    preview_view(ui, pic, s, c, false);

    const int x = r.left + ui.s(12), right = r.right - ui.s(12), y = pic.bottom + ui.s(8);
    const std::wstring ext = upper_ext(to);
    const int ext_w = cv.width(Font::Heading, ext);
    cv.text(Font::Heading, ext, RECT{x, y, x + ext_w + 1, y + ui.s(20)}, theme.text);
    cv.text(Font::Small, status, RECT{x + ext_w + ui.s(8), y + ui.s(2), right, y + ui.s(20)}, ink, Align::Right);

    const int h = ui.s(32), by = r.bottom - ui.s(12) - h;
    if (c.state == Card::Working) {
        const double done = c.ticket ? c.ticket->progress.load() : 0;
        const int sw = ui.button_width(nullptr, L"Stop");
        ui.progress(RECT{x, by + h / 2 - ui.s(2), right - sw - ui.s(12), by + h / 2 + ui.s(2)}, done > 0 ? done : -1);
        ui.button(control_id("stop", id), RECT{right - sw, by, right, by + h}, nullptr, L"Stop", Look::Normal, [this, source_id, id] {
            if (Card* c = card(source_id, id))
                stop(*c);
        });
        if (st.focus)
            ui.focus_ring(r, ui.s(8));
        return;
    }
    const int small = ui.s(32);
    const RECT main{x, by, right - small - ui.s(8), by + h}, more{right - small, by, right, by + h};
    // Only one accent at a time: the card below the mouse.
    const Look look = st.hover || ui.hover == control_id("save", id) || ui.hover == control_id("start", id) ? Look::Accent : Look::Normal;
    if (c.state != Card::Done) {
        ui.button(control_id("start", id), main, nullptr, c.state == Card::Failed ? L"Try again" : L"Convert", look, [this, source_id, id] {
            Source* s = source(source_id);
            Card* c = card(source_id, id);
            if (c) {
                c->automatic = false;
                start(*s, *c);
            }
        }, true, (c.state == Card::Failed ? L"Try again with " : L"Convert to ") + ext);
    } else if (c.saved && !c.saving && !is_old(c)) {
        const std::wstring file = c.result.files[0];
        ui.button(control_id("show", id), main, icon::Check, L"Saved. Show", Look::Normal, [this, file] { show_in_folder(file); }, true, L"Saved. Show in its folder");
    } else {
        ui.button(control_id("save", id), main, nullptr, c.saving ? L"Saving..." : L"Save", look,
                  [this, source_id, id] { save(source_id, id, L"", L""); }, !c.saving, L"Save " + ext);
    }
    ui.button(control_id("options", id), more, icon::Options, L"", Look::Normal, [this, id] {
        detail_ = id;
        page_scroll_ = 0;
        want_focus_ = control_id("back");
    }, true, L"Options for " + ext);
    if (st.focus)
        ui.focus_ring(r, ui.s(8));
}

void App::source_page(Ui& ui, const RECT& r, Source& s)
{
    Canvas& c = *ui.c;
    const uint32_t id = s.id;
    const int m = ui.s(20), top = r.top + ui.s(76), gap = ui.s(12);
    const FormatInfo& f = format_info(s.format);
    const std::vector<Fmt> targets = route_targets(s.format);
    const std::wstring want = lower(filter_);
    const auto matches = [&](Fmt t) {
        const FormatInfo& i = format_info(t);
        return want.empty() || lower(i.name).find(want) != std::wstring::npos || (L" " + std::wstring(i.aliases)).find(L" " + want) != std::wstring::npos;
    };

    ui.clip = page_view_ = RECT{r.left, top, r.right, r.bottom};
    ui.area = 2;
    int y = top - page_scroll_;
    if (s.format == Fmt::None) {
        ui.label(Font::Heading, L"LightConvert does not recognize this file", RECT{r.left + m, y + gap, r.right - m, y + gap + ui.s(24)}, theme.text);
        ui.label(Font::Body, L"If you know what it is, choose it here:", RECT{r.left + m, y + ui.s(40), r.right - m, y + ui.s(62)}, theme.text2);
        y += ui.s(76);
    }

    // The other formats, by family. For an unknown file, what it can be.
    std::vector<Fmt> others[(int)Family::Archive + 1];
    for (int i = 1; i < (int)Fmt::Count; i++) {
        const Fmt t = (Fmt)i;
        const bool has_card = std::any_of(s.cards.begin(), s.cards.end(), [t](const Card& k) { return k.to == t; });
        const bool possible = s.format == Fmt::None ? format_info(t).read : std::find(targets.begin(), targets.end(), t) != targets.end();
        if (possible && !has_card && matches(t))
            others[(int)format_info(t).family].push_back(t);
    }
    // Draws them, or only says how much space they need.
    const auto show_others = [&](int y, bool draw) {
        for (int family = 1; family <= (int)Family::Archive; family++) {
            if (others[family].empty())
                continue;
            if (draw)
                ui.label(Font::Heading, family_name((Family)family), RECT{r.left + m, y + ui.s(8), r.right - m, y + ui.s(32)}, theme.text);
            y += ui.s(40);
            int x = r.left + m;
            for (const Fmt t : others[family]) {
                const std::wstring text = upper_ext(t);
                const int w = std::max(ui.s(72), ui.button_width(nullptr, text));
                if (x + w > r.right - m) {
                    x = r.left + m;
                    y += ui.s(40);
                }
                const bool unknown = s.format == Fmt::None;
                if (draw)
                    ui.button(control_id("format", (uint32_t)t), RECT{x, y, x + w, y + ui.s(32)}, nullptr, text, Look::Normal, [this, id, t, unknown] { unknown ? set_format(id, t) : open_card(id, t); }, true,
                              std::wstring(unknown ? L"Treat as " : L"Convert to ") + format_info(t).name);
                x += w + ui.s(8);
            }
            y += ui.s(44);
        }
        return y;
    };

    // Cards. Their size is the one that shows all of them at the same time with the biggest
    // pictures. If the window is too small for that, the page scrolls.
    const int cards = (int)std::count_if(s.cards.begin(), s.cards.end(), [&](const Card& k) { return matches(k.to); });
    const int width = r.right - r.left - 2 * m, room = r.bottom - top - gap - ui.s(4) - show_others(0, false);
    int columns = std::max(1, (width + gap) / (ui.s(208) + gap)), card_h = ui.s(168), best = 0;
    for (int k = std::max(1, (width + gap) / (ui.s(184) + gap)); k > 0 && cards; k--) {
        const int w = (width - gap * (k - 1)) / k, h = std::min({room / ((cards + k - 1) / k) - gap, w * 5 / 4, ui.s(300)});
        const int side = std::min(w - ui.s(16), h - ui.s(92)); // of the picture
        if (h >= ui.s(168) && side > best) {
            best = side;
            columns = k;
            card_h = h;
        }
    }
    const int card_w = (width - gap * (columns - 1)) / columns, start = y;
    int n = 0;
    for (size_t i = 0; i < s.cards.size(); i++) {
        if (!matches(s.cards[i].to))
            continue;
        const int col = n % columns, x = r.left + m + col * (card_w + gap), cy = y + n / columns * (card_h + gap);
        n++;
        card_view(ui, RECT{x, cy, x + card_w, cy + card_h}, s, s.cards[i]);
    }
    y += (n + columns - 1) / columns * (card_h + gap);
    y = show_others(y, true);
    if (y == start) {
        const std::wstring text = !want.empty() ? L"No format of this file matches \"" + filter_ + L"\"" : f.read_need != Need::None ? need_text(f.read_need) : L"There is nothing to convert this file to";
        ui.label(Font::Body, text, RECT{r.left + m, y + gap, r.right - m, y + ui.s(40)}, theme.text2);
    }
    const int content = y + page_scroll_ - top + gap;
    page_max_ = std::max(0, content - (int)(r.bottom - top));
    if (page_scroll_ > page_max_) {
        page_scroll_ = page_max_;
        repaint();
    }
    ui.scrollbar(RECT{r.left, top, r.right - ui.s(4), r.bottom - ui.s(4)}, content, page_scroll_);

    ui.area = 0;
    std::wstring info = (s.format == Fmt::None ? L"Unknown format" : std::wstring(f.name)) + L" \u00B7 ";
    if (s.thumb && s.thumb->full_width)
        info += std::to_wstring(s.thumb->full_width) + L" \u00D7 " + std::to_wstring(s.thumb->full_height) + L" \u00B7 ";
    info += size_text(s.size);
    const int field_w = std::min(ui.s(220), (int)(r.right - r.left) / 3), field_x = r.right - m - field_w;
    header(ui, RECT{r.left, r.top, r.right, top}, c.middle(Font::Title, file_name(s.path), field_x - r.left - 2 * m), info);
    ui.field(control_id("filter"), RECT{field_x, r.top + ui.s(20), r.right - m, r.top + ui.s(52)}, L"Find a format", filter_, L"Find a format", [this](const std::wstring& v) {
        filter_ = v;
        page_scroll_ = 0;
    }, false, icon::Search);
    if (s.format != Fmt::None) {
        // Detection can be wrong with text files.
        const int x = r.left + m + c.width(Font::Body, info) + ui.s(4), w = ui.button_width(nullptr, L"Change type");
        const RECT q{x, r.top + ui.s(38), x + w, r.top + ui.s(66)};
        if (q.right < field_x)
            ui.button(control_id("type"), q, nullptr, L"Change type", Look::Quiet, [this, id, q] {
                std::vector<std::wstring> names;
                std::vector<Fmt> formats;
                int now = -1;
                for (int i = 1; i < (int)Fmt::Count; i++)
                    if (format_info((Fmt)i).read) {
                        if (source(id) && source(id)->format == (Fmt)i)
                            now = (int)formats.size();
                        formats.push_back((Fmt)i);
                        names.push_back(format_info((Fmt)i).name);
                    }
                const int i = menu(q, names, now);
                if (i >= 0)
                    set_format(id, formats[(size_t)i]);
            });
    }
}

// ---- One result, big, with its options ----

void App::detail_page(Ui& ui, const RECT& r, Source& s, Card& c)
{
    Canvas& cv = *ui.c;
    const uint32_t source_id = s.id, id = c.id;
    const int m = ui.s(20), top = r.top + ui.s(76), panel = std::min(ui.s(300), (int)(r.right - r.left) / 2), h = ui.s(32);
    const RECT pic{r.left + m, top, r.right - m - panel - m, r.bottom - m};
    cv.box(pic, ui.s(8), theme.card, theme.border);
    preview_view(ui, inset(pic, ui.s(8)), s, c, true);

    // Options, that can be longer than the window.
    const RECT side_r{pic.right + m, top, r.right - m, r.bottom - m};
    const int buttons = ui.s(c.state == Card::Done ? 128 : 40);
    ui.clip = page_view_ = RECT{side_r.left - ui.s(4), side_r.top, side_r.right + ui.s(4), side_r.bottom - buttons};
    ui.area = 2;
    int y = top - page_scroll_;
    const auto paragraph = [&](const std::wstring& text, const wchar_t* glyph, COLORREF color) {
        const RECT t{side_r.left + ui.s(24), y, side_r.right, y + ui.s(400)};
        const int used = cv.paragraph(Font::Body, text, t, theme.text, true);
        Control k;
        k.id = control_id("note", (uint32_t)y);
        k.role = Role::Text;
        k.r = RECT{side_r.left, y, side_r.right, y + used};
        k.name = text;
        ui.put(std::move(k));
        cv.text(Font::Icon, glyph, RECT{side_r.left, y, side_r.left + ui.s(16), y + ui.s(20)}, color, Align::Center);
        cv.paragraph(Font::Body, text, t, theme.text);
        y += used + ui.s(8);
    };
    if (c.state == Card::Failed)
        paragraph(c.result.error, icon::Warning, theme.bad);
    if (!c.save_error.empty())
        paragraph(c.save_error, icon::Warning, theme.bad);
    if (c.state == Card::Working)
        paragraph(c.ticket && c.ticket->state == Ticket::Waiting ? L"Waiting for other conversions" : L"Converting", icon::Info, theme.accent);
    if (c.saved)
        paragraph(L"Saved as " + c.result.files[0], icon::Check, theme.good);
    for (const std::wstring& n : c.result.notes)
        paragraph(n, icon::Info, theme.accent);
    if (y != top - page_scroll_)
        y += ui.s(8);
    const int options = options_view(ui, RECT{side_r.left, y, side_r.right, y}, id, s.format, c.to, c.options);
    y += options;
    if (!options) {
        ui.label(Font::Body, L"This format has no options", RECT{side_r.left, y, side_r.right, y + ui.s(24)}, theme.text2);
        y += ui.s(24);
    }
    page_max_ = std::max(0, y + page_scroll_ - top - (int)(side_r.bottom - buttons - top));
    page_scroll_ = std::min(page_scroll_, page_max_);

    // Buttons at the bottom, always in the same place.
    ui.clip = r;
    ui.area = 0;
    cv.fill(RECT{side_r.left - ui.s(4), side_r.bottom - buttons, r.right, r.bottom}, theme.bg);
    y = side_r.bottom - h;
    const RECT line{side_r.left, y, side_r.right, y + h};
    if (c.state == Card::Working) {
        const double done = c.ticket ? c.ticket->progress.load() : 0;
        const int sw = ui.button_width(nullptr, L"Stop");
        ui.progress(RECT{line.left, y + h / 2 - ui.s(2), line.right - sw - ui.s(12), y + h / 2 + ui.s(2)}, done > 0 ? done : -1);
        ui.button(control_id("stop", id), RECT{line.right - sw, y, line.right, y + h}, nullptr, L"Stop", Look::Normal, [this, source_id, id] {
            if (Card* c = card(source_id, id))
                stop(*c);
        });
    } else {
        const bool done = c.state == Card::Done;
        ui.button(control_id("start", id), line, nullptr, done ? L"Convert again" : c.state == Card::Failed ? L"Try again" : L"Convert", done ? Look::Normal : Look::Accent, [this, source_id, id] {
            Source* s = source(source_id);
            Card* c = card(source_id, id);
            if (c) {
                c->automatic = false;
                start(*s, *c);
            }
        }, !c.saving);
        if (done) {
            const int half = (line.right - line.left - ui.s(8)) / 2;
            const int y2 = y - h - ui.s(16);
            const RECT left{line.left, y2, line.left + half, y2 + h}, right{line.right - half, y2, line.right, y2 + h};
            const std::wstring file = c.result.files[0];
            const bool old = is_old(c);
            if (c.saved && !c.saving && !old)
                ui.button(control_id("show", id), left, icon::Folder, L"Show", Look::Accent, [this, file] { show_in_folder(file); }, true, L"Show in its folder");
            else
                ui.button(control_id("save", id), left, nullptr, c.saving ? L"Saving..." : old ? L"Convert and save" : L"Save", Look::Accent, [this, source_id, id] { save(source_id, id, L"", L""); }, !c.saving);
            ui.button(control_id("save_as", id), right, nullptr, L"Save as...", Look::Normal, [this, source_id, id] { save_as(source_id, id); }, !c.saving);
            ui.label(Font::Body, old ? L"The options changed" : result_text(s, c), RECT{line.left, y2 - ui.s(32), line.right, y2 - ui.s(8)}, theme.text2);
        }
    }

    const int back = ui.s(36);
    header(ui, RECT{r.left, r.top, r.right, top}, L"", L"");
    ui.button(control_id("back"), RECT{r.left + ui.s(12), r.top + ui.s(20), r.left + ui.s(12) + back, r.top + ui.s(20) + back}, icon::Back, L"", Look::Quiet, [this, id] {
        detail_ = 0;
        page_scroll_ = 0;
        want_focus_ = control_id("card", id);
    }, true, L"Back");
    const int x = r.left + ui.s(12) + back + ui.s(12);
    ui.label(Font::Title, format_info(c.to).name, RECT{x, r.top + ui.s(14), r.right - m, r.top + ui.s(42)}, theme.text);
    ui.label(Font::Body, cv.middle(Font::Body, L"From " + file_name(s.path), r.right - m - x), RECT{x, r.top + ui.s(42), r.right - m, r.top + ui.s(62)}, theme.text2);
}

// ---- Options ----

static std::wstring number_text(double v)
{
    wchar_t b[32];
    swprintf(b, 32, L"%g", v);
    return b;
}

int App::options_view(Ui& ui, const RECT& r, uint32_t id, Fmt from, Fmt to, Options& o)
{
    Canvas& c = *ui.c;
    const FormatInfo &a = format_info(from), &b = format_info(to);
    const Engine engine = find_route(from, to).engine;
    int y = r.top;
    const int start_y = y, h = ui.s(32);
    // The card can move in memory before a click arrives, so controls keep its numbers and
    // look for it again.
    const auto change = [this, id](std::function<void(Options&)> f) {
        if (id == 0) {
            f(batch_options_);
            return;
        }
        for (Source& s : sources_)
            for (Card& k : s.cards)
                if (k.id == id)
                    f(k.options);
    };
    const auto title = [&](const std::wstring& name, const std::wstring& value) {
        c.text(Font::Strong, name, RECT{r.left, y, r.right, y + ui.s(20)}, theme.text);
        c.text(Font::Body, value, RECT{r.left, y, r.right, y + ui.s(20)}, theme.text2, Align::Right);
        y += ui.s(24);
    };
    const auto choice = [&](const char* key, const std::wstring& name, std::vector<std::wstring> names, int now, std::function<void(Options&, int)> set) {
        title(name, L"");
        const RECT q{r.left, y, r.right, y + h};
        ui.choice(control_id(key, id), q, name, names[(size_t)std::max(0, now)], [this, change, names, now, set, q] {
            const int i = menu(q, names, now);
            if (i >= 0)
                change([set, i](Options& o) { set(o, i); });
        });
        y += h + ui.s(16);
    };
    const auto numbers = [&](const char* key, const std::wstring& name, const std::vector<int>& values, const wchar_t* zero, const wchar_t* unit, int Options::*member) {
        std::vector<std::wstring> names;
        int now = -1;
        for (size_t i = 0; i < values.size(); i++) {
            names.push_back(values[i] ? std::to_wstring(values[i]) + unit : zero);
            if (values[i] == o.*member)
                now = (int)i;
        }
        choice(key, name, names, now, [values, member](Options& o, int i) { o.*member = values[(size_t)i]; });
    };
    const auto toggle = [&](const char* key, const std::wstring& name, bool Options::*member, bool reversed = false) {
        ui.toggle(control_id(key, id), RECT{r.left, y, r.right, y + h}, name, (o.*member) != reversed, [change, member] { change([member](Options& o) { o.*member = !(o.*member); }); });
        y += h + ui.s(12);
    };
    const auto field = [&](const char* key, const std::wstring& name, const std::wstring& value, const std::wstring& hint, std::function<void(Options&, const std::wstring&)> set, bool secret = false) {
        title(name, L"");
        ui.field(control_id(key, id), RECT{r.left, y, r.right, y + h}, name, value, hint, [change, set](const std::wstring& v) { change([set, v](Options& o) { set(o, v); }); }, secret);
        y += h + ui.s(16);
    };
    const auto quality = [&] {
        title(L"Quality", o.quality == 100 && to == Fmt::Webp ? L"100, without loss" : std::to_wstring(o.quality));
        ui.slider(control_id("quality", id), RECT{r.left, y, r.right, y + ui.s(24)}, L"Quality", o.quality, 30, 100, 1, [change](double v) { change([v](Options& o) { o.quality = (int)(v + 0.5); }); });
        y += ui.s(40);
    };
    const auto seconds = [&](const char* key, const std::wstring& name, const wchar_t* hint, double Options::*member) {
        // "90", "1:30" and "1:02:03.5" are the same as seconds.
        field(key, name, o.*member > 0 ? number_text(o.*member) : L"", hint, [member](Options& o, const std::wstring& v) {
            double total = 0;
            const wchar_t* p = v.c_str();
            for (;;) {
                wchar_t* end = nullptr;
                total = total * 60 + std::max(0.0, wcstod(p, &end));
                if (!end || *end != L':')
                    break;
                p = end + 1;
            }
            o.*member = total;
        });
    };

    const bool image_out = b.family == Family::Image, mixed = from == Fmt::None;
    if (engine == Engine::Image || engine == Engine::ImagePdf || engine == Engine::Svg || (mixed && (image_out || to == Fmt::Pdf))) {
        // In a PDF only photos lose quality, and a JPEG that keeps its size goes in as it is.
        const bool photo = from == Fmt::Heic || from == Fmt::Avif || from == Fmt::Jxl || from == Fmt::Webp || from == Fmt::Dng || mixed || (from == Fmt::Jpg && o.max_side);
        if (to == Fmt::Jpg || to == Fmt::Webp || (to == Fmt::Pdf && photo))
            quality();
        numbers("side", L"Longest side", {0, 4096, 2560, 1920, 1280, 1024, 800, 512, 256}, L"Original", L" pixels", &Options::max_side);
        const bool may_be_transparent = from != Fmt::Jpg && from != Fmt::Bmp && from != Fmt::Dng;
        if (may_be_transparent && (to == Fmt::Jpg || to == Fmt::Bmp || to == Fmt::Pdf))
            choice("background", L"Transparent areas", {L"White", L"Black"}, o.black_background, [](Options& o, int i) { o.black_background = i == 1; });
        if (((to == Fmt::Jpg || to == Fmt::Tiff) && engine != Engine::Svg) || (to == Fmt::Pdf && (from == Fmt::Jpg || mixed)))
            toggle("strip", L"Remove camera data", &Options::strip_metadata);
    }
    if (engine == Engine::Document && from != Fmt::Txt && (to == Fmt::Html || to == Fmt::Docx || to == Fmt::Md))
        toggle("strip", L"Remove camera data", &Options::strip_metadata); // of the pictures inside
    if (engine == Engine::PdfRender || (engine == Engine::Document && image_out)) {
        numbers("dpi", L"Resolution", {72, 96, 150, 200, 300, 400, 600}, L"", L" dpi", &Options::dpi);
        if (to == Fmt::Jpg || to == Fmt::Webp)
            quality();
    }
    if (from == Fmt::Pdf || (engine == Engine::Document && image_out))
        field("pages", L"Pages", o.pages, L"All, or 1-3, 5", [](Options& o, const std::wstring& v) { o.pages = v; });
    if (from == Fmt::Pdf)
        field("password", L"Password", o.password, L"Only if the file has one", [](Options& o, const std::wstring& v) { o.password = v; }, true);
    if (from == Fmt::Csv || from == Fmt::Tsv) {
        static const char marks[] = {0, ',', ';', '\t', '|'};
        int now = 0;
        for (int i = 0; i < 5; i++)
            if (marks[i] == o.delimiter)
                now = i;
        choice("delimiter", L"Columns are separated by", {L"Automatic", L"Comma ,", L"Semicolon ;", L"Tab", L"Vertical bar |"}, now, [](Options& o, int i) { o.delimiter = marks[i]; });
    }
    if (from == Fmt::Csv || from == Fmt::Tsv || from == Fmt::Txt || from == Fmt::Md)
        choice("encoding", L"Text encoding", {L"Automatic", L"UTF-8", L"UTF-16", L"UTF-16 big endian", L"Windows-1252"}, (int)o.encoding, [](Options& o, int i) { o.encoding = (Encoding)i; });
    if ((from == Fmt::Csv || from == Fmt::Tsv) && (to == Fmt::Xlsx || to == Fmt::Json || to == Fmt::Ndjson)) {
        toggle("types", L"Detect numbers and dates", &Options::detect_types);
        if (o.detect_types)
            choice("dates", L"03/04/2025 is", {L"Automatic", L"3 April", L"March 4"}, (int)o.date_order, [](Options& o, int i) { o.date_order = (DateOrder)i; });
    }
    if (to == Fmt::Pdf && (a.family == Family::Document || a.family == Family::Sheet)) {
        choice("paper", L"Paper", {L"A4", L"Letter"}, o.letter, [](Options& o, int i) { o.letter = i == 1; });
        numbers("font", L"Letter size", {10, 11, 12}, L"", L" points", &Options::font_pt);
        numbers("margin", L"Margin", {10, 15, 20, 25, 30}, L"", L" mm", &Options::margin_mm);
    }
    if (engine == Engine::Media || (mixed && b.family == Family::Video)) {
        const bool video = b.family == Family::Video, gif = to == Fmt::Gif, still = image_out && !gif, sound = b.family == Family::Audio;
        const bool fit = to == Fmt::Mp4 && o.size_for != SizeFor::Original;
        if (to == Fmt::Mp4) {
            choice("size", L"File size", {L"Original", L"For WhatsApp, 64 MB", L"Choose the MB"}, (int)o.size_for, [](Options& o, int i) {
                o.size_for = (SizeFor)i;
                if (i) { // these are chosen to fit
                    o.video_height = o.fps = 0;
                    o.quality = Options().quality;
                }
            });
            if (o.size_for == SizeFor::Chosen)
                field("mb", L"Most, in MB", std::to_wstring(o.size_mb), L"100", [](Options& o, const std::wstring& v) {
                    const double n = wcstod(v.c_str(), nullptr);
                    o.size_mb = n >= 1 && n <= 1e6 ? (int)n : Options().size_mb;
                });
        }
        if ((video && !fit) || gif || still)
            numbers("height", L"Height", {0, 2160, 1440, 1080, 720, 480, 360, 240}, L"Original", L" pixels", &Options::video_height);
        if ((video && !fit) || gif)
            numbers("fps", L"Frames per second", {0, 60, 30, 25, 24, 15, 12, 10}, gif ? L"Automatic" : L"Original", L"", &Options::fps);
        if (video && !fit)
            quality();
        if (sound && to != Fmt::Wav && to != Fmt::Flac)
            numbers("bitrate", L"Bitrate", {0, 320, 256, 192, 160, 128, 96, 64}, L"Automatic", L" kbps", &Options::audio_kbps);
        if (sound) {
            numbers("rate", L"Sample rate", {0, 48000, 44100, 32000, 22050}, L"Original", L" Hz", &Options::sample_rate);
            choice("channels", L"Channels", {L"Original", L"Mono", L"Stereo"}, o.channels, [](Options& o, int i) { o.channels = i; });
        }
        if (from != Fmt::Gif) {
            seconds("cut_from", still ? L"Moment, in seconds" : L"Start, in seconds", still ? L"Automatic" : L"From the start", &Options::start);
            if (!still)
                seconds("cut_to", L"End, in seconds", L"Until the end", &Options::end);
        }
        if (video && from != Fmt::Gif)
            toggle("mute", L"Remove the sound", &Options::mute);
    }
    return y - start_y;
}

// ---- All the files to one format ----

void App::batch_page(Ui& ui, const RECT& r)
{
    Canvas& c = *ui.c;
    const int m = ui.s(20), top = r.top + ui.s(76), gap = ui.s(8), h = ui.s(32);
    std::vector<Fmt> kinds;
    for (const Source& s : sources_)
        if (s.format != Fmt::None && std::find(kinds.begin(), kinds.end(), s.format) == kinds.end())
            kinds.push_back(s.format);
    const std::vector<Fmt> targets = common_targets(kinds);

    // Formats that work for every file.
    int x = r.left + m, y = top;
    ui.clip = r;
    c.fill(RECT{r.left, r.top, r.right, r.bottom}, theme.bg);
    if (targets.empty()) {
        ui.label(Font::Body, L"These files have no format in common. Remove some of them, or convert them one by one.", RECT{x, y, r.right - m, y + ui.s(24)}, theme.text2);
        y += ui.s(40);
    }
    for (const Fmt t : targets) {
        const std::wstring text = upper_ext(t);
        const int w = std::max(ui.s(72), ui.button_width(nullptr, text));
        if (x + w > r.right - m) {
            x = r.left + m;
            y += h + gap;
        }
        ui.button(control_id("batch", (uint32_t)t), RECT{x, y, x + w, y + h}, nullptr, text, batch_to_ == t ? Look::Accent : Look::Normal, [this, t] {
            if (batch_to_ != t)
                batch_options_ = Options();
            start_batch(t);
        }, true, std::wstring(L"Convert all to ") + format_info(t).name);
        x += w + gap;
    }
    if (!targets.empty())
        y += h + ui.s(16);

    // Rows on the left and options on the right.
    int done = 0, failed = 0, working = 0, unsaved = 0, saving = 0;
    const bool changed = !same_options(batch_options_, batch_used_);
    double part = 0;
    std::vector<std::pair<Source*, Card*>> rows;
    for (Source& s : sources_) {
        Card* k = nullptr;
        for (Card& have : s.cards)
            if (batch_to_ != Fmt::None && have.to == batch_to_)
                k = &have;
        rows.push_back({&s, k});
        if (!k)
            continue;
        done += k->state == Card::Done;
        failed += k->state == Card::Failed;
        working += k->state == Card::Working;
        saving += k->saving;
        unsaved += k->state == Card::Done && (!k->saved || changed);
        if (k->state == Card::Working && k->ticket)
            part += k->ticket->progress.load();
    }
    const int panel = batch_to_ == Fmt::None ? 0 : ui.s(260), row = ui.s(48), list_top = y, list_right = r.right - m - (panel ? panel + m : 0);
    const RECT list{r.left + m, list_top, list_right, r.bottom - m};
    // It moves by whole rows, so nothing goes over the border of the list.
    const int content = (int)rows.size() * row, fit = std::max(1, (int)(list.bottom - list.top - ui.s(8)) / row);
    page_step_ = 2 * row;
    page_max_ = std::max(0, content - fit * row);
    page_scroll_ = std::min((page_scroll_ + row - 1) / row * row, page_max_);
    c.box(list, ui.s(8), theme.card, theme.border);
    ui.clip = page_view_ = RECT{list.left + ui.s(4), list.top + ui.s(4), list.right - ui.s(4), list.top + ui.s(4) + fit * row};
    ui.area = 2;
    const int first = page_scroll_ / row;
    for (int i = std::max(0, first - 1); i < std::min((int)rows.size(), first + fit + 1); i++) {
        const int ry = list.top + ui.s(4) + i * row - page_scroll_;
        const Source& s = *rows[(size_t)i].first;
        const Card* k = rows[(size_t)i].second;
        const uint32_t id = s.id;
        const int in = ui.s(12), mid = ry + row / 2;
        if (i < first || i >= first + fit) { // so the arrows have where to go
            Control q;
            q.id = control_id("row", id);
            q.role = Role::Item;
            q.r = RECT{list.left, ry, list.right, ry + row};
            q.name = file_name(s.path);
            q.group = 2;
            ui.put(std::move(q));
            continue;
        }
        if (i > first)
            c.fill(RECT{list.left + in, ry, list.right - in, ry + std::max(1, ui.s(1))}, theme.border);
        std::wstring status;
        COLORREF ink = theme.text2;
        if (!k) {
            status = s.format == Fmt::None ? L"Unknown format" : upper_ext(s.format) + L" \u00B7 " + size_text(s.size);
        } else if (k->state == Card::Done) {
            status = k->saving ? L"Saving" : k->saved ? L"Saved \u00B7 " + size_text(k->size) : size_text(s.size) + L" \u2192 " + size_text(k->size);
            ink = k->saved ? theme.good : theme.text2;
            if (!k->save_error.empty()) {
                status = k->save_error;
                ink = theme.bad;
            }
        } else if (k->state == Card::Failed) {
            status = k->result.error;
            ink = theme.bad;
        } else if (k->state == Card::Idle) {
            status = L"Stopped";
        }
        const int status_w = std::min((int)(list.right - list.left) / 2, k && k->state == Card::Working ? ui.s(120) : c.width(Font::Small, status) + ui.s(4)), sx = list.right - in - status_w;
        c.text(Font::Body, c.middle(Font::Body, file_name(s.path), sx - list.left - 2 * in), RECT{list.left + in, ry, sx - in + ui.s(4), ry + row}, theme.text);
        if (k && k->state == Card::Working) {
            const double p = k->ticket ? k->ticket->progress.load() : 0;
            const bool waits = k->ticket && k->ticket->state == Ticket::Waiting;
            if (waits)
                c.text(Font::Small, L"Waiting", RECT{sx, ry, list.right - in, ry + row}, theme.text2, Align::Right);
            else
                ui.progress(RECT{sx, mid - ui.s(2), list.right - in, mid + ui.s(2)}, p > 0 ? p : -1);
        } else {
            c.text(Font::Small, status, RECT{sx, ry, list.right - in, ry + row}, ink, Align::Right);
        }
        Control q;
        q.id = control_id("row", id);
        q.role = Role::Item;
        q.r = RECT{list.left + ui.s(4), ry, list.right - ui.s(4), ry + row};
        q.name = file_name(s.path) + L", " + status;
        q.group = 2;
        q.click = [this, id] { select(id); };
        if (ui.put(std::move(q)).focus)
            ui.focus_ring(RECT{list.left + ui.s(6), ry + ui.s(2), list.right - ui.s(6), ry + row - ui.s(2)}, ui.s(4));
    }
    ui.clip = r;
    ui.area = 0;
    ui.scrollbar(RECT{list.left, list.top + ui.s(4), list.right - ui.s(4), list.bottom - ui.s(4)}, content, page_scroll_);

    if (panel) {
        const RECT side_r{list.right + m, list.top, r.right - m, list.bottom};
        const Fmt from = kinds.size() == 1 ? kinds[0] : Fmt::None;
        options_view(ui, RECT{side_r.left, side_r.top, side_r.right, side_r.top}, 0, from, batch_to_, batch_options_);
        c.fill(RECT{side_r.left - ui.s(4), side_r.bottom - ui.s(128), r.right, r.bottom}, theme.bg);
        int by = side_r.bottom - h;
        const RECT line{side_r.left, by, side_r.right, by + h};
        if (working) {
            ui.button(control_id("stop_all"), line, nullptr, L"Stop", Look::Normal, [this] {
                for (Source& s : sources_)
                    for (Card& k : s.cards)
                        if (k.to == batch_to_ && k.state == Card::Working)
                            stop(k);
            });
            by -= ui.s(24);
            ui.progress(RECT{line.left, by, line.right, by + ui.s(4)}, (done + failed + part) / (double)rows.size());
        } else {
            ui.button(control_id("again"), line, nullptr, L"Convert again", Look::Normal, [this] { start_batch(batch_to_); }, !saving);
            by -= h + ui.s(16);
            const int half = (line.right - line.left - gap) / 2;
            ui.button(control_id("save_all"), RECT{line.left, by, line.left + half, by + h}, nullptr, saving ? L"Saving..." : unsaved || !done ? L"Save all" : L"Saved", Look::Accent, [this] { save_batch(false); },
                      unsaved && !saving);
            ui.button(control_id("save_all_in"), RECT{line.right - half, by, line.right, by + h}, nullptr, L"Save in...", Look::Normal, [this] { save_batch(true); }, unsaved && !saving);
            by -= ui.s(4);
        }
    }
    std::wstring info = L"Choose a format for all of them";
    if (batch_to_ != Fmt::None) {
        info = working ? std::to_wstring(done + failed) + L" of " + std::to_wstring(rows.size()) + L" converted to " + upper_ext(batch_to_) : std::to_wstring(done) + L" converted to " + upper_ext(batch_to_);
        if (failed)
            info += L" \u00B7 " + std::to_wstring(failed) + L" failed";
    }
    ui.clip = r;
    ui.label(Font::Title, L"All " + std::to_wstring(sources_.size()) + L" files", RECT{r.left + m, r.top + ui.s(14), r.right - m, r.top + ui.s(42)}, theme.text);
    ui.label(Font::Body, info, RECT{r.left + m, r.top + ui.s(42), r.right - m, r.top + ui.s(62)}, theme.text2);
}
