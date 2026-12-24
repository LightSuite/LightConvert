// Adapted from LightCleaner (MIT, Daniel Khadour).
#include "theme.h"

#include <cmath>

COLORREF blend(COLORREF a, COLORREF b, double t)
{
    const auto mix = [t](int x, int y) { return (int)std::lround(x + (y - x) * t); };
    return RGB(mix(GetRValue(a), GetRValue(b)), mix(GetGValue(a), GetGValue(b)), mix(GetBValue(a), GetBValue(b)));
}

static double luminance(COLORREF c)
{
    const auto linear = [](int v) {
        const double s = v / 255.0;
        return s <= 0.03928 ? s / 12.92 : std::pow((s + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * linear(GetRValue(c)) + 0.7152 * linear(GetGValue(c)) + 0.0722 * linear(GetBValue(c));
}

static double contrast(COLORREF a, COLORREF b)
{
    const double x = luminance(a), y = luminance(b);
    return (std::fmax(x, y) + 0.05) / (std::fmin(x, y) + 0.05);
}

Theme load_theme(ThemeMode mode)
{
    DWORD light = 1, size = sizeof light;
    if (mode == ThemeMode::System)
        RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size);
    Theme t;
    HIGHCONTRASTW high{};
    high.cbSize = sizeof high;
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof high, &high, 0) && high.dwFlags & HCF_HIGHCONTRASTON) {
        // Only the colors that the user chose.
        t.bg = t.card = t.control = GetSysColor(COLOR_WINDOW);
        t.border = t.text = t.text2 = t.good = t.bad = GetSysColor(COLOR_WINDOWTEXT);
        t.accent = GetSysColor(COLOR_HIGHLIGHT);
        t.on_accent = GetSysColor(COLOR_HIGHLIGHTTEXT);
        t.dark = luminance(t.bg) < 0.5;
        return t;
    }
    t.dark = mode == ThemeMode::Dark || (mode == ThemeMode::System && !light);
    if (t.dark) {
        t.bg = RGB(32, 32, 32);
        t.card = RGB(43, 43, 43);
        t.border = RGB(62, 62, 62);
        t.text = RGB(255, 255, 255);
        t.text2 = RGB(196, 196, 196);
        t.accent = RGB(76, 194, 255);
        t.control = RGB(55, 55, 55);
        t.good = RGB(52, 211, 153);
        t.bad = RGB(255, 133, 133);
    } else {
        t.bg = RGB(243, 243, 243);
        t.card = RGB(252, 252, 252);
        t.border = RGB(222, 222, 222);
        t.text = RGB(26, 26, 26);
        t.text2 = RGB(92, 92, 92);
        t.accent = RGB(0, 95, 184);
        t.control = RGB(255, 255, 255);
        t.good = RGB(4, 120, 87);
        t.bad = RGB(185, 28, 28);
    }
    // Windows keeps lighter and darker variants of the accent for each theme.
    BYTE palette[32];
    DWORD bytes = sizeof palette;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent", L"AccentPalette", RRF_RT_REG_BINARY, nullptr, palette, &bytes) == ERROR_SUCCESS &&
        bytes == 32) {
        const BYTE* c = palette + (t.dark ? 1 : 4) * 4;
        t.accent = RGB(c[0], c[1], c[2]);
    }
    // The accent is also used for thin marks, so it must stand out from the background.
    for (int i = 0; i < 10 && contrast(t.accent, t.bg) < 3.5; i++)
        t.accent = blend(t.accent, t.text, 0.12);
    t.on_accent = contrast(t.accent, RGB(255, 255, 255)) >= 4.5 ? RGB(255, 255, 255) : RGB(0, 0, 0);
    return t;
}

void apply_window_theme(HWND hwnd, const Theme& t)
{
    static const auto dwm = system_function_as<HRESULT(WINAPI*)(HWND, DWORD, const void*, DWORD)>(L"dwmapi.dll", "DwmSetWindowAttribute");
    const auto set = [hwnd](DWORD attribute, DWORD value) {
        if (dwm)
            dwm(hwnd, attribute, &value, sizeof value);
    };
    set(20, t.dark); // DWMWA_USE_IMMERSIVE_DARK_MODE
    set(35, t.bg);   // DWMWA_CAPTION_COLOR, Windows 11
    set(36, t.text); // DWMWA_TEXT_COLOR, Windows 11

    // Menus of the system follow the theme through two functions without a name.
    const HMODULE ux = GetModuleHandleW(L"uxtheme.dll");
    if (ux) {
        const auto mode = reinterpret_cast<int(WINAPI*)(int)>(reinterpret_cast<void*>(GetProcAddress(ux, MAKEINTRESOURCEA(135)))); // SetPreferredAppMode
        const auto flush = reinterpret_cast<void(WINAPI*)()>(reinterpret_cast<void*>(GetProcAddress(ux, MAKEINTRESOURCEA(136))));  // FlushMenuThemes
        if (mode && flush) {
            mode(t.dark ? 2 : 3);
            flush();
        }
    }
}
