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

struct SvgPrepared {
    std::string xml;                 // empty when it is not SVG
    double width = 0, height = 0;    // size that the drawing asks for, in pixels
    std::vector<std::wstring> notes; // what was left out
    bool too_complex = false;        // it would take hours or all the memory, and xml is empty
};

SvgPrepared prepare_svg(const std::string& svg, const SvgOutline& outline, const std::function<bool()>& cancelled = nullptr);
