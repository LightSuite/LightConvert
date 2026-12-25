#pragma once

#include <functional>
#include <string>
#include <vector>

// Direct2D draws SVG but ignores <style>, <text> and "href" without its prefix. This writes the
// same drawing with only what Direct2D understands.

struct SvgFont {
    std::string family;  // as CSS writes it: "Inter, 'Segoe UI', sans-serif"
    double size = 16;
    int weight = 400;
    bool italic = false;
};

// Gives the outline of a text as path data, with its baseline at 0,0, and how wide it is.
using SvgOutline = std::function<std::string(const std::string& utf8, const SvgFont& font, double* advance)>;

// Gives the pixels of a picture that is inside of the drawing, or 0 when it cannot be read.
using SvgImage = std::function<double(const std::string& data)>;

struct SvgPrepared {
    std::string xml;                 // empty when it is not SVG
    double width = 0, height = 0;    // size that the drawing asks for, in pixels
    std::vector<std::wstring> notes; // what was left out
    enum { Fine, TooComplex, BigImages } why = Fine; // it would take hours or all the memory, and xml is empty

    // What there is to draw, with every copy.
    double elements = 0, image_pixels = 0;
    double path = 0;     // adds the square of the bytes of each path, that is how its time grows
    bool unsure = false; // it has something that these numbers do not measure

    // True when it takes less than about half a second for sure.
    bool quick(int width, int height) const;
};

SvgPrepared prepare_svg(const std::string& svg, const SvgOutline& outline, const std::function<bool()>& cancelled = nullptr, const SvgImage& image = nullptr);
