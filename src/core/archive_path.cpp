#include "archive_path.h"

#include <cstring>

#include "text.h"

// CON, NUL, COM1... are devices with any extension: "nul.txt" is NUL.
static bool device_name(const std::string& part)
{
    std::string base = part.substr(0, part.find('.'));
    while (!base.empty() && base.back() == ' ')
        base.pop_back();
    for (char& c : base)
        c = c >= 'a' && c <= 'z' ? (char)(c - 32) : c;
    for (const char* name : {"CON", "PRN", "AUX", "NUL", "CONIN$", "CONOUT$"})
        if (base == name)
            return true;
    if (base.compare(0, 3, "COM") != 0 && base.compare(0, 3, "LPT") != 0)
        return false;
    const std::string n = base.substr(3);
    return (n.size() == 1 && n[0] >= '0' && n[0] <= '9') || n == "\xC2\xB9" || n == "\xC2\xB2" || n == "\xC2\xB3"; // superscripts count too
}

// Control characters, what Windows does not accept, and the marks that make "gpj.exe" look like
// "exe.jpg".
static bool bad_character(uint32_t c)
{
    return c < 32 || (c >= 127 && c < 160) || (c < 127 && strchr("<>:\"|?*", (int)c)) || (c >= 0x202A && c <= 0x202E) || (c >= 0x2066 && c <= 0x2069);
}

std::string safe_entry_name(const std::string& name, bool* changed)
{
    std::string out;
    if (!name.empty() && (name[0] == '/' || name[0] == '\\'))
        *changed = true;
    for (size_t at = 0; at < name.size();) {
        size_t end = name.find_first_of("/\\", at);
        if (end == std::string::npos)
            end = name.size();
        if (out.empty() && end - at >= 2 && name[at + 1] == ':' && (name[at] | 32) >= 'a' && (name[at] | 32) <= 'z') {
            at += 2; // drive
            *changed = true;
        }
        const char *p = name.data() + at, *stop = name.data() + end;
        std::string part;
        while (p < stop) {
            const uint32_t c = next_utf8(p, stop);
            if (bad_character(c)) {
                part += '_';
                *changed = true;
            } else {
                append_utf8(part, c);
            }
        }
        at = end + 1;
        if (part.empty() || part == ".")
            continue;
        if (part == "..") {
            *changed = true;
            continue;
        }
        // Windows drops dots and spaces at the end, so "a." and "a" would be the same file.
        for (size_t i = part.size(); i-- > 0 && (part[i] == '.' || part[i] == ' ');) {
            part[i] = '_';
            *changed = true;
        }
        if (device_name(part)) {
            part.insert(0, 1, '_');
            *changed = true;
        }
        if (!out.empty())
            out += '/';
        out += part;
    }
    return out;
}
