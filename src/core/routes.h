#pragma once

#include <vector>

#include "format.h"

enum class Engine : uint8_t { None, Image, ImagePdf, Svg, PdfRender, Table, Document, Media, Archive };

struct Route {
    Fmt from = Fmt::None;
    Fmt to = Fmt::None;
    Engine engine = Engine::None;
    bool heavy = false; // not converted until the user asks for it
};

// engine is Engine::None when there is no way from one to the other.
Route find_route(Fmt from, Fmt to);

// Every target, best ones first.
std::vector<Fmt> route_targets(Fmt from);

// The first ones, for the cards that appear when a file is opened.
std::vector<Fmt> suggested_targets(Fmt from, size_t count = 8);

// Targets that all the files share, in the order of the first one.
std::vector<Fmt> common_targets(const std::vector<Fmt>& from);
