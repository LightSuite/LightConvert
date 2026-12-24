#include "main_window.h"

#include "win.h"

#include <commctrl.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>

#include "accessibility.h"
#include "app.h"
#include "app_version.h"

namespace {

const wchar_t kClass[] = L"LightSuite.LightConvert";
const UINT_PTR kMotionTimer = 1;
constexpr UINT_PTR kRestTimer = 2;

struct Window {
    HWND hwnd = nullptr, edit = nullptr;
    Canvas canvas;
    Ui ui;
    std::unique_ptr<App> app;
    HFONT edit_font = nullptr;
    HBRUSH edit_brush = nullptr;
    bool tracking = false, moving = false, setting_text = false, in_menu = false;

    bool create(const std::vector<std::wstring>& files);
    LRESULT message(UINT m, WPARAM w, LPARAM l);
    void paint();
    void relayout();
    void set_dpi(int dpi);
    void colors();

    // Input
    void hover_at(POINT p);
    void press(POINT p);
    void release(POINT p);
    void slide_to(int x);
    void activate(uint32_t id);
    void focus(uint32_t id, bool from_keyboard);
    bool key(UINT vk);
    void scroll_to_focus();

    // Text is written in a real edit control, so everything that Windows does with text works.
    void begin_edit(const Control& c);
    void end_edit();
    void place_edit();

    int show_menu(const RECT& at, const std::vector<std::wstring>& items, int now);
};

Window* g_window = nullptr;

void Window::paint()
{
    PAINTSTRUCT ps;
    const HDC dc = BeginPaint(hwnd, &ps);
    RECT r;
    GetClientRect(hwnd, &r);
    if (canvas.begin(dc, r.right, r.bottom, app->theme.bg)) {
        app->frame(ui, r.right, r.bottom);
        canvas.copy_to(dc, r);
    }
    EndPaint(hwnd, &ps);
    // A big window needs 15 MB to paint. Each paint draws everything, so a quiet one needs nothing.
    SetTimer(hwnd, kRestTimer, 1000, nullptr);
    place_edit();
    accessibility_changed();

    const bool moves = app->busy();
    if (moves != moving) {
        moving = moves;
        moves ? (void)SetTimer(hwnd, kMotionTimer, 50, nullptr) : (void)KillTimer(hwnd, kMotionTimer);
    }
    // What is below the mouse can be another control now.
    POINT p;
    GetCursorPos(&p);
    ScreenToClient(hwnd, &p);
    if (tracking && !ui.down)
        hover_at(p);
}

// Paints now: the next step needs the new controls.
void Window::relayout()
{
    InvalidateRect(hwnd, nullptr, FALSE);
    UpdateWindow(hwnd);
}

void Window::set_dpi(int dpi)
{
    canvas.set_dpi(dpi);
    if (edit_font)
        DeleteObject(edit_font);
    edit_font = CreateFontW(-MulDiv(14, dpi, 96), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    SendMessageW(edit, WM_SETFONT, reinterpret_cast<WPARAM>(edit_font), TRUE);
}

void Window::colors()
{
    if (edit_brush)
        DeleteObject(edit_brush);
    edit_brush = CreateSolidBrush(app->theme.control);
    InvalidateRect(edit, nullptr, TRUE);
}

void Window::hover_at(POINT p)
{
    const Control* c = control_at(ui.controls, p);
    const uint32_t id = c ? c->id : 0;
    if (id != ui.hover) {
        ui.hover = id;
        InvalidateRect(hwnd, nullptr, FALSE);
    }
}

void Window::slide_to(int x)
{
    const Control* c = find_control(ui.controls, ui.down);
    if (!c || c->role != Role::Slider)
        return;
    const int d = canvas.s(18);
    const double k = std::max(0.0, std::min(1.0, (double)(x - c->r.left - d / 2) / std::max(1L, c->r.right - c->r.left - d)));
    const auto slide = c->slide;
    slide(c->min + k * (c->max - c->min));
    InvalidateRect(hwnd, nullptr, FALSE);
}

void Window::activate(uint32_t id)
{
    const Control* c = find_control(ui.controls, id);
    if (!c || !c->enabled)
        return;
    if (c->role == Role::Field) {
        begin_edit(*c);
        return;
    }
    const auto click = c->click; // the action can replace the list of controls
    if (click)
        click();
    InvalidateRect(hwnd, nullptr, FALSE);
}

void Window::press(POINT p)
{
    const Control* c = control_at(ui.controls, p);
    end_edit();
    SetFocus(hwnd);
    ui.show_focus = false;
    ui.down = c ? c->id : 0;
    if (!c)
        return;
    ui.focus = c->id;
    SetCapture(hwnd);
    if (c->role == Role::Field)
        begin_edit(*c);
    else
        slide_to(p.x);
    InvalidateRect(hwnd, nullptr, FALSE);
}

void Window::release(POINT p)
{
    const uint32_t id = ui.down;
    ui.down = 0;
    ReleaseCapture();
    const Control* c = control_at(ui.controls, p);
    if (c && c->id == id && c->role != Role::Slider && c->role != Role::Field)
        activate(id);
    InvalidateRect(hwnd, nullptr, FALSE);
}

void Window::focus(uint32_t id, bool from_keyboard)
{
    ui.focus = id;
    ui.show_focus = from_keyboard;
    const Control* c = find_control(ui.controls, id);
    if (c && c->role == Role::Field)
        begin_edit(*c);
    else
        end_edit();
    InvalidateRect(hwnd, nullptr, FALSE);
}

void Window::scroll_to_focus()
{
    const Control* c = find_control(ui.controls, ui.focus);
    if (c)
        app->reveal(*c);
    relayout();
}

bool Window::key(UINT vk)
{
    const bool shift = GetKeyState(VK_SHIFT) < 0, ctrl = GetKeyState(VK_CONTROL) < 0;
    const Control* c = find_control(ui.controls, ui.focus);
    if (vk == VK_TAB && !ctrl) {
        focus(next_stop(ui.controls, ui.focus, shift ? -1 : 1), true);
        scroll_to_focus();
        return true;
    }
    if (c && !ctrl) {
        const int direction = vk == VK_LEFT || vk == VK_UP ? -1 : vk == VK_RIGHT || vk == VK_DOWN ? 1 : 0;
        if (direction && c->role == Role::Slider) {
            const auto slide = c->slide;
            slide(std::max(c->min, std::min(c->max, c->at + direction * (c->step > 0 ? c->step : (c->max - c->min) / 20))));
            relayout();
            return true;
        }
        if (direction && c->group) {
            const uint32_t next = next_in_group(ui.controls, ui.focus, direction);
            const bool choose = c->role == Role::Item && c->group == 1;
            focus(next, true);
            scroll_to_focus();
            if (choose)
                activate(next);
            return true;
        }
        if ((vk == VK_RETURN || vk == VK_SPACE) && c->role != Role::Slider) {
            ui.show_focus = true;
            activate(ui.focus);
            return true;
        }
    }
    if (vk == VK_PRIOR || vk == VK_NEXT) {
        RECT r;
        GetClientRect(hwnd, &r);
        app->wheel(POINT{r.right - 1, r.bottom / 2}, vk == VK_PRIOR ? 480 : -480);
        return true;
    }
    return app->key(vk);
}

// ---- Text fields ----

void Window::begin_edit(const Control& c)
{
    if (ui.editing == c.id)
        return;
    end_edit();
    ui.editing = c.id;
    ui.focus = c.id;
    setting_text = true;
    SendMessageW(edit, EM_SETPASSWORDCHAR, c.secret ? 0x2022 : 0, 0);
    SetWindowTextW(edit, c.value.c_str());
    setting_text = false;
    place_edit();
    ShowWindow(edit, SW_SHOWNA);
    SetFocus(edit);
    SendMessageW(edit, EM_SETSEL, 0, -1);
    InvalidateRect(hwnd, nullptr, FALSE);
}

void Window::end_edit()
{
    if (!ui.editing)
        return;
    ui.editing = 0;
    const bool had = GetFocus() == edit;
    ShowWindow(edit, SW_HIDE);
    if (had)
        SetFocus(hwnd);
    InvalidateRect(hwnd, nullptr, FALSE);
}

// Follows its field, that can move or disappear.
void Window::place_edit()
{
    if (!ui.editing)
        return;
    const Control* c = find_control(ui.controls, ui.editing);
    if (!c) {
        end_edit();
        return;
    }
    RECT now;
    GetWindowRect(edit, &now);
    MapWindowPoints(nullptr, hwnd, reinterpret_cast<POINT*>(&now), 2);
    if (!EqualRect(&now, &c->text_r))
        MoveWindow(edit, c->text_r.left, c->text_r.top, c->text_r.right - c->text_r.left, c->text_r.bottom - c->text_r.top, TRUE);
}

LRESULT CALLBACK edit_proc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR)
{
    Window& win = *g_window;
    if (m == WM_KEYDOWN) {
        if (w == VK_TAB)
            return win.key(VK_TAB), 0;
        if (w == VK_RETURN || w == VK_ESCAPE) {
            const bool filter = win.ui.editing == control_id("filter");
            win.end_edit();
            if (w == VK_ESCAPE && filter)
                win.app->key(VK_ESCAPE);
            return 0;
        }
    }
    if (m == WM_CHAR && (w == L'\t' || w == L'\r' || w == 27)) // no beep
        return 0;
    if (m == WM_MOUSEWHEEL)
        return SendMessageW(win.hwnd, m, w, l);
    return DefSubclassProc(h, m, w, l);
}

// ---- Menus ----

// First letter: 1 is a title, 2 has a mark. "-" is a line.
int Window::show_menu(const RECT& at, const std::vector<std::wstring>& items, int now)
{
    const HMENU menu = CreatePopupMenu();
    const int half = items.size() > 24 ? (int)items.size() / 2 : 0;
    for (size_t i = 0; i < items.size(); i++) {
        const std::wstring& s = items[i];
        const bool title = s[0] == 1, mark = s[0] == 2 || (int)i == now;
        UINT flags = s == L"-" ? MF_SEPARATOR : MF_STRING;
        flags |= title ? MF_GRAYED : mark ? MF_CHECKED : 0;
        flags |= half && (int)i == half ? MF_MENUBARBREAK : 0;
        AppendMenuW(menu, flags, i + 1, s.c_str() + (s[0] < 3 ? 1 : 0));
    }
    POINT p{at.left, at.bottom};
    RECT avoid = at;
    ClientToScreen(hwnd, &p);
    MapWindowPoints(hwnd, nullptr, reinterpret_cast<POINT*>(&avoid), 2);
    TPMPARAMS place{sizeof place, avoid};
    ui.hover = ui.down = 0;
    in_menu = true;
    const int i = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_VERTICAL, p.x, p.y, hwnd, &place);
    in_menu = false;
    DestroyMenu(menu);
    return i - 1;
}

// ---- Window ----

LRESULT Window::message(UINT m, WPARAM w, LPARAM l)
{
    const POINT p{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
    switch (m) {
    case WM_PAINT: paint(); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_SIZE:
        if (w != SIZE_MINIMIZED)
            relayout();
        return 0;
    case WM_DPICHANGED: {
        const RECT& r = *reinterpret_cast<const RECT*>(l);
        set_dpi(LOWORD(w));
        SetWindowPos(hwnd, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
        relayout();
        return 0;
    }
    case WM_GETMINMAXINFO: {
        const int dpi = (int)GetDpiForWindow(hwnd);
        reinterpret_cast<MINMAXINFO*>(l)->ptMinTrackSize = POINT{MulDiv(820, dpi, 96), MulDiv(560, dpi, 96)};
        return 0;
    }
    case WM_SETTINGCHANGE:
        if (l && !lstrcmpW(reinterpret_cast<const wchar_t*>(l), L"ImmersiveColorSet")) {
            app->apply_theme();
            colors();
        }
        return 0;
    case WM_SYSCOLORCHANGE: // high contrast
        app->apply_theme();
        colors();
        break;
    case WM_MOUSEMOVE:
        if (!tracking) {
            TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, hwnd, 0};
            tracking = TrackMouseEvent(&t);
        }
        hover_at(p);
        if (ui.down)
            slide_to(p.x);
        return 0;
    case WM_MOUSELEAVE:
        tracking = false;
        if (ui.hover) {
            ui.hover = 0;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK: press(p); return 0;
    case WM_LBUTTONUP: release(p); return 0;
    case WM_CAPTURECHANGED:
        ui.down = 0;
        return 0;
    case WM_XBUTTONUP:
        if (GET_XBUTTON_WPARAM(w) == XBUTTON1)
            app->key(VK_BROWSER_BACK);
        return TRUE;
    case WM_MOUSEWHEEL: {
        POINT q = p;
        ScreenToClient(hwnd, &q);
        app->wheel(q, GET_WHEEL_DELTA_WPARAM(w));
        return 0;
    }
    case WM_SETCURSOR:
        if (LOWORD(l) == HTCLIENT && reinterpret_cast<HWND>(w) == hwnd) {
            const Control* c = find_control(ui.controls, ui.hover);
            SetCursor(LoadCursorW(nullptr, c && c->role == Role::Field ? IDC_IBEAM : IDC_ARROW));
            return TRUE;
        }
        break;
    case WM_KEYDOWN:
        if (key((UINT)w))
            return 0;
        break;
    case WM_TIMER:
        if (w == kRestTimer) {
            KillTimer(hwnd, kRestTimer);
            canvas.rest();
            return 0;
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_COMMAND:
        if (HIWORD(w) == EN_CHANGE && !setting_text && ui.editing) {
            const Control* c = find_control(ui.controls, ui.editing);
            if (c && c->edit) {
                std::wstring text((size_t)GetWindowTextLengthW(edit) + 1, 0);
                text.resize((size_t)GetWindowTextW(edit, &text[0], (int)text.size()));
                const auto change = c->edit;
                change(text);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        }
        return 0;
    case WM_CTLCOLOREDIT:
        SetTextColor(reinterpret_cast<HDC>(w), app->theme.text);
        SetBkColor(reinterpret_cast<HDC>(w), app->theme.control);
        return reinterpret_cast<LRESULT>(edit_brush);
    case WM_DROPFILES: {
        const HDROP drop = reinterpret_cast<HDROP>(w);
        std::vector<std::wstring> paths;
        for (UINT i = 0, n = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0); i < n; i++) {
            std::wstring path(DragQueryFileW(drop, i, nullptr, 0) + 1, 0);
            path.resize(DragQueryFileW(drop, i, &path[0], (UINT)path.size()));
            paths.push_back(path);
        }
        DragFinish(drop);
        app->add_paths(std::move(paths));
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_GETOBJECT: {
        const LRESULT r = accessibility_object(w, l);
        if (r)
            return r;
        break;
    }
    case App::WM_APP_TASK: app->run_posted(reinterpret_cast<void*>(l)); return 0;
    case WM_ENDSESSION:
        if (!w)
            return 0;
        if (app->saving())
            ShutdownBlockReasonCreate(hwnd, L"Saving your files");
        [[fallthrough]];
    case WM_CLOSE: {
        if (in_menu && m == WM_CLOSE) { // the menu still uses the state of the window
            EndMenu();
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
            return 0;
        }
        if (!IsWindowEnabled(hwnd) && m == WM_CLOSE) // so does a dialog
            return 0;
        WINDOWPLACEMENT place{};
        place.length = sizeof place;
        GetWindowPlacement(hwnd, &place);
        app->settings.window = place.rcNormalPosition;
        app->settings.maximized = place.showCmd == SW_SHOWMAXIMIZED;
        // It goes away at once, even if a file is still being saved.
        ShowWindow(hwnd, SW_HIDE);
        accessibility_end();
        app.reset();
        DestroyWindow(hwnd);
        return 0;
    }
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(hwnd, m, w, l);
}

LRESULT CALLBACK window_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (!g_window || !g_window->app)
        return m == WM_DESTROY ? (PostQuitMessage(0), 0) : DefWindowProcW(h, m, w, l);
    return g_window->message(m, w, l);
}

bool Window::create(const std::vector<std::wstring>& files)
{
    const HINSTANCE module = GetModuleHandleW(nullptr);
    WNDCLASSEXW c{};
    c.cbSize = sizeof c;
    c.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    c.lpfnWndProc = window_proc;
    c.hInstance = module;
    c.lpszClassName = kClass;
    c.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    c.hIcon = static_cast<HICON>(LoadImageW(module, MAKEINTRESOURCEW(101), IMAGE_ICON, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), 0));
    c.hIconSm = static_cast<HICON>(LoadImageW(module, MAKEINTRESOURCEW(101), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
    if (!RegisterClassExW(&c))
        return false;
    hwnd = CreateWindowExW(0, kClass, L"LightConvert v" LIGHTCONVERT_VERSION_WIDE, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, 100, 100, nullptr, nullptr, module, nullptr);
    edit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL, 0, 0, 10, 10, hwnd, nullptr, module, nullptr);
    if (!hwnd || !edit)
        return false;
    SetWindowSubclass(edit, edit_proc, 1, 0);
    app.reset(new App(hwnd));
    app->repaint = [this] { InvalidateRect(hwnd, nullptr, FALSE); };
    app->focus_control = [this](uint32_t id) {
        relayout();
        focus(id, false);
    };
    app->menu = [this](const RECT& at, const std::vector<std::wstring>& items, int now) { return show_menu(at, items, now); };
    ui.c = &canvas;

    // Where it was, if that is still on a screen.
    RECT r = app->settings.window;
    const bool known = r.right - r.left > 200 && r.bottom - r.top > 200 && MonitorFromRect(&r, MONITOR_DEFAULTTONULL);
    if (!known) {
        MONITORINFO mi{};
        mi.cbSize = sizeof mi;
        GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY), &mi);
        const int dpi = (int)GetDpiForWindow(hwnd);
        const RECT& a = mi.rcWork;
        const int w = std::min<int>(MulDiv(1180, dpi, 96), a.right - a.left), h = std::min<int>(MulDiv(780, dpi, 96), a.bottom - a.top);
        r = RECT{(a.left + a.right - w) / 2, (a.top + a.bottom - h) / 2, (a.left + a.right + w) / 2, (a.top + a.bottom + h) / 2};
    }
    WINDOWPLACEMENT place{};
    place.length = sizeof place;
    place.rcNormalPosition = r;
    place.showCmd = SW_HIDE;
    SetWindowPlacement(hwnd, &place);
    set_dpi((int)GetDpiForWindow(hwnd));
    app->apply_theme();
    colors();
    DragAcceptFiles(hwnd, TRUE);
    if (!files.empty())
        app->add_paths(files);
    ShowWindow(hwnd, known && app->settings.maximized ? SW_SHOWMAXIMIZED : SW_SHOWDEFAULT);
    UpdateWindow(hwnd);
    return true;
}

// Screen readers use the same controls as the mouse and the keyboard.
const AccessibilityHost kHost = {
    []() -> const std::vector<Control>& { return g_window->ui.controls; },
    [](uint32_t id) { g_window->activate(id); },
    [](uint32_t id, double v) {
        const Control* c = find_control(g_window->ui.controls, id);
        if (c && c->slide) {
            const auto slide = c->slide;
            slide(std::max(c->min, std::min(c->max, v)));
            InvalidateRect(g_window->hwnd, nullptr, FALSE);
        }
    },
    [](uint32_t id, const std::wstring& v) {
        const Control* c = find_control(g_window->ui.controls, id);
        if (c && c->edit) {
            const auto change = c->edit;
            change(v);
            InvalidateRect(g_window->hwnd, nullptr, FALSE);
        }
    },
    [](uint32_t id) {
        g_window->focus(id, true);
        g_window->scroll_to_focus();
    },
    []() { return g_window->ui.focus; },
};

} // namespace

int run_window(const std::vector<std::wstring>& files)
{
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    {
        Window w;
        g_window = &w;
        if (!w.create(files))
            return 1;
        accessibility_begin(w.hwnd, kHost);
        MSG m;
        while (GetMessageW(&m, nullptr, 0, 0) > 0) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        g_window = nullptr;
    }
    if (SUCCEEDED(com))
        CoUninitialize();
    return 0;
}
