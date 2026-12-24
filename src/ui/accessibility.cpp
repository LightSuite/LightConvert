#include "accessibility.h"

#include <uiautomation.h>

#include "win.h"

// Calls arrive in the thread of the window (ProviderOptions_UseComThreading), so there are no
// locks. Objects keep only the number of a control and look for it each time.
// These classes are not in an unnamed namespace on purpose: see AGENTS.md.

static HWND s_window = nullptr;
static AccessibilityHost s_calls{};
static uint32_t s_last_focus = 0;

struct LastControl {
    uint32_t id;
    double at;
    bool on;
};
static std::vector<LastControl> s_last;

struct UiaFunctions {
    decltype(&UiaReturnRawElementProvider) return_provider;
    decltype(&UiaHostProviderFromHwnd) host_provider;
    decltype(&UiaClientsAreListening) listening;
    decltype(&UiaRaiseStructureChangedEvent) structure_changed;
    decltype(&UiaRaiseAutomationEvent) raise_event;
    decltype(&UiaRaiseAutomationPropertyChangedEvent) property_changed;
    decltype(&UiaDisconnectProvider) disconnect;
};
static UiaFunctions s_uia{};

static bool load_uia()
{
    static const bool good = [] {
        const wchar_t dll[] = L"uiautomationcore.dll";
        s_uia.return_provider = system_function_as<decltype(s_uia.return_provider)>(dll, "UiaReturnRawElementProvider");
        s_uia.host_provider = system_function_as<decltype(s_uia.host_provider)>(dll, "UiaHostProviderFromHwnd");
        s_uia.listening = system_function_as<decltype(s_uia.listening)>(dll, "UiaClientsAreListening");
        s_uia.structure_changed = system_function_as<decltype(s_uia.structure_changed)>(dll, "UiaRaiseStructureChangedEvent");
        s_uia.raise_event = system_function_as<decltype(s_uia.raise_event)>(dll, "UiaRaiseAutomationEvent");
        s_uia.property_changed = system_function_as<decltype(s_uia.property_changed)>(dll, "UiaRaiseAutomationPropertyChangedEvent");
        s_uia.disconnect = system_function_as<decltype(s_uia.disconnect)>(dll, "UiaDisconnectProvider");
        return s_uia.return_provider && s_uia.host_provider && s_uia.listening && s_uia.structure_changed && s_uia.raise_event && s_uia.property_changed && s_uia.disconnect;
    }();
    return good;
}

static const ProviderOptions kProviderOptions = (ProviderOptions)(ProviderOptions_ServerSideProvider | ProviderOptions_UseComThreading);

static void set_bool(VARIANT* v, bool value)
{
    v->vt = VT_BOOL;
    v->boolVal = value ? VARIANT_TRUE : VARIANT_FALSE;
}

static void set_text(VARIANT* v, const std::wstring& text)
{
    v->vt = VT_BSTR;
    v->bstrVal = SysAllocStringLen(text.data(), (UINT)text.size());
}

class AccessibleRoot;
static AccessibleRoot* s_root = nullptr;
static HRESULT make_item(uint32_t id, IRawElementProviderFragment** out);
static HRESULT give_root(IRawElementProviderFragmentRoot** out);

class AccessibleItem final : public IRawElementProviderSimple, public IRawElementProviderFragment, public IInvokeProvider, public IToggleProvider, public IRangeValueProvider, public IValueProvider, public ISelectionItemProvider {
public:
    explicit AccessibleItem(uint32_t id) : id_(id) {}

    STDMETHODIMP QueryInterface(REFIID iid, void** out) override
    {
        if (iid == __uuidof(IUnknown) || iid == __uuidof(IRawElementProviderSimple))
            *out = static_cast<IRawElementProviderSimple*>(this);
        else if (iid == __uuidof(IRawElementProviderFragment))
            *out = static_cast<IRawElementProviderFragment*>(this);
        else if (iid == __uuidof(IInvokeProvider))
            *out = static_cast<IInvokeProvider*>(this);
        else if (iid == __uuidof(IToggleProvider))
            *out = static_cast<IToggleProvider*>(this);
        else if (iid == __uuidof(IRangeValueProvider))
            *out = static_cast<IRangeValueProvider*>(this);
        else if (iid == __uuidof(IValueProvider))
            *out = static_cast<IValueProvider*>(this);
        else if (iid == __uuidof(ISelectionItemProvider))
            *out = static_cast<ISelectionItemProvider*>(this);
        else {
            *out = nullptr;
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return (ULONG)InterlockedIncrement(&refs_); }
    STDMETHODIMP_(ULONG) Release() override
    {
        const LONG n = InterlockedDecrement(&refs_);
        if (!n)
            delete this;
        return (ULONG)n;
    }

    // IRawElementProviderSimple
    STDMETHODIMP get_ProviderOptions(ProviderOptions* out) override
    {
        *out = kProviderOptions;
        return S_OK;
    }
    STDMETHODIMP GetPatternProvider(PATTERNID pattern, IUnknown** out) override
    {
        *out = nullptr;
        const Control* c = get();
        if (!c)
            return UIA_E_ELEMENTNOTAVAILABLE;
        const Role r = c->role;
        if ((pattern == UIA_InvokePatternId && (r == Role::Button || r == Role::Item || r == Role::Choice)) || (pattern == UIA_TogglePatternId && r == Role::Toggle) ||
            (pattern == UIA_RangeValuePatternId && r == Role::Slider) || (pattern == UIA_ValuePatternId && (r == Role::Field || r == Role::Choice)) ||
            (pattern == UIA_SelectionItemPatternId && r == Role::Item && c->group == 1)) {
            *out = static_cast<IRawElementProviderSimple*>(this);
            AddRef();
        }
        return S_OK;
    }
    STDMETHODIMP GetPropertyValue(PROPERTYID property, VARIANT* out) override
    {
        VariantInit(out);
        const Control* c = get();
        if (!c)
            return UIA_E_ELEMENTNOTAVAILABLE;
        switch (property) {
        case UIA_NamePropertyId: set_text(out, c->name); break;
        case UIA_AutomationIdPropertyId: set_text(out, std::to_wstring(id_)); break;
        case UIA_ControlTypePropertyId: {
            static const long types[] = {UIA_ButtonControlTypeId, UIA_CheckBoxControlTypeId, UIA_SliderControlTypeId, UIA_ComboBoxControlTypeId, UIA_EditControlTypeId, UIA_ListItemControlTypeId, UIA_TextControlTypeId};
            out->vt = VT_I4;
            out->lVal = types[(int)c->role];
            break;
        }
        case UIA_IsEnabledPropertyId: set_bool(out, c->enabled); break;
        case UIA_IsKeyboardFocusablePropertyId: set_bool(out, c->enabled && c->role != Role::Text); break;
        case UIA_HasKeyboardFocusPropertyId: set_bool(out, s_calls.focused() == id_); break;
        case UIA_IsPasswordPropertyId: set_bool(out, c->secret); break;
        case UIA_IsOffscreenPropertyId: set_bool(out, IsRectEmpty(&c->r)); break;
        case UIA_IsControlElementPropertyId:
        case UIA_IsContentElementPropertyId: set_bool(out, true); break;
        }
        return S_OK;
    }
    STDMETHODIMP get_HostRawElementProvider(IRawElementProviderSimple** out) override
    {
        *out = nullptr;
        return S_OK;
    }

    // IRawElementProviderFragment
    STDMETHODIMP Navigate(NavigateDirection direction, IRawElementProviderFragment** out) override
    {
        *out = nullptr;
        if (direction == NavigateDirection_Parent) {
            Com<IRawElementProviderFragmentRoot> root;
            const HRESULT hr = give_root(root.put());
            return FAILED(hr) ? hr : root->QueryInterface(__uuidof(IRawElementProviderFragment), (void**)out);
        }
        if (direction != NavigateDirection_NextSibling && direction != NavigateDirection_PreviousSibling)
            return S_OK;
        const std::vector<Control>& all = s_calls.controls();
        for (size_t i = 0; i < all.size(); i++) {
            if (all[i].id != id_)
                continue;
            if (direction == NavigateDirection_NextSibling)
                return i + 1 < all.size() ? make_item(all[i + 1].id, out) : S_OK;
            return i ? make_item(all[i - 1].id, out) : S_OK;
        }
        return UIA_E_ELEMENTNOTAVAILABLE;
    }
    STDMETHODIMP GetRuntimeId(SAFEARRAY** out) override
    {
        *out = SafeArrayCreateVector(VT_I4, 0, 2);
        if (!*out)
            return E_OUTOFMEMORY;
        int parts[2] = {UiaAppendRuntimeId, (int)id_};
        for (LONG i = 0; i < 2; i++)
            SafeArrayPutElement(*out, &i, &parts[i]);
        return S_OK;
    }
    STDMETHODIMP get_BoundingRectangle(UiaRect* out) override
    {
        *out = {};
        const Control* c = get();
        if (!c)
            return UIA_E_ELEMENTNOTAVAILABLE;
        POINT p{c->r.left, c->r.top};
        ClientToScreen(s_window, &p);
        *out = UiaRect{(double)p.x, (double)p.y, (double)(c->r.right - c->r.left), (double)(c->r.bottom - c->r.top)};
        return S_OK;
    }
    STDMETHODIMP GetEmbeddedFragmentRoots(SAFEARRAY** out) override
    {
        *out = nullptr;
        return S_OK;
    }
    STDMETHODIMP SetFocus() override
    {
        if (!get())
            return UIA_E_ELEMENTNOTAVAILABLE;
        s_calls.focus(id_);
        return S_OK;
    }
    STDMETHODIMP get_FragmentRoot(IRawElementProviderFragmentRoot** out) override { return give_root(out); }

    // IInvokeProvider and IToggleProvider
    STDMETHODIMP Invoke() override { return activate(); }
    STDMETHODIMP Toggle() override { return activate(); }
    STDMETHODIMP get_ToggleState(ToggleState* out) override
    {
        const Control* c = get();
        *out = c && c->on ? ToggleState_On : ToggleState_Off;
        return c ? S_OK : UIA_E_ELEMENTNOTAVAILABLE;
    }

    // ISelectionItemProvider, for the list of files
    STDMETHODIMP Select() override { return activate(); }
    STDMETHODIMP AddToSelection() override { return UIA_E_INVALIDOPERATION; }
    STDMETHODIMP RemoveFromSelection() override { return UIA_E_INVALIDOPERATION; }
    STDMETHODIMP get_IsSelected(BOOL* out) override
    {
        const Control* c = get();
        *out = c && c->on;
        return c ? S_OK : UIA_E_ELEMENTNOTAVAILABLE;
    }
    STDMETHODIMP get_SelectionContainer(IRawElementProviderSimple** out) override
    {
        *out = nullptr;
        return S_OK;
    }

    // IRangeValueProvider
    STDMETHODIMP SetValue(double value) override
    {
        const Control* c = get();
        if (!c)
            return UIA_E_ELEMENTNOTAVAILABLE;
        if (!(value >= c->min && value <= c->max))
            return E_INVALIDARG;
        s_calls.slide(id_, value);
        return S_OK;
    }
    STDMETHODIMP get_Value(double* out) override { return number(out, &Control::at, 1); }
    STDMETHODIMP get_Maximum(double* out) override { return number(out, &Control::max, 1); }
    STDMETHODIMP get_Minimum(double* out) override { return number(out, &Control::min, 1); }
    STDMETHODIMP get_SmallChange(double* out) override { return number(out, &Control::step, 1); }
    STDMETHODIMP get_LargeChange(double* out) override { return number(out, &Control::step, 10); }

    // IValueProvider
    STDMETHODIMP SetValue(LPCWSTR value) override
    {
        const Control* c = get();
        if (!c)
            return UIA_E_ELEMENTNOTAVAILABLE;
        if (c->role != Role::Field || !value)
            return UIA_E_INVALIDOPERATION;
        s_calls.edit(id_, value);
        return S_OK;
    }
    STDMETHODIMP get_Value(BSTR* out) override
    {
        *out = nullptr;
        const Control* c = get();
        if (!c)
            return UIA_E_ELEMENTNOTAVAILABLE;
        if (c->secret)
            return E_ACCESSDENIED;
        *out = SysAllocStringLen(c->value.data(), (UINT)c->value.size());
        return S_OK;
    }
    STDMETHODIMP get_IsReadOnly(BOOL* out) override // the same for both
    {
        const Control* c = get();
        *out = !(c && c->enabled && c->role != Role::Choice);
        return S_OK;
    }

private:
    ~AccessibleItem() = default;
    const Control* get() const { return s_window ? find_control(s_calls.controls(), id_) : nullptr; }
    HRESULT number(double* out, double Control::*member, double by) const
    {
        const Control* c = get();
        *out = c ? c->*member * by : 0;
        return c ? S_OK : UIA_E_ELEMENTNOTAVAILABLE;
    }
    HRESULT activate()
    {
        const Control* c = get();
        if (!c)
            return UIA_E_ELEMENTNOTAVAILABLE;
        if (!c->enabled)
            return UIA_E_ELEMENTNOTENABLED;
        s_calls.activate(id_);
        return S_OK;
    }

    LONG refs_ = 1;
    uint32_t id_;
};

static HRESULT make_item(uint32_t id, IRawElementProviderFragment** out)
{
    *out = new AccessibleItem(id);
    return S_OK;
}

class AccessibleRoot final : public IRawElementProviderSimple, public IRawElementProviderFragment, public IRawElementProviderFragmentRoot {
public:
    STDMETHODIMP QueryInterface(REFIID iid, void** out) override
    {
        if (iid == __uuidof(IUnknown) || iid == __uuidof(IRawElementProviderSimple))
            *out = static_cast<IRawElementProviderSimple*>(this);
        else if (iid == __uuidof(IRawElementProviderFragment))
            *out = static_cast<IRawElementProviderFragment*>(this);
        else if (iid == __uuidof(IRawElementProviderFragmentRoot))
            *out = static_cast<IRawElementProviderFragmentRoot*>(this);
        else {
            *out = nullptr;
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return (ULONG)InterlockedIncrement(&refs_); }
    STDMETHODIMP_(ULONG) Release() override
    {
        const LONG n = InterlockedDecrement(&refs_);
        if (!n)
            delete this;
        return (ULONG)n;
    }

    STDMETHODIMP get_ProviderOptions(ProviderOptions* out) override
    {
        *out = kProviderOptions;
        return S_OK;
    }
    STDMETHODIMP GetPatternProvider(PATTERNID, IUnknown** out) override
    {
        *out = nullptr;
        return S_OK;
    }
    STDMETHODIMP GetPropertyValue(PROPERTYID, VARIANT* out) override
    {
        VariantInit(out); // Windows gives the ones of the window
        return S_OK;
    }
    STDMETHODIMP get_HostRawElementProvider(IRawElementProviderSimple** out) override
    {
        *out = nullptr;
        return s_window ? s_uia.host_provider(s_window, out) : UIA_E_ELEMENTNOTAVAILABLE;
    }
    STDMETHODIMP Navigate(NavigateDirection direction, IRawElementProviderFragment** out) override
    {
        *out = nullptr;
        if (!s_window)
            return UIA_E_ELEMENTNOTAVAILABLE;
        const std::vector<Control>& all = s_calls.controls();
        if (!all.empty() && direction == NavigateDirection_FirstChild)
            return make_item(all.front().id, out);
        if (!all.empty() && direction == NavigateDirection_LastChild)
            return make_item(all.back().id, out);
        return S_OK;
    }
    STDMETHODIMP GetRuntimeId(SAFEARRAY** out) override
    {
        *out = nullptr;
        return S_OK;
    }
    STDMETHODIMP get_BoundingRectangle(UiaRect* out) override
    {
        *out = {};
        return S_OK;
    }
    STDMETHODIMP GetEmbeddedFragmentRoots(SAFEARRAY** out) override
    {
        *out = nullptr;
        return S_OK;
    }
    STDMETHODIMP SetFocus() override { return S_OK; }
    STDMETHODIMP get_FragmentRoot(IRawElementProviderFragmentRoot** out) override
    {
        *out = this;
        AddRef();
        return S_OK;
    }
    STDMETHODIMP ElementProviderFromPoint(double x, double y, IRawElementProviderFragment** out) override
    {
        *out = nullptr;
        if (!s_window)
            return UIA_E_ELEMENTNOTAVAILABLE;
        POINT p{(LONG)x, (LONG)y};
        ScreenToClient(s_window, &p);
        const std::vector<Control>& all = s_calls.controls();
        for (size_t i = all.size(); i--;)
            if (PtInRect(&all[i].r, p))
                return make_item(all[i].id, out);
        return S_OK;
    }
    STDMETHODIMP GetFocus(IRawElementProviderFragment** out) override
    {
        *out = nullptr;
        const uint32_t id = s_window ? s_calls.focused() : 0;
        return id ? make_item(id, out) : S_OK;
    }

private:
    ~AccessibleRoot() = default;
    LONG refs_ = 1;
};

static HRESULT give_root(IRawElementProviderFragmentRoot** out)
{
    *out = s_root;
    if (!s_root)
        return UIA_E_ELEMENTNOTAVAILABLE;
    s_root->AddRef();
    return S_OK;
}

void accessibility_begin(HWND window, const AccessibilityHost& host)
{
    s_window = window;
    s_calls = host;
}

LRESULT accessibility_object(WPARAM w, LPARAM l)
{
    if ((long)l != (long)UiaRootObjectId || !s_window || !load_uia())
        return 0;
    if (!s_root) {
        s_root = new AccessibleRoot;
        s_last_focus = s_calls.focused();
    }
    return s_uia.return_provider(s_window, w, l, static_cast<IRawElementProviderSimple*>(s_root));
}

static Com<IRawElementProviderSimple> simple_item(uint32_t id)
{
    Com<IRawElementProviderFragment> item;
    make_item(id, item.put());
    return item.as<IRawElementProviderSimple>();
}

void accessibility_changed()
{
    if (!s_root || !s_uia.listening())
        return;
    const std::vector<Control>& all = s_calls.controls();
    bool same = all.size() == s_last.size();
    for (size_t i = 0; same && i < all.size(); i++)
        same = all[i].id == s_last[i].id;
    if (!same)
        s_uia.structure_changed(static_cast<IRawElementProviderSimple*>(s_root), StructureChangeType_ChildrenInvalidated, nullptr, 0);
    for (size_t i = 0; same && i < all.size(); i++) {
        VARIANT a{}, b{};
        if (all[i].role == Role::Slider && all[i].at != s_last[i].at) {
            a.vt = b.vt = VT_R8;
            a.dblVal = s_last[i].at;
            b.dblVal = all[i].at;
            s_uia.property_changed(simple_item(all[i].id).get(), UIA_RangeValueValuePropertyId, a, b);
        } else if (all[i].role == Role::Toggle && all[i].on != s_last[i].on) {
            a.vt = b.vt = VT_I4;
            a.lVal = s_last[i].on;
            b.lVal = all[i].on;
            s_uia.property_changed(simple_item(all[i].id).get(), UIA_ToggleToggleStatePropertyId, a, b);
        }
    }
    s_last.clear();
    for (const Control& c : all)
        s_last.push_back({c.id, c.at, c.on});

    const uint32_t focus = s_calls.focused();
    if (focus != s_last_focus && find_control(all, focus))
        s_uia.raise_event(simple_item(focus).get(), UIA_AutomationFocusChangedEventId);
    s_last_focus = focus;
}

void accessibility_end()
{
    if (s_root) {
        s_uia.return_provider(s_window, 0, 0, nullptr);
        s_uia.disconnect(static_cast<IRawElementProviderSimple*>(s_root));
        s_root->Release();
        s_root = nullptr;
    }
    s_window = nullptr;
}
