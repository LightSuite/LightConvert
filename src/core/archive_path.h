#pragma once

#include <string>

// Names from archives are hostile: "../../x", "C:\x", "a.txt:hidden", "CON"... Gives a relative
// path with "/" that is safe to extract in Windows, without a slash at the end. Empty when
// nothing is left. changed becomes true when the name lost something that matters.
std::string safe_entry_name(const std::string& name, bool* changed);
