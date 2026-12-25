#include "pdf_file.h"

#include <algorithm>
#include <cstring>

#include "deflate.h"
#include "text.h"

static const uint32_t kMostObjects = 8388608;     // the limit of the format
static const size_t kMostPack = 64u << 20;        // bytes of a stream of objects
static const size_t kKeptPacks = 4u << 20;        // and of the ones that stay for the next page
static const size_t kAllPacks = 256u << 20;       // for only one page
static const size_t kMostPages = 100000;

// ---- Values ----

static bool blank(char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\f' || !c; }
static bool mark(char c) { return c == '/' || c == '(' || c == ')' || c == '<' || c == '>' || c == '[' || c == ']' || c == '{' || c == '}' || c == '%'; }
static bool digit(char c) { return c >= '0' && c <= '9'; }

static int hex_value(char c)
{
    return digit(c) ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1;
}

std::string PdfVal::name() const
{
    std::string out;
    for (size_t i = 0; i < n; i++) {
        if (p[i] == '#' && i + 2 < n && hex_value(p[i + 1]) >= 0 && hex_value(p[i + 2]) >= 0) {
            out += (char)(hex_value(p[i + 1]) * 16 + hex_value(p[i + 2]));
            i += 2;
        } else {
            out += p[i];
        }
    }
    return out;
}

bool PdfVal::is(const char* text) const
{
    if (kind != PdfKind::Name && kind != PdfKind::Word)
        return false;
    const size_t size = strlen(text);
    return (n == size && !memcmp(p, text, n)) || (n > size && memchr(p, '#', n) && name() == text);
}

PdfLex::PdfLex(const PdfVal& v) : p(v.p), end(v.p), object(v.object)
{
    const size_t side = v.kind == PdfKind::Dict ? 2 : 1;
    if ((v.kind == PdfKind::Dict || v.kind == PdfKind::Array) && v.n >= 2 * side) {
        p += side;
        end += v.n - side;
    }
}

void PdfLex::space()
{
    while (p < end) {
        if (*p == '%')
            while (p < end && *p != '\n' && *p != '\r')
                p++;
        else if (blank(*p))
            p++;
        else
            return;
    }
}

void PdfLex::skip_string() // p is at "("
{
    int depth = 0;
    for (; p < end; p++) {
        if (*p == '\\')
            p++;
        else if (*p == '(')
            depth++;
        else if (*p == ')' && !--depth) {
            p++;
            return;
        }
    }
    p = end;
}

PdfVal PdfLex::next()
{
    PdfVal v;
    space();
    v.limit = end;
    v.object = object;
    if (p >= end)
        return v;
    v.p = p;
    const char c = *p;
    if (c == '/') {
        v.p = ++p;
        while (p < end && !blank(*p) && !mark(*p))
            p++;
        v.kind = PdfKind::Name;
    } else if (c == '(') {
        skip_string();
        v.kind = PdfKind::String;
    } else if (c == '<' && !(p + 1 < end && p[1] == '<')) {
        const char* e = (const char*)memchr(p, '>', (size_t)(end - p));
        p = e ? e + 1 : end;
        v.kind = PdfKind::String;
    } else if (c == '[' || c == '<') {
        v.kind = c == '[' ? PdfKind::Array : PdfKind::Dict;
        int depth = 0;
        while (p < end) {
            const char d = *p;
            if (d == '(') {
                skip_string();
                continue;
            }
            if (d == '%') {
                space();
                continue;
            }
            const bool pair = p + 1 < end && p[1] == d;
            if (d == '<' && !pair) { // hexadecimal text
                const char* e = (const char*)memchr(p, '>', (size_t)(end - p));
                p = e ? e + 1 : end;
                continue;
            }
            p += pair && (d == '<' || d == '>') ? 2 : 1;
            if (d == '[' || d == '<')
                depth++;
            else if ((d == ']' || (d == '>' && pair)) && !--depth)
                break;
        }
    } else if (digit(c) || c == '-' || c == '+' || c == '.') {
        v.kind = PdfKind::Number;
        bool minus = false, whole = true;
        double part = 1;
        for (; p < end && (digit(*p) || *p == '-' || *p == '+' || *p == '.'); p++) {
            if (*p == '-')
                minus = minus || p == v.p;
            else if (*p == '.')
                whole = false;
            else if (*p != '+' && whole)
                v.number = v.number * 10 + (*p - '0');
            else if (*p != '+')
                v.number += (*p - '0') * (part /= 10);
        }
        if (minus)
            v.number = -v.number;
        if (refs && whole && !minus && p < end && blank(*p)) { // "5 0 R"
            const char* q = p;
            while (q < end && blank(*q))
                q++;
            const char* gen = q;
            while (q < end && digit(*q))
                q++;
            const char* after = q;
            while (q < end && blank(*q))
                q++;
            if (after > gen && q > after && q < end && *q == 'R' && (q + 1 == end || blank(q[1]) || mark(q[1]))) {
                v.kind = PdfKind::Ref;
                p = q + 1;
            }
        }
    } else if (mark(c)) { // one that closes nothing
        p++;
        v.kind = PdfKind::Word;
    } else {
        while (p < end && !blank(*p) && !mark(*p))
            p++;
        v.kind = p - v.p == 4 && !memcmp(v.p, "null", 4) ? PdfKind::Null : PdfKind::Word;
    }
    v.n = (size_t)(p - v.p);
    return v;
}

// ---- Objects ----

static const char* find(const char* p, const char* end, const char* what)
{
    const size_t n = strlen(what);
    while (end - p >= (ptrdiff_t)n) {
        p = (const char*)memchr(p, *what, (size_t)(end - p) - n + 1);
        if (!p)
            return nullptr;
        if (!memcmp(p, what, n))
            return p;
        p++;
    }
    return nullptr;
}

void PdfFile::set(uint32_t number, uint64_t at, uint64_t gen, uint64_t kind, bool replace)
{
    if (number >= kMostObjects)
        return;
    if (number >= entries_.size())
        entries_.resize(number + 1, Entry{0, 0, 0});
    Entry& e = entries_[number];
    if (!e.kind || replace)
        e = {at, gen & 0xFFFF, kind};
}

PdfVal PdfFile::object(uint32_t number)
{
    if (number >= entries_.size())
        return PdfVal();
    const Entry e = entries_[number];
    if (e.kind == 1 && e.at < (size_t)(end_ - data_)) {
        PdfLex lex(data_ + e.at, end_, number, false);
        const PdfVal n = lex.next(), g = lex.next(), word = lex.next();
        if (n.kind == PdfKind::Number && n.number == number && g.kind == PdfKind::Number && word.kind == PdfKind::Word && word.n >= 3 && !memcmp(word.p, "obj", 3)) {
            lex.p = word.p + 3;
            lex.refs = true;
            const PdfVal v = lex.next();
            work += v.n;
            return v;
        }
        if (!rebuilt_ && rebuild())
            return object(number);
    } else if (e.kind == 2) {
        if (const Pack* k = pack((uint32_t)e.at)) {
            size_t i = e.gen;
            if (i >= k->places.size() || k->places[i].first != number)
                for (i = 0; i < k->places.size() && k->places[i].first != number;)
                    i++;
            if (i < k->places.size()) {
                PdfLex lex(k->data.data() + k->places[i].second, k->data.data() + k->data.size());
                const PdfVal v = lex.next();
                work += v.n;
                return v;
            }
        }
    }
    return PdfVal();
}

PdfVal PdfFile::resolve(PdfVal v)
{
    for (int i = 0; v.kind == PdfKind::Ref; i++)
        v = i < 32 && v.number < kMostObjects ? object((uint32_t)v.number) : PdfVal();
    return v;
}

PdfVal PdfFile::raw(const PdfVal& dict, const char* key)
{
    if (dict.kind != PdfKind::Dict)
        return PdfVal();
    PdfLex lex(dict);
    work += dict.n;
    while (true) {
        const PdfVal k = lex.next();
        if (k.kind == PdfKind::None)
            return PdfVal();
        if (k.kind != PdfKind::Name)
            continue;
        const PdfVal v = lex.next();
        if (k.is(key))
            return v;
    }
}

double PdfFile::number(const PdfVal& dict, const char* key, double otherwise)
{
    const PdfVal v = get(dict, key);
    return v.kind == PdfKind::Number ? v.number : otherwise;
}

PdfVal PdfFile::root(const char* key)
{
    PdfVal r = get(trailer_, "Root");
    if (!get(r, "Pages") && catalog_)
        r = object(catalog_);
    return get(r, key);
}

PdfFile::Pack* PdfFile::pack(uint32_t number)
{
    for (const auto& k : packs_)
        if (k->number == number)
            return k.get();
    if (number >= entries_.size() || entries_[number].kind != 1 || opening_ > 1 || packed_ > kAllPacks) // it cannot be inside of another one
        return nullptr;
    opening_++;
    std::unique_ptr<Pack> k(new Pack);
    k->number = number;
    const PdfVal v = object(number);
    const double first = this->number(v, "First"), count = this->number(v, "N");
    if (stream(v, &k->data, kMostPack) && first >= 0 && first <= (double)k->data.size()) {
        const char *start = k->data.data(), *all = start + k->data.size();
        PdfLex lex(start, start + (size_t)first, 0, false);
        for (double i = 0; i < count; i++) {
            const PdfVal n = lex.next(), at = lex.next();
            if (n.kind != PdfKind::Number || at.kind != PdfKind::Number)
                break;
            const double place = first + at.number;
            k->places.push_back({n.number >= 0 && n.number < kMostObjects ? (uint32_t)n.number : 0, place >= 0 && place < all - start ? (uint32_t)place : (uint32_t)(all - start)});
        }
    }
    opening_--;
    packed_ += k->data.size() + k->places.size() * 8;
    packs_.push_back(std::move(k)); // also when it is damaged, to try only once
    return packs_.back().get();
}

void PdfFile::trim()
{
    if (packed_ > kKeptPacks) {
        packs_.clear();
        packed_ = 0;
    }
}

// ---- Table of objects ----

bool PdfFile::read_table_stream(const PdfVal& v)
{
    std::string rows;
    if (!get(v, "Type").is("XRef") || !stream(v, &rows, (size_t)kMostObjects * 16))
        return false;
    int w[3] = {};
    PdfLex widths(get(v, "W"));
    size_t row = 0;
    for (int& i : w) {
        const PdfVal x = widths.next();
        if (x.kind != PdfKind::Number || x.number < 0 || x.number > 8)
            return false;
        row += (size_t)(i = (int)x.number);
    }
    if (!row)
        return false;
    const PdfVal index = get(v, "Index");
    PdfLex parts(index);
    size_t at = 0;
    while (true) {
        double first = 0, count = number(v, "Size");
        if (index.kind == PdfKind::Array) {
            const PdfVal a = parts.next(), b = parts.next();
            if (a.kind != PdfKind::Number || b.kind != PdfKind::Number)
                break;
            first = a.number;
            count = b.number;
        }
        for (double i = 0; i < count && at + row <= rows.size() && first + i < kMostObjects && first >= 0; i++, at += row) {
            uint64_t f[3] = {1, 0, 0};
            const uint8_t* p = (const uint8_t*)rows.data() + at;
            for (int k = 0; k < 3; k++) {
                if (w[k])
                    f[k] = 0;
                for (int j = 0; j < w[k]; j++)
                    f[k] = f[k] << 8 | *p++;
            }
            set((uint32_t)(first + i), f[1], f[2], f[0] == 1 || f[0] == 2 ? f[0] : 3, false);
        }
        if (index.kind != PdfKind::Array)
            break;
    }
    return true;
}

bool PdfFile::read_table(size_t at)
{
    std::vector<size_t> seen;
    bool any = false;
    while (at < (size_t)(end_ - data_) && std::find(seen.begin(), seen.end(), at) == seen.end() && seen.size() < 4096) {
        seen.push_back(at);
        PdfLex lex(data_ + at, end_, 0, false);
        PdfVal v = lex.next(), dict;
        if (v.is("xref")) {
            for (v = lex.next(); v.kind == PdfKind::Number; v = lex.next()) {
                const double first = v.number, count = lex.next().number;
                for (double i = 0; i < count; i++) {
                    const char* before = lex.p;
                    const PdfVal place = lex.next(), gen = lex.next(), use = lex.next();
                    if (place.kind != PdfKind::Number || use.kind != PdfKind::Word || use.n != 1) {
                        lex.p = before;
                        break;
                    }
                    if (first >= 0 && first + i < kMostObjects)
                        set((uint32_t)(first + i), pdf_place(place.number), pdf_place(gen.number), *use.p == 'n' ? 1 : 3, false);
                }
            }
            if (!v.is("trailer"))
                return any;
            lex.refs = true;
            dict = lex.next();
            const double extra = number(dict, "XRefStm", -1);
            if (extra >= 0 && extra < end_ - data_) {
                PdfLex other(data_ + (size_t)extra, end_, 0, false);
                other.next(), other.next(), other.next();
                other.refs = true;
                read_table_stream(other.next());
            }
        } else if (v.kind == PdfKind::Number) {
            lex.next(), lex.next();
            lex.refs = true;
            dict = lex.next();
            if (!read_table_stream(dict))
                return any;
        }
        if (dict.kind != PdfKind::Dict)
            return any;
        if (!any)
            trailer_ = dict;
        any = true;
        const double before = raw(dict, "Prev").number;
        if (before <= 0 || before >= end_ - data_)
            break;
        at = (size_t)before;
    }
    return any;
}

// The table is wrong or is not there: looks for the objects in the whole file.
bool PdfFile::rebuild()
{
    rebuilt_ = true;
    entries_.clear();
    std::vector<uint32_t> packs;
    for (const char* p = data_ + 3; p < end_;) {
        p = find(p, end_, "obj");
        if (!p || (stop_ && stop_()))
            break;
        const char* after = p + 3;
        const char* q = p;
        const auto back = [&](bool (*is)(char)) {
            const char* from = q;
            while (q > data_ && is(q[-1]))
                q--;
            return from - q;
        };
        p = after;
        if (back(blank) > 20 || !back(digit) || !back(blank))
            continue;
        const ptrdiff_t digits = back(digit);
        if (!digits || digits > 10)
            continue;
        PdfLex lex(q, end_, 0, false);
        const double number = lex.next().number;
        if (number >= kMostObjects)
            continue;
        const uint32_t n = (uint32_t)number;
        set(n, (uint64_t)(q - data_), pdf_place(lex.next().number), 1, true);
        lex = PdfLex(after, end_, n);
        const PdfVal v = lex.next();
        if (v.kind != PdfKind::Dict)
            continue;
        p = std::max(p, v.p + 2);
        const PdfVal type = raw(v, "Type");
        if (type.is("Catalog"))
            catalog_ = n;
        else if (type.is("ObjStm"))
            packs.push_back(n);
        else if (type.is("XRef") && raw(v, "Root"))
            trailer_ = v;
        const PdfVal length = raw(v, "Length"); // what is inside of a stream is not an object
        const char* s = v.p + v.n;
        if (length.kind == PdfKind::Number && length.number > 0 && length.number < end_ - s) {
            const char* e = s + (size_t)length.number;
            if (find(e, std::min(end_, e + 40), "endstream"))
                p = e;
        }
    }
    for (const char* p = data_; (p = find(p, end_, "trailer")); p += 7) {
        PdfLex lex(p + 7, end_);
        const PdfVal v = lex.next();
        if (raw(v, "Root"))
            trailer_ = v;
    }
    for (const uint32_t n : packs)
        if (const Pack* k = pack(n))
            for (size_t i = 0; i < k->places.size(); i++)
                if (k->places[i].first >= entries_.size() || entries_[k->places[i].first].kind != 1)
                    set(k->places[i].first, n, i, 2, true);
    if (!catalog_)
        for (uint32_t n = 0; n < entries_.size(); n++)
            if (entries_[n].kind == 2 && raw(object(n), "Type").is("Catalog"))
                catalog_ = n;
    return !entries_.empty();
}

bool PdfFile::find_pages()
{
    pages.clear();
    std::vector<uint32_t> open;
    const PdfVal top = get(trailer_, "Root");
    PdfVal first = raw(top, "Pages");
    if (first.kind != PdfKind::Ref && catalog_)
        first = raw(object(catalog_), "Pages");
    if (first.kind != PdfKind::Ref || first.number >= kMostObjects)
        return false;
    open.push_back((uint32_t)first.number);
    // Each one is visited once, so a tree that bites its tail ends.
    std::vector<bool> seen(entries_.size());
    while (!open.empty() && pages.size() < kMostPages) {
        const uint32_t n = open.back();
        open.pop_back();
        if (n >= seen.size() || seen[n])
            continue;
        seen[n] = true;
        const PdfVal node = object(n), kids = get(node, "Kids");
        if (kids.kind == PdfKind::Array && !get(node, "Type").is("Page")) {
            const size_t from = open.size();
            PdfLex lex(kids);
            for (PdfVal k = lex.next(); k.kind != PdfKind::None; k = lex.next())
                if (k.kind == PdfKind::Ref && k.number < kMostObjects)
                    open.push_back((uint32_t)k.number);
            std::reverse(open.begin() + (ptrdiff_t)from, open.end());
        } else if (node.kind == PdfKind::Dict) {
            pages.push_back(n);
        }
        trim();
    }
    return !pages.empty();
}

bool PdfFile::open(const char* data, size_t size, const std::string& password, const PdfHelp& h, const std::function<bool()>& stop, std::wstring* error)
{
    help = &h;
    stop_ = stop;
    data_ = data;
    end_ = data + size;
    if (const char* head = find(data, data + std::min<size_t>(size, 1024), "%PDF-"))
        data_ = head; // the places in the file count from here
    const char* last = nullptr;
    for (const char* p = end_ - std::min<size_t>((size_t)(end_ - data_), 4096); (p = find(p, end_, "startxref")); p += 9)
        last = p;
    if (last) {
        PdfLex lex(last + 9, end_);
        const double at = lex.next().number;
        if (at > 0 && at < end_ - data_)
            read_table((size_t)at);
    }
    if (!get(trailer_, "Root") && !rebuilt_)
        rebuild();
    if (!unlock(password, error))
        return false;
    if (!find_pages() && !rebuilt_ && rebuild()) {
        packs_.clear();
        packed_ = 0;
        if (!unlock(password, error))
            return false;
        find_pages();
    }
    if (pages.empty())
        *error = L"The PDF is damaged and its pages cannot be read. Open it in the program that made it and save it again";
    return !pages.empty();
}

// ---- Encryption ----

static void rc4(const std::string& key, char* data, size_t n)
{
    uint8_t s[256];
    for (int i = 0; i < 256; i++)
        s[i] = (uint8_t)i;
    for (int i = 0, j = 0; i < 256; i++) {
        j = (j + s[i] + (uint8_t)key[(size_t)i % key.size()]) & 255;
        std::swap(s[i], s[j]);
    }
    uint8_t a = 0, b = 0;
    for (size_t i = 0; i < n; i++) {
        b = (uint8_t)(b + s[++a]);
        std::swap(s[a], s[b]);
        data[i] = (char)(data[i] ^ s[(uint8_t)(s[a] + s[b])]);
    }
}

static std::string digest(const PdfHelp& h, int bits, const std::string& s)
{
    uint8_t out[64] = {};
    return h.hash && h.hash(bits, s.data(), s.size(), out) ? std::string((const char*)out, (size_t)bits / 8) : std::string((size_t)bits / 8, 0);
}

// The hash of the version 2.0 of PDF.
static std::string long_digest(const PdfHelp& h, const std::string& password, const std::string& salt, const std::string& user, int revision)
{
    std::string k = digest(h, 256, password + salt + user);
    if (revision < 6)
        return k;
    std::string e;
    for (int round = 0; round < 64 || (uint8_t)e.back() > round - 32; round++) {
        const std::string one = password + k + user;
        e.clear();
        for (int i = 0; i < 64; i++)
            e += one;
        if (!h.aes || !h.aes(true, (const uint8_t*)k.data(), 16, (const uint8_t*)k.data() + 16, (uint8_t*)&e[0], e.size() & ~(size_t)15))
            return "";
        int rest = 0;
        for (int i = 0; i < 16; i++)
            rest += (uint8_t)e[(size_t)i];
        k = digest(h, 256 + 128 * (rest % 3), e);
    }
    return k.substr(0, 32);
}

bool PdfFile::unlock(const std::string& password, std::wstring* error)
{
    streams_ = strings_ = Plain;
    key_.clear();
    const PdfVal e = get(trailer_, "Encrypt");
    if (e.kind != PdfKind::Dict)
        return true;
    const int version = pdf_int(number(e, "V")), revision = pdf_int(number(e, "R"));
    if (!get(e, "Filter").is("Standard") || version < 1 || version > 5 || version == 3 || revision < 2 || revision > 6) {
        *error = L"The PDF is protected in a way that only the program that made it can open";
        return false;
    }
    size_t length = version == 1 ? 5 : (size_t)std::min(std::max(number(e, "Length", version == 4 ? 128 : 40) / 8, 5.0), 16.0);
    const auto cipher = [&](const char* which) {
        const PdfVal name = get(e, which), filter = name ? get(get(e, "CF"), name.name().c_str()) : PdfVal(), how = get(filter, "CFM");
        return how.is("V2") ? Rc4 : how.is("AESV2") ? Aes : how.is("AESV3") ? Aes256 : Plain;
    };
    if (version >= 4) {
        streams_ = cipher("StmF");
        strings_ = cipher("StrF");
        length = 16;
    } else {
        streams_ = strings_ = Rc4;
    }
    // Its own texts are never encrypted.
    const auto plain = [&](const char* name) {
        PdfVal v = get(e, name);
        const Cipher before = strings_;
        strings_ = Plain;
        const std::string s = bytes(v);
        strings_ = before;
        return s;
    };
    std::string o = plain("O"), u = plain("U");
    const int32_t p = (int32_t)(int64_t)std::max(std::min(number(e, "P"), 4294967295.0), -4294967296.0);
    can_copy = (p & 16) || (revision >= 3 && (p & 512));
    bool owner = false, good = false;
    if (version == 5) {
        if (o.size() >= 48 && u.size() >= 48) {
            const std::string pass = password.substr(0, 127);
            u.resize(48);
            for (int i = 0; i < 2 && !good; i++) {
                owner = !i;
                const std::string &from = owner ? o : u, other = owner ? u : "";
                if (long_digest(*help, pass, from.substr(32, 8), other, revision) != from.substr(0, 32))
                    continue;
                const std::string middle = long_digest(*help, pass, from.substr(40, 8), other, revision);
                key_ = plain(owner ? "OE" : "UE").substr(0, 32);
                const uint8_t zero[16] = {};
                good = middle.size() == 32 && key_.size() == 32 && help->aes && help->aes(false, (const uint8_t*)middle.data(), 32, zero, (uint8_t*)&key_[0], 32);
            }
        }
    } else {
        static const char kPad[33] = "\x28\xBF\x4E\x5E\x4E\x75\x8A\x41\x64\x00\x4E\x56\xFF\xFA\x01\x08\x2E\x2E\x00\xB6\xD0\x68\x3E\x80\x2F\x0C\xA9\xFE\x64\x53\x69\x7A";
        const std::string pad(kPad, 32);
        std::string typed;
        for (const char *s = password.data(), *end = s + password.size(); s < end;)
            typed += (char)next_utf8(s, end);
        PdfLex ids(get(trailer_, "ID"));
        const Cipher before = strings_;
        strings_ = Plain;
        const std::string id = bytes(resolve(ids.next()));
        strings_ = before;
        o.resize(32);
        const PdfVal meta = get(e, "EncryptMetadata");
        const auto try_user = [&](const std::string& pass) {
            std::string k = digest(*help, 128, (pass + pad).substr(0, 32) + o + (char)p + (char)(p >> 8) + (char)(p >> 16) + (char)(p >> 24) + id + (revision >= 4 && meta.is("false") ? "\xFF\xFF\xFF\xFF" : ""));
            for (int i = 0; i < 50 && revision >= 3; i++)
                k = digest(*help, 128, k.substr(0, length));
            key_ = k.substr(0, length);
            std::string check = revision == 2 ? pad : digest(*help, 128, pad + id);
            for (int i = 0; i < (revision == 2 ? 1 : 20); i++) {
                std::string x = key_;
                for (char& c : x)
                    c = (char)(c ^ i);
                rc4(x, &check[0], check.size());
            }
            return u.size() >= check.size() && !u.compare(0, check.size(), check);
        };
        std::string k = digest(*help, 128, (typed + pad).substr(0, 32)), user = o;
        for (int i = 0; i < 50 && revision >= 3; i++)
            k = digest(*help, 128, k);
        for (int i = revision == 2 ? 0 : 19; i >= 0; i--) {
            std::string x = k.substr(0, length);
            for (char& c : x)
                c = (char)(c ^ i);
            rc4(x, &user[0], user.size());
        }
        owner = !password.empty() && try_user(user);
        good = owner || try_user(typed);
    }
    can_copy = can_copy || owner;
    if (!good)
        *error = password.empty() ? L"The PDF needs a password" : L"The password of the PDF is not correct";
    return good;
}

void PdfFile::decrypt(std::string& s, uint32_t object, Cipher cipher)
{
    if (cipher == Plain || !object || s.empty())
        return;
    std::string k = key_;
    if (cipher != Aes256) {
        const uint64_t gen = object < entries_.size() ? entries_[object].gen : 0;
        const char tail[] = {(char)object, (char)(object >> 8), (char)(object >> 16), (char)gen, (char)(gen >> 8), 's', 'A', 'l', 'T'};
        k = digest(*help, 128, k + std::string(tail, cipher == Aes ? 9 : 5)).substr(0, std::min<size_t>(key_.size() + 5, 16));
    }
    if (cipher == Rc4) {
        rc4(k, &s[0], s.size());
        return;
    }
    const std::string iv = s.substr(0, 16);
    s.erase(0, 16);
    s.resize(s.size() & ~(size_t)15);
    if (s.empty() || !help->aes || !help->aes(false, (const uint8_t*)k.data(), k.size(), (const uint8_t*)iv.data(), (uint8_t*)&s[0], s.size())) {
        s.clear();
        return;
    }
    const uint8_t pad = (uint8_t)s.back();
    if (pad >= 1 && pad <= 16)
        s.resize(s.size() - pad);
}

// ---- Texts ----

std::string PdfFile::bytes(const PdfVal& v)
{
    std::string out;
    if (v.kind != PdfKind::String || v.n < 2)
        return out;
    const char *p = v.p + 1, *end = v.p + v.n;
    if (*v.p == '<') {
        int high = -1;
        for (; p < end; p++) {
            const int h = hex_value(*p);
            if (h < 0)
                continue;
            if (high < 0) {
                high = h;
            } else {
                out += (char)(high * 16 + h);
                high = -1;
            }
        }
        if (high >= 0)
            out += (char)(high * 16);
    } else {
        end -= end[-1] == ')';
        while (p < end) {
            const char* plain = p;
            while (p < end && *p != '\\' && *p != '\r')
                p++;
            out.append(plain, p);
            if (p >= end)
                break;
            if (*p++ == '\r') { // each end of line is one
                out += '\n';
                p += p < end && *p == '\n';
                continue;
            }
            if (p >= end)
                break;
            const char c = *p++;
            if (c >= '0' && c <= '7') {
                int code = c - '0';
                for (int i = 0; i < 2 && p < end && *p >= '0' && *p <= '7'; i++)
                    code = code * 8 + (*p++ - '0');
                out += (char)code;
            } else if (c == '\r') {
                p += p < end && *p == '\n';
            } else if (c != '\n') {
                static const char kFrom[] = "nrtbf", kTo[] = "\n\r\t\b\f";
                const char* k = strchr(kFrom, c);
                out += k ? kTo[k - kFrom] : c;
            }
        }
    }
    decrypt(out, v.object, strings_);
    return out;
}

std::string PdfFile::text(const PdfVal& v)
{
    const std::string s = bytes(v);
    const uint8_t* d = (const uint8_t*)s.data();
    const bool wide = s.size() >= 2 && ((d[0] == 0xFE && d[1] == 0xFF) || (d[0] == 0xFF && d[1] == 0xFE)), utf8 = s.size() >= 3 && d[0] == 0xEF && d[1] == 0xBB && d[2] == 0xBF;
    return decode_text(d, s.size(), wide || utf8 ? Encoding::Auto : Encoding::Windows1252);
}

// ---- Streams ----

static bool unpredict(std::string& s, int kind, size_t columns, size_t colors, size_t bits)
{
    if (kind < 2)
        return true;
    if (!columns || columns > (1u << 26) || !colors || colors > 32 || (bits != 1 && bits != 2 && bits != 4 && bits != 8 && bits != 16))
        return false;
    const size_t row = (columns * colors * bits + 7) / 8, step = std::max<size_t>(1, colors * bits / 8);
    uint8_t* d = (uint8_t*)&s[0];
    if (kind == 2) {
        if (bits == 8)
            for (size_t at = 0; at + row <= s.size(); at += row)
                for (size_t i = step; i < row; i++)
                    d[at + i] = (uint8_t)(d[at + i] + d[at + i - step]);
        return true;
    }
    size_t to = 0;
    const std::vector<uint8_t> zero(row);
    const uint8_t* above = zero.data();
    for (size_t at = 0; at + 1 < s.size(); at += row + 1) {
        const uint8_t filter = d[at];
        const size_t n = std::min(row, s.size() - at - 1);
        uint8_t* line = d + to;
        memmove(line, d + at + 1, n);
        for (size_t i = 0; i < n; i++) {
            const int a = i >= step ? line[i - step] : 0, b = above[i], c = i >= step ? above[i - step] : 0;
            int add = 0;
            if (filter == 1)
                add = a;
            else if (filter == 2)
                add = b;
            else if (filter == 3)
                add = (a + b) / 2;
            else if (filter == 4) {
                const int pa = std::abs(b - c), pb = std::abs(a - c), pc = std::abs(a + b - 2 * c);
                add = pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
            }
            line[i] = (uint8_t)(line[i] + add);
        }
        to += n;
        if (n < row)
            break;
        above = line;
    }
    s.resize(to);
    return true;
}

static std::string unlzw(const std::string& in, bool early, size_t most)
{
    std::string out;
    struct Code { uint32_t at, n; };
    std::vector<Code> codes(4097); // each one is a piece of what was written
    uint32_t bits = 0;
    int have = 0, width = 9;
    size_t next = 258;
    Code last = {0, 0};
    for (const char c : in) {
        bits = bits << 8 | (uint8_t)c;
        have += 8;
        if (have < width)
            continue;
        have -= width;
        const uint32_t code = bits >> have & ((1u << width) - 1);
        if (code == 257 || out.size() >= most)
            break;
        if (code == 256) {
            width = 9;
            next = 258;
            last.n = 0;
            continue;
        }
        Code now = {(uint32_t)out.size(), 1};
        if (code < 256) {
            out += (char)code;
        } else {
            if (code > next || (code == next && !last.n) || (code < next && !codes[code].n))
                break;
            const Code from = code < next ? codes[code] : Code{last.at, last.n + 1};
            now.n = from.n;
            for (uint32_t i = 0; i < from.n; i++)
                out += out[from.at + i];
        }
        if (last.n && next < 4096)
            codes[next++] = {last.at, last.n + 1};
        last = now;
        width = next + early >= 4096 ? 12 : next + early >= 2048 ? 12 : next + early >= 1024 ? 11 : next + early >= 512 ? 10 : 9;
    }
    return out;
}

static std::string un85(const std::string& in)
{
    std::string out;
    uint32_t v = 0;
    int n = 0;
    for (const char c : in) {
        if (c == 'z' && !n) {
            out.append(4, 0);
        } else if (c >= '!' && c <= 'u') {
            v = v * 85 + (uint32_t)(c - '!');
            if (++n == 5) {
                for (int i = 24; i >= 0; i -= 8)
                    out += (char)(v >> i);
                v = 0;
                n = 0;
            }
        } else if (c == '~') {
            break;
        }
    }
    if (n > 1) {
        for (int i = n; i < 5; i++)
            v = v * 85 + 84;
        for (int i = 0; i < n - 1; i++)
            out += (char)(v >> (24 - 8 * i));
    }
    return out;
}

static std::string unrun(const std::string& in, size_t most)
{
    std::string out;
    for (size_t i = 0; i < in.size() && out.size() < most;) {
        const uint8_t n = (uint8_t)in[i++];
        if (n == 128)
            break;
        if (n < 128) {
            out.append(in, i, (size_t)n + 1);
            i += (size_t)n + 1;
        } else if (i < in.size()) {
            out.append(257u - n, in[i++]);
        }
    }
    return out;
}

bool PdfFile::stream(const PdfVal& v, std::string* out, size_t most, std::string* picture, PdfVal* parms)
{
    out->clear();
    if (v.kind != PdfKind::Dict)
        return false;
    PdfLex lex(v.p + v.n, v.limit);
    const PdfVal word = lex.next();
    if (word.kind != PdfKind::Word || word.n < 6 || memcmp(word.p, "stream", 6))
        return false;
    const char* p = word.p + 6;
    p += p < v.limit && *p == '\r';
    p += p < v.limit && *p == '\n';
    const double length = number(v, "Length", -1);
    size_t n = length >= 0 && length <= v.limit - p ? (size_t)length : 0;
    PdfLex after(p + n, v.limit);
    const PdfVal close = after.next();
    if (length <= 0 || length > v.limit - p || close.n < 9 || memcmp(close.p, "endstream", 9)) {
        const char* e = find(p, v.limit, "endstream");
        n = (size_t)((e ? e : v.limit) - p);
        work += n;
    }
    const PdfVal filters = get(v, "Filter"), options = get(v, "DecodeParms");
    const bool list = filters.kind == PdfKind::Array;
    PdfLex names(filters), values(options);
    const bool locked = streams_ != Plain && v.object && !get(v, "Type").is("XRef");
    std::string data;
    bool first = true;
    for (int i = 0; i < 16; i++) {
        const PdfVal f = list ? resolve(names.next()) : i ? PdfVal() : filters;
        const PdfVal o = options.kind == PdfKind::Array ? resolve(values.next()) : i ? PdfVal() : options;
        if (first && (locked || f.kind != PdfKind::Name || !(f.is("FlateDecode") || f.is("Fl")))) { // the most usual one reads from the file
            data.assign(p, n);
            if (locked && !f.is("Crypt"))
                decrypt(data, v.object, streams_);
            first = false;
        }
        if (f.kind != PdfKind::Name)
            break;
        const bool lzw = f.is("LZWDecode") || f.is("LZW");
        if (f.is("FlateDecode") || f.is("Fl") || lzw) {
            if (lzw) {
                data = unlzw(data, number(o, "EarlyChange", 1) != 0, most);
            } else {
                const uint8_t* d = first ? (const uint8_t*)p : (const uint8_t*)data.data();
                size_t size = first ? n : data.size();
                if (size >= 2 && (d[0] & 15) == 8 && !((d[0] << 8 | d[1]) % 31)) {
                    d += 2;
                    size -= 2;
                }
                std::string text;
                // What comes before the damage is good.
                inflate(d, size, [&](const uint8_t* s, size_t k) { text.append((const char*)s, k); return true; }, most);
                data.swap(text);
            }
            if (!unpredict(data, pdf_int(number(o, "Predictor", 1)), (size_t)std::max(0.0, std::min(number(o, "Columns", 1), 1e8)), (size_t)std::max(0.0, std::min(number(o, "Colors", 1), 100.0)), (size_t)std::max(0.0, std::min(number(o, "BitsPerComponent", 8), 100.0))))
                return false;
        } else if (f.is("ASCII85Decode") || f.is("A85")) {
            data = un85(data);
        } else if (f.is("ASCIIHexDecode") || f.is("AHx")) {
            PdfVal hex;
            data.insert(0, 1, '<');
            hex.p = data.data();
            hex.n = data.size();
            hex.kind = PdfKind::String;
            data = bytes(hex);
        } else if (f.is("RunLengthDecode") || f.is("RL")) {
            data = unrun(data, most);
        } else if (!f.is("Crypt")) {
            if (!picture)
                return false;
            *picture = f.name();
            if (parms)
                *parms = o;
            break;
        }
        first = false;
    }
    if (first)
        data.assign(p, n);
    out->swap(data);
    return true;
}
