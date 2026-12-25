#include <cstdarg>
#include <cstdio>
#include <cstdlib>

// MinGW brings its own functions for numbers, and all their callers wait in one queue: 24 workbooks
// at the same time took longer than one after another. These are the ones of Windows, that need no
// queue and take no space in the program. <cstdio> and <cstdlib> call them by these names.
extern "C" {
int __mingw_vsnprintf(char* to, size_t size, const char* format, va_list list)
{
    return __stdio_common_vsprintf(_CRT_INTERNAL_PRINTF_STANDARD_SNPRINTF_BEHAVIOR, to, size, format, nullptr, list);
}

int __mingw_snprintf(char* to, size_t size, const char* format, ...)
{
    va_list list;
    va_start(list, format);
    const int n = __mingw_vsnprintf(to, size, format, list);
    va_end(list);
    return n;
}

double __mingw_strtod(const char* s, char** end) { return _strtod_l(s, end, nullptr); }
}
