#pragma once

#include <functional>
#include <string>
#include <vector>

#include "canvas.h"
#include "theme.h"

// The window paints its own controls. A page is one function that puts each control once:
// that gives its picture, where it can be clicked, how the keyboard reaches it, and what a
// screen reader says.

enum class Role : uint8_t { Button, Toggle, Slider, Choice, Field, Item, Text };

// Same name and number, same control in the next frame.
constexpr uint32_t control_id(const char* name, uint32_t number = 0)
{
    uint32_t h = 2166136261u;
    while (*name)
        h = (h ^ (uint8_t)*name++) * 16777619u;
    h = (h ^ number) * 16777619u;
    return h ? h : 1;
}

struct Control {
    uint32_t id = 0;
    Role role = Role::Button;
    RECT r{};
    std::wstring name;  // for screen readers
    std::wstring value; // Choice and Field
    bool enabled = true;
    bool on = false;    // Toggle and Item
    double at = 0, min = 0, max = 0, step = 0; // Slider
    int group = 0;      // arrows move inside a group, and Tab jumps over it

    // They run after the frame is complete, with the lock-free state of the window thread.
    std::function<void()> click;
    std::function<void(double)> slide;
    std::function<void(const std::wstring&)> edit;
    std::wstring hint;  // Field when it is empty
    bool secret = false;
    RECT text_r{};      // Field: where the text goes
    int area = 0;       // of the part that scrolls, or 0
    RECT whole{};       // r is only what can be seen, and is empty when it has to scroll
};

enum class Look : uint8_t { Normal, Accent, Quiet };

class Ui {
public:
    Canvas* c = nullptr;
    const Theme* t = nullptr;
    uint32_t hover = 0, down = 0, focus = 0, editing = 0;
    bool show_focus = false; // only after using the keyboard
    std::vector<Control> controls;
    RECT clip{};             // controls outside cannot be clicked
    int area = 0;            // for the next controls

    int s(int logical) const { return c->s(logical); }

    // Adds a control and says how the mouse is on it.
    struct State { bool hover, down, focus; };
    State put(Control control);

    void button(uint32_t id, const RECT& r, const wchar_t* glyph, const std::wstring& text, Look look, std::function<void()> click, bool enabled = true, const std::wstring& name = L"");
    int button_width(const wchar_t* glyph, const std::wstring& text) const; // for the text
    void toggle(uint32_t id, const RECT& r, const std::wstring& text, bool on, std::function<void()> click);
    void slider(uint32_t id, const RECT& r, const std::wstring& name, double at, double min, double max, double step, std::function<void(double)> slide);
    void choice(uint32_t id, const RECT& r, const std::wstring& name, const std::wstring& value, std::function<void()> click);
    void field(uint32_t id, const RECT& r, const std::wstring& name, const std::wstring& value, const std::wstring& hint, std::function<void(const std::wstring&)> edit, bool secret = false,
               const wchar_t* glyph = nullptr);
    void label(Font f, const std::wstring& text, const RECT& r, COLORREF color, Align a = Align::Left); // also read aloud
    void progress(const RECT& r, double done); // under 0 is unknown
    void scrollbar(const RECT& area, int content, int offset);
    void focus_ring(const RECT& r, int radius);

    COLORREF fill_for(const State& st, COLORREF normal) const;
};

const Control* find_control(const std::vector<Control>& all, uint32_t id);
const Control* control_at(const std::vector<Control>& all, POINT p); // the one on top
uint32_t next_stop(const std::vector<Control>& all, uint32_t from, int direction);    // Tab
uint32_t next_in_group(const std::vector<Control>& all, uint32_t from, int direction); // arrows
