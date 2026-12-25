#pragma once

#include "doc_util.h"

// Reads real web pages, with all their mistakes, and writes simple ones.

// All the tags of HTML, in order. Name, what kind it is and the style that it gives.
#define HTML_TAGS(T) \
    T(a, 0, 0) T(abbr, 0, 0) T(address, B, 0) T(annotation, S, 0) T(article, B, 0) T(aside, B, 0) T(audio, S, 0) T(b, 0, kBold) \
    T(base, V, 0) T(bdi, 0, 0) T(bdo, 0, 0) T(big, 0, 0) T(blockquote, B, 0) T(body, 0, 0) T(br, V, 0) T(button, S, 0) \
    T(canvas, S, 0) T(caption, B, 0) T(center, B, 0) T(cite, 0, kItalic) T(code, 0, kCode) T(col, V, 0) T(colgroup, B, 0) \
    T(data, 0, 0) T(datalist, S, 0) T(dd, B, 0) T(del, 0, kStrike) T(details, B, 0) T(dfn, 0, kItalic) T(dialog, B, 0) T(dir, B, 0) \
    T(div, B, 0) T(dl, B, 0) T(dt, B, kBold) T(em, 0, kItalic) T(embed, V, 0) T(fieldset, B, 0) T(figcaption, B, 0) T(figure, B, 0) \
    T(font, 0, 0) T(footer, B, 0) T(form, B, 0) T(frame, V, 0) T(frameset, B, 0) T(h1, B, 0) T(h2, B, 0) T(h3, B, 0) T(h4, B, 0) \
    T(h5, B, 0) T(h6, B, 0) T(head, 0, 0) T(header, B, 0) T(hgroup, B, 0) T(hr, V, 0) T(html, 0, 0) T(i, 0, kItalic) T(iframe, R, 0) \
    T(img, V, 0) T(input, V, 0) T(ins, 0, kUnderline) T(kbd, 0, kCode) T(label, 0, 0) T(legend, B, 0) T(li, B, 0) T(link, V, 0) \
    T(main, B, 0) T(map, 0, 0) T(mark, 0, 0) T(math, 0, 0) T(menu, B, 0) T(meta, V, 0) T(nav, S, 0) T(noembed, R, 0) T(noframes, R, 0) \
    T(noscript, S, 0) T(object, S, 0) T(ol, B, 0) T(optgroup, 0, 0) T(option, 0, 0) T(output, 0, 0) T(p, B, 0) T(param, V, 0) T(picture, 0, 0) \
    T(pre, B, 0) T(progress, S, 0) T(q, 0, 0) T(rp, 0, 0) T(rt, 0, 0) T(ruby, 0, 0) T(s, 0, kStrike) T(samp, 0, kCode) T(script, R, 0) \
    T(section, B, 0) T(select, S, 0) T(slot, 0, 0) T(small, 0, 0) T(source, V, 0) T(span, 0, 0) T(strike, 0, kStrike) T(strong, 0, kBold) \
    T(style, R, 0) T(sub, 0, kSub) T(summary, B, kBold) T(sup, 0, kSuper) T(svg, S, 0) T(table, B, 0) T(tbody, B, 0) T(td, B, 0) \
    T(template, S, 0) T(textarea, R, 0) T(tfoot, B, 0) T(th, B, 0) T(thead, B, 0) T(time, 0, 0) T(title, R, 0) T(tr, B, 0) T(track, V, 0) \
    T(tt, 0, kCode) T(u, 0, kUnderline) T(ul, B, 0) T(var, 0, kItalic) T(video, S, 0) T(wbr, V, 0) T(xmp, B, 0)

enum HtmlId : int16_t {
#define T(name, kind, style) Tag_##name,
    HTML_TAGS(T)
#undef T
    kHtmlTags
};

// A tag as it is in the page. It points to the text of the page.
struct HtmlTag {
    struct Attribute {
        const char* name;
        size_t name_size;
        const char* value;
        size_t value_size;
    };
    const char* name = nullptr;
    size_t name_size = 0;
    int id = -1; // HtmlId, -1 for the tags that HTML does not have
    bool close = false;
    std::vector<Attribute> attributes;

    const Attribute* find(const char* attribute) const;
    std::string get(const char* attribute) const; // decoded, "" if there is none
    uint8_t style() const;                        // SpanStyle that it gives to its text
    float points(const char* attribute) const;    // pixels to points
};

// p points to "<". Returns the end of the tag, or nullptr if this is not a tag.
const char* read_tag(const char* p, const char* end, HtmlTag* tag);

void read_html(const std::string& page, DocInput& in);

// HTML inside of another document. Returns the alignment that it leaves open.
uint8_t read_html_piece(const std::string& html, DocInput& in, uint8_t align);

// The encoding that the page says it has, in lower case, or "".
std::string html_charset(const uint8_t* data, size_t size);

// Returns what the sink has not received yet.
std::string write_html(const Doc& doc, const Stop& stop = nullptr, std::vector<std::wstring>* notes = nullptr, const TextSink& sink = nullptr);
