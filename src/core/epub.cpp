#include "epub.h"

#include <algorithm>
#include <cstring>

#include "html.h"
#include "text.h"
#include "xml.h"
#include "zip.h"

static const uint64_t kMostList = 16u << 20;   // bytes of the list of files
static const uint64_t kMostStyles = 4u << 20;  // of all the style sheets
static const uint64_t kMostPages = 160u << 20; // of all the pages
static const uint64_t kMostPicture = 64u << 20;
static const size_t kMostFiles = 200000;

static std::string lower(std::string s)
{
    for (char& c : s)
        if (c >= 'A' && c <= 'Z')
            c |= 32;
    return s;
}

static bool blank(char c) { return c == ' ' || (c >= '\t' && c <= '\r'); }

static std::string trim(const std::string& s)
{
    size_t from = 0, to = s.size();
    while (from < to && blank(s[from]))
        from++;
    while (to > from && blank(s[to - 1]))
        to--;
    return s.substr(from, to - from);
}

static bool has_word(const std::string& list, const char* word)
{
    const size_t n = strlen(word);
    for (size_t at = 0; (at = list.find(word, at)) != std::string::npos; at++)
        if ((!at || blank(list[at - 1])) && (at + n == list.size() || blank(list[at + n])))
            return true;
    return false;
}

namespace {

class EpubReader {
public:
    EpubReader(const EpubRead& what, DocInput& in) : what_(what), in_(in) {}
    bool run(const void* data, size_t size, std::wstring* error);

private:
    struct File {
        std::string path, type, properties;
    };

    const ZipEntry* find(const std::string& path) const;
    bool part(const std::string& path, std::string* out, uint64_t limit);
    bool list(const std::string& path);
    bool locked();
    void styles(const std::string& css);
    std::string style_of(const HtmlTag& tag) const;
    std::string link(const std::string& url, size_t page) const;
    std::string rewrite(const std::string& page, size_t number);

    const EpubRead& what_;
    DocInput& in_;
    ZipReader zip_;
    Names places_; // of each entry, by its name in lower case. -1 when there are two
    std::vector<File> files_, pages_;
    Names pages_by_path_;
    std::map<std::string, std::string> styles_;
    size_t styles_size_ = 0;
};

// "OEBPS/text/" and "../images/a%20b.jpg" to "OEBPS/images/a b.jpg".
std::string join(const std::string& folder, const std::string& url)
{
    const std::string s = unescape_url(url.substr(0, url.find_first_of("?#")));
    std::string out = !s.empty() && s[0] == '/' ? "" : folder;
    for (size_t at = 0; at < s.size();) {
        const size_t end = std::min(s.find('/', at), s.size());
        const size_t n = end - at;
        if (n == 2 && s[at] == '.' && s[at + 1] == '.') {
            const size_t up = out.size() < 2 ? std::string::npos : out.rfind('/', out.size() - 2);
            out.resize(up == std::string::npos ? 0 : up + 1);
        } else if (n && !(n == 1 && s[at] == '.')) {
            out.append(s, at, n);
            if (end < s.size())
                out += '/';
        }
        at = end + 1;
    }
    return out;
}

std::string folder_of(const std::string& path)
{
    const size_t slash = path.rfind('/');
    return slash == std::string::npos ? "" : path.substr(0, slash + 1);
}

// "http:", "mailto:" and so on
bool has_scheme(const std::string& url)
{
    const size_t at = url.find_first_of(":/?#");
    return !url.compare(0, 2, "//") || (at != std::string::npos && at && url[at] == ':');
}

const ZipEntry* EpubReader::find(const std::string& path) const
{
    const auto i = places_.find(lower(path));
    const ZipEntry* e = i == places_.end() || i->second < 0 ? nullptr : &zip_.entries()[(size_t)i->second];
    return e && zip_.agrees(*e) ? e : nullptr;
}

bool EpubReader::part(const std::string& path, std::string* out, uint64_t limit)
{
    out->clear();
    const ZipEntry* e = find(path);
    return e && e->size <= limit && zip_.extract(*e, out, limit) == ZipStatus::Ok;
}

// The files of the book, and the order of the pages.
bool EpubReader::list(const std::string& path)
{
    std::string xml;
    if (!part(path, &xml, kMostList))
        return false;
    xml = what_.decode((const uint8_t*)xml.data(), xml.size());
    const std::string folder = folder_of(path);
    Names ids;
    XmlReader x(xml);
    bool pages = false;
    for (XmlReader::Token t = x.next(); t != XmlReader::End && files_.size() < kMostFiles && pages_.size() < kMostFiles; t = x.next()) {
        if (t != XmlReader::Open)
            continue;
        if (x.is("title") && in_.doc.title.empty()) {
            in_.doc.title = trim(x.inner_text()).substr(0, 1000);
        } else if (x.is("item")) {
            remember(ids, x.get("id"), (int)files_.size());
            files_.push_back({join(folder, x.get("href")), lower(x.get("media-type")), x.get("properties")});
        } else if (x.is("itemref")) {
            const auto i = ids.find(x.get("idref"));
            pages = true;
            if (i != ids.end())
                pages_.push_back(files_[(size_t)i->second]);
        }
    }
    if (!pages) // a list without its order
        for (const File& f : files_)
            if (f.type.find("html") != std::string::npos)
                pages_.push_back(f);
    // The menu of the reading apps. The books have their own page of contents, if they want one.
    pages_.erase(std::remove_if(pages_.begin(), pages_.end(), [](const File& f) { return has_word(f.properties, "nav"); }), pages_.end());
    for (size_t i = 0; i < pages_.size(); i++)
        remember(pages_by_path_, lower(pages_[i].path), (int)i);
    return !pages_.empty();
}

// The books of most shops can only be opened by their own apps. Fonts do not count.
bool EpubReader::locked()
{
    std::string xml;
    if (!part("META-INF/encryption.xml", &xml, kMostList))
        return false;
    XmlReader x(xml);
    bool font = false;
    for (XmlReader::Token t = x.next(); t != XmlReader::End; t = x.next()) {
        if (t == XmlReader::Open && x.is("EncryptedData")) {
            font = false;
        } else if (t == XmlReader::Open && x.is("EncryptionMethod")) {
            const std::string kind = x.get("Algorithm");
            font = font || kind == "http://www.idpf.org/2008/embedding" || kind == "http://ns.adobe.com/pdf/enc#RC";
        } else if (t == XmlReader::Open && x.is("CipherReference") && !font) {
            const std::string path = unescape_url(x.get("URI"));
            if (pages_by_path_.count(lower(path)))
                return true;
        }
    }
    return false;
}

// Many books give the bold and the italics with classes. Only simple rules count: "p", ".name"
// and "p.name".
void EpubReader::styles(const std::string& css)
{
    static const char* const kept[] = {"font-weight", "font-style", "text-align", "text-decoration", "vertical-align", "display"};
    std::string s;
    for (size_t at = 0; at < css.size();) { // without comments
        const size_t start = std::min(css.find("/*", at), css.size()), end = css.find("*/", std::min(start + 2, css.size()));
        s.append(css, at, start - at);
        at = start == css.size() || end == std::string::npos ? css.size() : end + 2;
    }
    for (size_t at = 0; at < s.size();) {
        const size_t open = s.find_first_of("{;", at);
        if (open == std::string::npos)
            break;
        const std::string names = trim(s.substr(at, open - at));
        at = open + 1;
        if (s[open] == ';') // "@import"
            continue;
        if (!names.empty() && names[0] == '@') { // for a screen or a printer, with other rules inside
            for (int depth = 1; at < s.size() && depth; at++)
                depth += s[at] == '{' ? 1 : s[at] == '}' ? -1 : 0;
            continue;
        }
        const size_t close = std::min(s.find('}', at), s.size());
        std::string rule;
        for (size_t p = at; p < close;) {
            const size_t end = std::min(s.find(';', p), close), colon = s.find(':', p);
            if (colon < end) {
                const std::string name = lower(trim(s.substr(p, colon - p)));
                std::string value = lower(trim(s.substr(colon + 1, end - colon - 1)));
                value = trim(value.substr(0, value.find('!')));
                const bool plain = name == "text-align" ? value != "center" && value != "right" : name == "display" ? value != "none" : value.empty() || value.size() > 40 || value.find_first_of("\"'<>&") != std::string::npos;
                if (!plain && std::any_of(std::begin(kept), std::end(kept), [&](const char* k) { return name == k; }))
                    rule = name + ":" + value + ";" + rule; // the last one is the one that counts
            }
            p = end + 1;
        }
        at = close + 1;
        for (size_t p = 0; !rule.empty() && rule.size() < 500 && p < names.size();) {
            const size_t end = std::min(names.find(',', p), names.size());
            std::string name = trim(names.substr(p, end - p));
            const size_t dot = name.find('.');
            const std::string tag = lower(name.substr(0, dot));
            name = dot == std::string::npos ? tag : tag + name.substr(dot);
            p = end + 1;
            if (name.empty() || name.size() > 100 || name.find_first_of(" \t\r\n>+~:#[*") != std::string::npos || name.find('.', dot + 1) != (dot == std::string::npos ? dot : std::string::npos) || styles_size_ > kMostStyles)
                continue;
            std::string& to = styles_[name];
            to = rule + (to.size() < 500 ? to : "");
            styles_size_ += name.size() + rule.size() + 64;
        }
    }
}

std::string EpubReader::style_of(const HtmlTag& tag) const
{
    std::string out = tag.get("style");
    if (!out.empty())
        out += ';';
    if (styles_.empty() || tag.name_size > 20)
        return out;
    const std::string name = lower(std::string(tag.name, tag.name_size)), classes = tag.get("class").substr(0, 1000);
    const auto add = [&](const std::string& key) {
        const auto i = styles_.find(key);
        if (i != styles_.end() && out.size() < 4000)
            out += i->second;
    };
    std::vector<std::string> each;
    for (size_t at = 0; at < classes.size();) {
        while (at < classes.size() && blank(classes[at]))
            at++;
        size_t end = at;
        while (end < classes.size() && !blank(classes[end]))
            end++;
        if (end > at)
            each.push_back("." + classes.substr(at, end - at));
        at = end;
    }
    for (const std::string& c : each)
        add(name + c);
    for (const std::string& c : each)
        add(c);
    add(name);
    return out;
}

// A link to other page of the book goes to its place in the only document that is made.
std::string EpubReader::link(const std::string& url, size_t page) const
{
    if (url.empty() || has_scheme(url))
        return url;
    const size_t hash = url.find('#');
    if (hash) {
        const auto i = pages_by_path_.find(lower(join(folder_of(pages_[page].path), url)));
        if (i == pages_by_path_.end())
            return "";
        page = (size_t)i->second;
    }
    std::string out = "#book" + std::to_string(page);
    if (hash != std::string::npos)
        out += "-" + url.substr(hash + 1);
    return out;
}

// The page as the reader of HTML wants it: pages of books are XML, where any tag can end in "/>",
// the names of the places are only of their page, and the covers are often inside of a drawing.
std::string EpubReader::rewrite(const std::string& page, size_t number)
{
    const std::string folder = folder_of(pages_[number].path), place = "book" + std::to_string(number) + "-";
    std::string out;
    out.reserve(page.size() + page.size() / 4);
    HtmlTag tag;
    size_t drawing = std::string::npos;
    int covers = 0;
    const char *p = page.data(), *const end = p + page.size();
    while (p < end) {
        const char* lt = (const char*)memchr(p, '<', (size_t)(end - p));
        if (!lt)
            lt = end;
        out.append(p, (size_t)(lt - p));
        p = lt;
        if (p == end)
            break;
        const char* e = read_tag(p, end, &tag);
        if (!e || tag.close || tag.name_size > 40) {
            const char* to = e ? e : p + 1;
            out.append(p, (size_t)(to - p));
            p = to;
            continue;
        }
        p = e;
        const bool closed = e[-2] == '/';
        const std::string name(tag.name, tag.name_size);
        const bool heading = name.size() == 2 && (name[0] | 32) == 'h';
        if (name == "svg")
            drawing = closed ? std::string::npos : out.size();
        const auto put = [&](std::string& to, const char* what, const std::string& value) {
            to += std::string(" ") + what + "=\"";
            append_xml(to, value, true);
            to += '"';
        };
        const std::string source = tag.get(tag.find("src") ? "src" : tag.find("xlink:href") ? "xlink:href" : "href");
        if (name == "image" && drawing != std::string::npos && !source.empty() && covers++ < 20) {
            std::string img = "<img";
            put(img, "src", has_scheme(source) ? source : join(folder, source));
            img += ">";
            out.insert(drawing, img);
            drawing += img.size();
        }
        out += "<" + name;
        std::string style = style_of(tag);
        if (heading && style.find("font-weight:bold") != std::string::npos) // they are already
            style.erase(style.find("font-weight:bold"), 16);
        if (!style.empty())
            put(out, "style", style);
        if (tag.find("epub:type") && has_word(tag.get("epub:type"), "pagebreak")) // the number of a page of paper
            out += " hidden";
        for (const HtmlTag::Attribute& a : tag.attributes) {
            const std::string key = a.name_size < 40 ? lower(std::string(a.name, a.name_size)) : "";
            if (key.empty() || key == "style")
                continue;
            const std::string value = tag.get(key.c_str());
            put(out, key.c_str(), key == "id" || (key == "name" && name == "a") ? place + value : key == "href" ? link(value, number) : key == "src" && !has_scheme(value) ? join(folder, value) : value);
        }
        out += closed ? "></" + name + ">" : ">";
        if (closed && name == "br")
            out.resize(out.size() - 5);
    }
    return out;
}

bool EpubReader::run(const void* data, size_t size, std::wstring* error)
{
    const ZipStatus status = zip_.open(data, size);
    if (status != ZipStatus::Ok) {
        *error = zip_error(status);
        return false;
    }
    for (size_t i = 0; i < zip_.entries().size() && i < kMostFiles; i++) {
        int& at = remember(places_, lower(zip_.entries()[i].name), (int)i);
        if (at != (int)i)
            at = -1;
    }
    std::string text, root;
    if (part("META-INF/container.xml", &text, kMostList)) {
        XmlReader x(text);
        for (XmlReader::Token t = x.next(); t != XmlReader::End && root.empty(); t = x.next())
            if (t == XmlReader::Open && x.is("rootfile"))
                root = join("", x.get("full-path"));
    }
    if (!find(root))
        for (const ZipEntry& e : zip_.entries())
            if (e.name.size() > 4 && lower(e.name.substr(e.name.size() - 4)) == ".opf")
                root = e.name;
    if (!list(root)) {
        *error = L"The book is damaged: the list of its pages cannot be read. Get it again and try once more";
        return false;
    }
    if (locked()) {
        *error = L"The book is protected against copies (DRM): only the app of the shop that sold it can open it";
        return false;
    }
    uint64_t left = kMostStyles;
    for (const File& f : files_)
        if (f.type == "text/css" && part(f.path, &text, left)) {
            left -= text.size();
            styles(text);
        }

    in_.load = [this](const std::string& path, std::vector<uint8_t>* out) {
        const ZipEntry* e = find(path);
        const uint64_t limit = std::min<uint64_t>(kMostPicture, in_.image_room);
        if (!e || !e->size || e->size > limit)
            return false;
        out->reserve((size_t)e->size);
        const auto keep = [&](const uint8_t* p, size_t n) { out->insert(out->end(), p, p + n); return true; };
        return zip_.extract(*e, keep, limit) == ZipStatus::Ok && image_mime(out->data(), out->size());
    };
    left = kMostPages;
    size_t good = 0;
    std::vector<Block>& blocks = in_.doc.blocks;
    for (size_t i = 0; i < pages_.size() && !in_.stopped(); i++) {
        if (what_.progress)
            what_.progress((double)i / (double)pages_.size());
        if (pages_[i].type.compare(0, 6, "image/") == 0) {
            text = "<img src=\"\">";
            std::string path;
            append_xml(path, pages_[i].path, true);
            text.insert(10, path);
        } else if (part(pages_[i].path, &text, left)) {
            left -= text.size();
            text = rewrite(what_.decode((const uint8_t*)text.data(), text.size()), i);
        } else {
            in_.note(L"Some pages of the book are damaged or too big, and were left out");
            continue;
        }
        good++;
        if (what_.breaks && !blocks.empty() && blocks.back().kind != BlockKind::PageBreak) {
            blocks.emplace_back();
            blocks.back().kind = BlockKind::PageBreak;
        }
        in_.anchor("book" + std::to_string(i));
        in_.room += text.size();
        in_.used += text.size();
        read_html_piece(text, in_, 0);
        in_.used -= text.size(); // only one at a time
    }
    if (!good) {
        *error = L"The book is damaged: none of its pages can be read. Get it again and try once more";
        return false;
    }
    if (!blocks.empty() && blocks.back().kind == BlockKind::PageBreak)
        blocks.pop_back();
    resolve_anchors(in_);
    finish_doc(in_.doc);
    return true;
}

} // namespace

bool read_epub(const void* data, size_t size, const EpubRead& what, DocInput& in, std::wstring* error)
{
    return EpubReader(what, in).run(data, size, error);
}
