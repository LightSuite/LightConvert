#pragma once

#include <dwrite_1.h>

#include <string>

#include "image.h"
#include "win.h"

// Text styles of the window.
enum class Font : uint8_t { Title, Heading, Body, Strong, Small, Mono, Icon, IconSmall, IconBig, Count };

enum class Align : uint8_t { Left, Center, Right };

// Icons of Segoe Fluent Icons, that have the same codes in Segoe MDL2 Assets.
namespace icon {
inline constexpr wchar_t Add[] = L"\uE710", Close[] = L"\uE711", More[] = L"\uE712", Search[] = L"\uE721", Back[] = L"\uE72B", Down[] = L"\uE70D", Check[] = L"\uE73E", Warning[] = L"\uE7BA",
                         Options[] = L"\uE713", Folder[] = L"\uE838", Stop[] = L"\uE71A", Image[] = L"\uE8B9", Document[] = L"\uE8A5", Sheet[] = L"\uE80A", Audio[] = L"\uE8D6", Video[] = L"\uE714",
                         Archive[] = L"\uE7B8", Unknown[] = L"\uE9CE", Files[] = L"\uE8B7", Info[] = L"\uE946", Drop[] = L"\uE896";
}

// The window is painted here and goes to the screen in one copy. DirectWrite writes on the same
// memory, so text and shapes need no copies between them.
class Canvas {
public:
    bool set_dpi(int dpi); // creates the fonts
    int dpi() const { return dpi_; }
    int s(int logical) const { return MulDiv(logical, dpi_, 96); }

    bool begin(HDC like, int width, int height, COLORREF back);
    void copy_to(HDC dc, const RECT& r) const;
    void rest() { target_.reset(); } // gives the memory back until the next begin()
    HDC dc() const { return dc_; } // for icons

    void fill(const RECT& r, COLORREF c);
    void round(const RECT& r, int radius, COLORREF c);
    void box(const RECT& r, int radius, COLORREF fill, COLORREF edge); // edge of one logical pixel
    void bitmap(const Bitmap& b, int x, int y, bool checkers);         // transparent parts can show a pattern

    // One line, centered in height, ending in "..." when it does not fit.
    void text(Font f, const std::wstring& s, const RECT& r, COLORREF c, Align a = Align::Left);
    int width(Font f, const std::wstring& s);
    // Several lines. Gives the height used; measure_only does not draw.
    int paragraph(Font f, const std::wstring& s, const RECT& r, COLORREF c, bool measure_only = false, Align a = Align::Left, bool wrap = true);
    // The part that fits, with "..." in the middle, so the extension is seen.
    std::wstring middle(Font f, const std::wstring& s, int width);

private:
    Com<IDWriteTextLayout> layout(Font f, const std::wstring& s, float w, float h, Align a, bool wrap, bool dots);

    int dpi_ = 0;
    Com<IDWriteFactory> factory_;
    Com<IDWriteGdiInterop> interop_;
    Com<IDWriteRenderingParams> params_;
    Com<IDWriteTextFormat> fonts_[(int)Font::Count];
    Com<IDWriteInlineObject> dots_[(int)Font::Count];
    Com<IDWriteBitmapRenderTarget> target_;
    HDC dc_ = nullptr;
    uint32_t* px_ = nullptr;
    int w_ = 0, h_ = 0, stride_ = 0;
};
