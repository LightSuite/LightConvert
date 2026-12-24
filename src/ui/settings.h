#pragma once

#include <string>

#include "theme.h"

// What the program remembers, in %APPDATA%\LightConvert\settings.ini.
struct Settings {
    ThemeMode theme = ThemeMode::System;
    std::wstring save_to; // empty saves next to the original
    RECT window{};        // empty the first time
    bool maximized = false;
};

Settings load_settings();
void save_settings(const Settings& s);
