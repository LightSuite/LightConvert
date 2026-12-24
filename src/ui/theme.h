#pragma once

#include "win.h"

struct Theme {
    bool dark = false;
    COLORREF bg, card, border, text, text2;
    COLORREF accent, on_accent; // follow the color chosen in Windows
    COLORREF control, hover, pressed;
    COLORREF good, bad;
};

enum class ThemeMode : int { System, Light, Dark };

Theme load_theme(ThemeMode mode);
void apply_window_theme(HWND hwnd, const Theme& theme); // title bar and menus

// t = 0 gives a, and t = 1 gives b.
COLORREF blend(COLORREF a, COLORREF b, double t);
