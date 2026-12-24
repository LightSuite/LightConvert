#pragma once

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>

#include <utility>

#ifdef LC_DPI // to see another scale without changing the one of the screen: LC_FLAGS=-DLC_DPI=144
#define GetDpiForWindow(window) LC_DPI
#endif

// Owns a COM object.
template <class T> class Com {
public:
    Com() = default;
    Com(const Com& o) : p_(o.p_)
    {
        if (p_)
            p_->AddRef();
    }
    Com(Com&& o) noexcept : p_(o.p_) { o.p_ = nullptr; }
    Com& operator=(Com o) noexcept
    {
        std::swap(p_, o.p_);
        return *this;
    }
    ~Com() { reset(); }
    void reset()
    {
        if (p_)
            p_->Release();
        p_ = nullptr;
    }
    T* get() const { return p_; }
    T* operator->() const { return p_; }
    explicit operator bool() const { return p_ != nullptr; }

    // For functions that give an object.
    T** put()
    {
        reset();
        return &p_;
    }
    void** put_void() { return reinterpret_cast<void**>(put()); }

    // Shares an object that someone else owns.
    static Com share(T* p)
    {
        Com c;
        c.p_ = p;
        if (p)
            p->AddRef();
        return c;
    }
    template <class U> Com<U> as() const
    {
        Com<U> out;
        if (p_)
            p_->QueryInterface(__uuidof(U), out.put_void());
        return out;
    }

private:
    T* p_ = nullptr;
};

// COM for the current thread.
struct ComThread {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED | COINIT_DISABLE_OLE1DDE);
    ~ComThread()
    {
        if (SUCCEEDED(hr))
            CoUninitialize();
    }
};

// A function of a DLL that is loaded only when it is needed, always from the Windows folder.
// Returns nullptr when this Windows does not have it.
void* system_function(const wchar_t* dll, const char* name);
template <class F> F system_function_as(const wchar_t* dll, const char* name)
{
    return reinterpret_cast<F>(system_function(dll, name));
}
