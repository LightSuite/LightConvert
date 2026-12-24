#include "settings.h"

#include "files.h"

static std::wstring settings_file()
{
    wchar_t folder[MAX_PATH];
    const DWORD n = GetEnvironmentVariableW(L"APPDATA", folder, MAX_PATH);
    return n && n < MAX_PATH ? std::wstring(folder) + L"\\LightConvert\\settings.ini" : L"";
}

static const wchar_t kSection[] = L"LightConvert";

Settings load_settings()
{
    Settings s;
    const std::wstring file = settings_file();
    const auto number = [&](const wchar_t* key) { return (int)GetPrivateProfileIntW(kSection, key, 0, file.c_str()); };
    const int theme = number(L"theme");
    s.theme = theme == 1 ? ThemeMode::Light : theme == 2 ? ThemeMode::Dark : ThemeMode::System;
    s.window = RECT{number(L"left"), number(L"top"), number(L"right"), number(L"bottom")};
    s.maximized = number(L"maximized") != 0;
    std::wstring folder(32768, 0);
    folder.resize(GetPrivateProfileStringW(kSection, L"save_to", L"", &folder[0], (DWORD)folder.size(), file.c_str()));
    s.save_to = folder;
    return s;
}

void save_settings(const Settings& s)
{
    const std::wstring file = settings_file();
    if (file.empty() || !make_folder(file_folder(file)))
        return;
    // Windows writes this kind of file in the old code page unless it already is UTF-16.
    if (!file_exists(file)) {
        const HANDLE h = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr);
        DWORD n;
        if (h != INVALID_HANDLE_VALUE) {
            WriteFile(h, L"\xFEFF[LightConvert]\r\n", 34, &n, nullptr);
            CloseHandle(h);
        }
    }
    const auto put = [&](const wchar_t* key, const std::wstring& value) { WritePrivateProfileStringW(kSection, key, value.c_str(), file.c_str()); };
    put(L"theme", std::to_wstring((int)s.theme));
    put(L"left", std::to_wstring(s.window.left));
    put(L"top", std::to_wstring(s.window.top));
    put(L"right", std::to_wstring(s.window.right));
    put(L"bottom", std::to_wstring(s.window.bottom));
    put(L"maximized", s.maximized ? L"1" : L"0");
    put(L"save_to", s.save_to);
}
