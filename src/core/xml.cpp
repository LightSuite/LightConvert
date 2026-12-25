#include "xml.h"

#include <cstring>

#include "text.h"

std::string decode_entities(const char* data, size_t size)
{
    std::string out;
    out.reserve(size);
    const char *p = data, *end = data + size;
    while (p < end) {
        const char* amp = (const char*)memchr(p, '&', (size_t)(end - p));
        if (!amp) {
            out.append(p, end);
            break;
        }
        out.append(p, amp);
        const size_t most = (size_t)(end - amp) < 12 ? (size_t)(end - amp) : 12;
        const char* semi = (const char*)memchr(amp, ';', most);
        uint32_t c = 0;
        if (semi && amp[1] == '#') {
            const bool hex = amp[2] == 'x' || amp[2] == 'X';
            for (const char* q = amp + (hex ? 3 : 2); q < semi; q++) {
                const char d = (char)(*q | 0x20);
                const int v = *q >= '0' && *q <= '9' ? *q - '0' : hex && d >= 'a' && d <= 'f' ? d - 'a' + 10 : -1;
                if (v < 0) {
                    c = 0;
                    break;
                }
                c = c * (hex ? 16 : 10) + (uint32_t)v;
                if (c > 0x10FFFF)
                    c = 0xFFFD;
            }
            if (c >= 0xD800 && c < 0xE000)
                c = 0xFFFD;
        } else if (semi) {
            const size_t n = (size_t)(semi - amp - 1);
            static const struct { const char* name; char c; } names[] = {{"amp", '&'}, {"lt", '<'}, {"gt", '>'}, {"quot", '"'}, {"apos", '\''}};
            for (const auto& e : names)
                if (strlen(e.name) == n && !memcmp(e.name, amp + 1, n))
                    c = (uint8_t)e.c;
        }
        if (c) {
            append_utf8(out, c);
            p = semi + 1;
        } else {
            out += '&';
            p = amp + 1;
        }
    }
    return out;
}

static bool space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
static bool name_end(char c) { return space(c) || c == '/' || c == '>' || c == '='; }

static const char* find(const char* p, const char* end, const char* what)
{
    const size_t n = strlen(what);
    while ((size_t)(end - p) >= n) {
        p = (const char*)memchr(p, what[0], (size_t)(end - p) - n + 1);
        if (!p)
            return nullptr;
        if (!memcmp(p, what, n))
            return p;
        p++;
    }
    return nullptr;
}

static const size_t kMostAttributes = 4096; // one takes 64 bytes of memory, and 2 in the file

XmlReader::Token XmlReader::next()
{
    if (close_now_) {
        close_now_ = false;
        depth_--;
        return Close;
    }
    while (p_ < end_) {
        if (*p_ != '<') {
            const char* lt = (const char*)memchr(p_, '<', (size_t)(end_ - p_));
            if (!lt)
                lt = end_;
            text_ = decode_entities(p_, (size_t)(lt - p_));
            p_ = lt;
            if (depth_)
                return Text;
            continue;
        }
        const size_t left = (size_t)(end_ - p_);
        const char* skip_to = nullptr;
        size_t skip_size = 0;
        if (left >= 4 && !memcmp(p_, "<!--", 4)) {
            skip_to = find(p_ + 4, end_, "-->");
            skip_size = 3;
        } else if (left >= 9 && !memcmp(p_, "<![CDATA[", 9)) {
            const char* e = find(p_ + 9, end_, "]]>");
            text_.assign(p_ + 9, e ? e : end_);
            p_ = e ? e + 3 : end_;
            return Text;
        } else if (left >= 2 && p_[1] == '?') {
            skip_to = find(p_ + 2, end_, "?>");
            skip_size = 2;
        } else if (left >= 2 && p_[1] == '!') {
            // DOCTYPE, maybe with its own list between brackets.
            const char* q = p_ + 2;
            int brackets = 0;
            while (q < end_ && !(*q == '>' && brackets <= 0)) {
                brackets += *q == '[' ? 1 : *q == ']' ? -1 : 0;
                q++;
            }
            skip_to = q < end_ ? q : nullptr;
            skip_size = 1;
        } else {
            const bool close = left >= 2 && p_[1] == '/';
            const char* q = p_ + (close ? 2 : 1);
            const char* n = q;
            while (q < end_ && !name_end(*q))
                q++;
            name_.assign(n, q);
            attributes_.clear();
            bool empty = false;
            while (q < end_ && *q != '>') {
                if (space(*q) || *q == '=') {
                    q++;
                    continue;
                }
                if (*q == '/') {
                    empty = true;
                    q++;
                    continue;
                }
                if (attributes_.size() == kMostAttributes) {
                    attributes_.clear();
                    p_ = end_;
                    return End;
                }
                empty = false;
                const char* a = q;
                while (q < end_ && !name_end(*q))
                    q++;
                std::string key(a, q);
                while (q < end_ && space(*q))
                    q++;
                std::string value;
                if (q < end_ && *q == '=') {
                    q++;
                    while (q < end_ && space(*q))
                        q++;
                    if (q < end_ && (*q == '"' || *q == '\'')) {
                        const char quote = *q++;
                        const char* e = (const char*)memchr(q, quote, (size_t)(end_ - q));
                        if (!e)
                            e = end_;
                        value = decode_entities(q, (size_t)(e - q));
                        q = e < end_ ? e + 1 : end_;
                    }
                }
                if (!key.empty())
                    attributes_.emplace_back(std::move(key), std::move(value));
            }
            if (q >= end_) {
                p_ = end_;
                break;
            }
            p_ = q + 1;
            if (close) {
                if (!depth_)
                    continue;
                depth_--;
                return Close;
            }
            depth_++;
            close_now_ = empty;
            return Open;
        }
        p_ = skip_to ? skip_to + skip_size : end_;
    }
    return End;
}

const char* XmlReader::local() const
{
    const size_t colon = name_.find(':');
    return name_.c_str() + (colon == std::string::npos ? 0 : colon + 1);
}

bool XmlReader::is(const char* local_name) const
{
    return !strcmp(local(), local_name);
}

const std::string* XmlReader::attribute(const char* name) const
{
    for (const auto& a : attributes_)
        if (a.first == name)
            return &a.second;
    for (const auto& a : attributes_) {
        const size_t colon = a.first.find(':');
        if (colon != std::string::npos && !a.first.compare(colon + 1, std::string::npos, name))
            return &a.second;
    }
    return nullptr;
}

std::string XmlReader::get(const char* name, const char* otherwise) const
{
    const std::string* a = attribute(name);
    return a ? *a : otherwise;
}

std::string XmlReader::inner_text()
{
    std::string out;
    const int level = depth_;
    for (Token t; (t = next()) != End;) {
        if (t == Text)
            out += text_;
        else if (t == Close && depth_ < level)
            break;
    }
    return out;
}

void XmlReader::skip()
{
    const int level = depth_;
    for (Token t; (t = next()) != End;)
        if (t == Close && depth_ < level)
            break;
}
