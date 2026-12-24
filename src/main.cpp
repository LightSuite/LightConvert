#include "win.h"

#include <cstdlib>
#include <shellapi.h>

#include "cli.h"
#include "ui/main_window.h"

// The one of the library writes the name of the exception, and brings 87 KB to do it.
namespace __gnu_cxx {
void __verbose_terminate_handler() { abort(); }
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
    return options ? run_cli(args) : run_window(args);
}
