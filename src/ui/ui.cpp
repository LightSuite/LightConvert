#include "ui.h"

#include <algorithm>
#include <cmath>

const Control* find_control(const std::vector<Control>& all, uint32_t id)
{
    for (const Control& c : all)
        if (c.id == id)
            return &c;
    return nullptr;
}

const Control* control_at(const std::vector<Control>& all, POINT p)
{
    for (size_t i = all.size(); i-- > 0;)
        if (all[i].role != Role::Text && PtInRect(&all[i].r, p))
            return all[i].enabled ? &all[i] : nullptr;
    return nullptr;
}

static bool stops(const Control& c) { return c.enabled && c.role != Role::Text; }

uint32_t next_stop(const std::vector<Control>& all, uint32_t from, int direction)
{
    std::vector<const Control*> list;
    int at = -1;
    for (const Control& c : all) {
        if (!stops(c))
            continue;
        if (!c.group || list.empty() || list.back()->group != c.group)
            list.push_back(&c);
        else if (c.on || c.id == from)
            list.back() = &c; // a group is entered by its chosen element
        if (c.id == from)
            at = (int)list.size() - 1;
    }
    if (list.empty())
        return 0;
    const int n = (int)list.size();
    return list[(size_t)(at < 0 ? (direction > 0 ? 0 : n - 1) : (at + direction + n) % n)]->id;
}

uint32_t next_in_group(const std::vector<Control>& all, uint32_t from, int direction)
{
    const Control* now = find_control(all, from);
    if (!now || !now->group)
        return from;
    uint32_t before = from;
    bool passed = false;
    for (const Control& c : all) {
        if (c.group != now->group || !stops(c))
            continue;
        if (passed)
            return c.id;
        if (c.id == from) {
            if (direction < 0)
                return before;
            passed = true;
        }
        before = c.id;
    }
    return from;
}

Ui::State Ui::put(Control control)
{
    const State st{hover == control.id && control.enabled, down == control.id && hover == control.id, show_focus && focus == control.id};
    if (control.role != Role::Text || !control.name.empty()) {
        // The keyboard and screen readers also reach what needs scrolling.
        control.area = area;
        control.whole = control.r;
        if (IntersectRect(&control.r, &control.whole, &clip) || area)
            controls.push_back(std::move(control));
    }
    return st;
}

COLORREF Ui::fill_for(const State& st, COLORREF normal) const
{
    return st.down ? blend(normal, t->text, 0.12) : st.hover ? blend(normal, t->text, 0.06) : normal;
}

void Ui::focus_ring(const RECT& r, int radius)
{
    // Two lines, so that one of them is seen on any background.
    const int a = s(2), w = std::max(1, s(2));
    const RECT out{r.left - a, r.top - a, r.right + a, r.bottom + a};
    (void)radius;
    for (int i = 0; i < 2; i++) {
        const RECT q = i ? RECT{out.left + w, out.top + w, out.right - w, out.bottom - w} : out;
        const int line = i ? std::max(1, s(1)) : w;
        const COLORREF color = i ? t->bg : t->text;
        c->fill(RECT{q.left, q.top, q.right, q.top + line}, color);
        c->fill(RECT{q.left, q.bottom - line, q.right, q.bottom}, color);
        c->fill(RECT{q.left, q.top, q.left + line, q.bottom}, color);
        c->fill(RECT{q.right - line, q.top, q.right, q.bottom}, color);
    }
}

int Ui::button_width(const wchar_t* glyph, const std::wstring& text) const
{
    return (text.empty() ? s(8) : c->width(Font::Strong, text) + s(28)) + (glyph ? s(24) : 0);
}

void Ui::button(uint32_t id, const RECT& r, const wchar_t* glyph, const std::wstring& text, Look look, std::function<void()> click, bool enabled, const std::wstring& name)
{
    Control k;
    k.id = id;
    k.r = r;
    k.name = name.empty() ? text : name;
    k.enabled = enabled;
    k.click = std::move(click);
    const State st = put(std::move(k));
    COLORREF ink = look == Look::Accent ? t->on_accent : t->text;
    if (!enabled)
        ink = blend(t->bg, t->text, 0.45);
    if (look == Look::Accent)
        c->round(r, s(4), enabled ? st.down ? blend(t->accent, t->bg, 0.2) : st.hover ? blend(t->accent, t->bg, 0.1) : t->accent : blend(t->bg, t->text, 0.12));
    else if (look == Look::Normal)
        c->box(r, s(4), fill_for(st, t->control), t->border);
    else if (st.hover || st.down)
        c->round(r, s(4), fill_for(st, t->bg));
    const int glyph_w = glyph ? s(16) : 0, gap = glyph && !text.empty() ? s(8) : 0, text_w = text.empty() ? 0 : std::min<int>(c->width(Font::Strong, text), r.right - r.left - s(16) - glyph_w - gap);
    int x = (r.left + r.right - glyph_w - gap - text_w) / 2;
    if (glyph)
        c->text(Font::Icon, glyph, RECT{x, r.top, x + glyph_w, r.bottom}, ink, Align::Center);
    x += glyph_w + gap;
    if (!text.empty())
        c->text(Font::Strong, text, RECT{x, r.top, x + text_w + 1, r.bottom}, ink);
    if (st.focus)
        focus_ring(r, s(4));
}

void Ui::toggle(uint32_t id, const RECT& r, const std::wstring& text, bool on, std::function<void()> click)
{
    Control k;
    k.id = id;
    k.role = Role::Toggle;
    k.r = r;
    k.name = text;
    k.on = on;
    k.click = std::move(click);
    const State st = put(std::move(k));
    const int h = s(20), w = s(40), y = (r.top + r.bottom - h) / 2;
    const RECT track{r.right - w, y, r.right, y + h};
    if (on)
        c->round(track, h / 2, st.hover ? blend(t->accent, t->bg, 0.1) : t->accent);
    else
        c->box(track, h / 2, fill_for(st, t->control), blend(t->bg, t->text, 0.55));
    const int d = s(12), m = (h - d) / 2, x = on ? track.right - m - d : track.left + m;
    c->round(RECT{x, y + m, x + d, y + m + d}, d / 2, on ? t->on_accent : t->text2);
    c->text(Font::Body, text, RECT{r.left, r.top, track.left - s(8), r.bottom}, t->text);
    if (st.focus)
        focus_ring(r, s(4));
}

void Ui::slider(uint32_t id, const RECT& r, const std::wstring& name, double at, double min, double max, double step, std::function<void(double)> slide)
{
    Control k;
    k.id = id;
    k.role = Role::Slider;
    k.r = r;
    k.name = name;
    k.at = at;
    k.min = min;
    k.max = max;
    k.step = step;
    k.slide = std::move(slide);
    const State st = put(std::move(k));
    const int d = s(18), y = (r.top + r.bottom) / 2, x = r.left + (int)((r.right - r.left - d) * (at - min) / (max - min)), h = s(4);
    c->round(RECT{r.left, y - h / 2, r.right, y + h - h / 2}, h / 2, blend(t->bg, t->text, 0.45));
    c->round(RECT{r.left, y - h / 2, x + d / 2, y + h - h / 2}, h / 2, t->accent);
    c->box(RECT{x, y - d / 2, x + d, y + d - d / 2}, d / 2, t->control, t->border);
    const int in = st.hover || down == id ? s(12) : s(10);
    c->round(RECT{x + (d - in) / 2, y - in / 2, x + (d + in) / 2, y + in - in / 2}, in / 2, t->accent);
    if (st.focus)
        focus_ring(r, s(4));
}

void Ui::choice(uint32_t id, const RECT& r, const std::wstring& name, const std::wstring& value, std::function<void()> click)
{
    Control k;
    k.id = id;
    k.role = Role::Choice;
    k.r = r;
    k.name = name;
    k.value = value;
    k.click = std::move(click);
    const State st = put(std::move(k));
    c->box(r, s(4), fill_for(st, t->control), t->border);
    c->text(Font::Body, value, RECT{r.left + s(12), r.top, r.right - s(32), r.bottom}, t->text);
    c->text(Font::IconSmall, icon::Down, RECT{r.right - s(28), r.top, r.right - s(12), r.bottom}, t->text2, Align::Center);
    if (st.focus)
        focus_ring(r, s(4));
}

void Ui::field(uint32_t id, const RECT& r, const std::wstring& name, const std::wstring& value, const std::wstring& hint, std::function<void(const std::wstring&)> edit, bool secret, const wchar_t* glyph)
{
    Control k;
    k.id = id;
    k.role = Role::Field;
    k.r = r;
    k.name = name;
    k.value = value;
    k.hint = hint;
    k.edit = std::move(edit);
    k.secret = secret;
    const int in = s(18), y = (r.top + r.bottom - in) / 2;
    k.text_r = RECT{r.left + s(12) + (glyph ? s(24) : 0), y, r.right - s(8), y + in};
    const RECT text_r = k.text_r;
    const State st = put(std::move(k));
    const bool active = editing == id;
    c->box(r, s(4), active ? t->control : fill_for(st, t->control), t->border);
    // The line below says that it can be written on.
    c->fill(RECT{r.left + s(3), r.bottom - (active ? s(2) : std::max(1, s(1))), r.right - s(3), r.bottom}, active ? t->accent : blend(t->bg, t->text, 0.5));
    if (glyph)
        c->text(Font::Icon, glyph, RECT{r.left + s(10), r.top, r.left + s(28), r.bottom}, t->text2, Align::Center);
    if (!active) {
        const std::wstring shown = secret ? std::wstring(value.size(), L'\u2022') : value;
        c->text(Font::Body, value.empty() ? hint : shown, RECT{text_r.left, r.top, text_r.right, r.bottom}, value.empty() ? t->text2 : t->text);
    }
    if (st.focus && !active)
        focus_ring(r, s(4));
}

void Ui::label(Font f, const std::wstring& text, const RECT& r, COLORREF color, Align a)
{
    Control k;
    k.id = control_id("label", (uint32_t)controls.size());
    k.role = Role::Text;
    k.r = r;
    k.name = text;
    put(std::move(k));
    c->text(f, text, r, color, a);
}

void Ui::progress(const RECT& r, double done)
{
    const int radius = (r.bottom - r.top) / 2, w = r.right - r.left;
    c->round(r, radius, blend(t->bg, t->text, 0.18));
    if (done < 0) {
        const int part = w / 3, x = (int)((GetTickCount64() / 4) % (ULONGLONG)(w + part)) - part;
        c->round(RECT{std::max<long>(r.left, r.left + x), r.top, std::min<long>(r.right, r.left + x + part), r.bottom}, radius, t->accent);
    } else {
        c->round(RECT{r.left, r.top, r.left + std::max<int>(r.bottom - r.top, (int)(w * std::min(1.0, done))), r.bottom}, radius, t->accent);
    }
}

void Ui::scrollbar(const RECT& a, int content, int offset)
{
    const int h = a.bottom - a.top;
    if (content <= h || h <= 0)
        return;
    const int thumb = std::max(s(32), (int)((int64_t)h * h / content)), y = a.top + (int)((int64_t)(h - thumb) * offset / (content - h));
    c->round(RECT{a.right - s(4), y, a.right, y + thumb}, s(2), blend(t->bg, t->text, 0.45));
}
