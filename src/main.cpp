#include "win.h"

#include <cstdlib>
#include <shellapi.h>

#include "cli.h"
#include "pdf_process.h"
#include "ui/main_window.h"

// The one of the library writes the name of the exception, and brings 87 KB to do it.
namespace __gnu_cxx {
void __verbose_terminate_handler() { abort(); }
}

// The library fills this value with rand_s, that loads cryptbase.dll before wWinMain can say from
// where, so one in the folder of the program would run.
extern "C" {
uintptr_t __stack_chk_guard;
[[noreturn]] void __stack_chk_fail() { abort(); }
}

__attribute__((constructor(101), no_stack_protector)) static void fill_guard()
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    __stack_chk_guard = ((uintptr_t)t.QuadPart * 0x9E3779B97F4A7C15 ^ reinterpret_cast<uintptr_t>(&t) ^ (uintptr_t)GetCurrentThreadId() << 32) & ~(uintptr_t)0xFF;
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    // DLLs only from the Windows folder, never from the folder of the program. The ones that are
    // linked load before this, so they can only be the ones that Windows always takes from there.
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);

    std::vector<std::wstring> args;
    int count = 0;
    wchar_t** list = CommandLineToArgvW(GetCommandLineW(), &count);
    bool options = false;
    for (int i = 1; list && i < count; i++) {
        args.push_back(list[i]);
        options = options || args.back().compare(0, 2, L"--") == 0;
    }
    LocalFree(list);
    if (args.size() == 1 && args[0] == kPdfChild)
        return pdf_child();
    const int code = options ? run_cli(args) : run_window(args);
    // A conversion that Windows never ends keeps its thread, and nothing may be taken away from it.
    TerminateProcess(GetCurrentProcess(), (UINT)code);
    return code;
}
