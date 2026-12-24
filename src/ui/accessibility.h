#pragma once

#include "ui.h"

// Screen readers (UI Automation) over the controls that the window paints. Its DLL loads the
// first time that a program asks for it.
struct AccessibilityHost {
    const std::vector<Control>& (*controls)();
    void (*activate)(uint32_t id);
    void (*slide)(uint32_t id, double value);
    void (*edit)(uint32_t id, const std::wstring& value);
    void (*focus)(uint32_t id);
    uint32_t (*focused)();
};

void accessibility_begin(HWND window, const AccessibilityHost& host);
LRESULT accessibility_object(WPARAM w, LPARAM l); // WM_GETOBJECT; 0 when it is not for this
void accessibility_changed();                     // after each frame
void accessibility_end();                         // before the window goes away
