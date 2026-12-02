// taptb.dll - XAML diagnostics TAP. It is loaded INTO explorer.exe (by ClearTaskbar.exe,
// through a WH_CALLWNDPROC hook) and it is the piece that actually clears the taskbar:
//
//   Taskbar.TaskbarFrame > Grid#RootGrid > Taskbar.TaskbarBackground#BackgroundControl > Grid
//       > Rectangle#BackgroundFill     <- the taskbar background
//       > Rectangle#BackgroundStroke   <- the 1px separator line on top
//
// Both are set to Opacity 0, and the BackgroundControl itself too, so the XAML layer draws
// nothing and the taskbar window (made transparent by ClearTaskbar.exe) shows the desktop.
//
// Why the DLL does the attaching itself: InitializeXamlDiagnosticsEx only works reliably when
// it is called from *inside* the XAML process (that is what TranslucentTB and the Windhawk
// taskbar mods do). Calling it from another process fails with 0x80070490 (ERROR_NOT_FOUND).
//
// Build: see build.bat (MSVC, x64, static CRT).

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <new>
#include <stdarg.h>
#include <stdio.h>
#include <hstring.h>
#include <ocidl.h>
#include <inspectable.h>
#include <windows.ui.xaml.h>
#include <xamlom.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

// {5C0B6A4E-8B0E-4B1D-9E6F-2F1A7D3C9A11}  (must match ClearTaskbar.cpp)
static const CLSID CLSID_TaskbarTap =
    { 0x5c0b6a4e, 0x8b0e, 0x4b1d, { 0x9e, 0x6f, 0x2f, 0x1a, 0x7d, 0x3c, 0x9a, 0x11 } };

// The host creates this before installing the hook; we signal it once the tree is attached.
static const wchar_t* kReadyEventName = L"Local\\ClearTaskbarTapReady";

static HINSTANCE g_hinst = nullptr;

static void TapLog(const char* fmt, ...)
{
    char buf[400];
    va_list a;
    va_start(a, fmt);
    vsnprintf(buf, sizeof(buf), fmt, a);
    va_end(a);

    wchar_t path[MAX_PATH];
    if (!GetTempPathW(MAX_PATH, path)) return;
    if (wcscat_s(path, MAX_PATH, L"ClearTaskbar.log") != 0) return;
    HANDLE f = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD w;
    WriteFile(f, buf, (DWORD)lstrlenA(buf), &w, nullptr);
    WriteFile(f, "\r\n", 2, &w, nullptr);
    CloseHandle(f);
}

static void SignalReady()
{
    HANDLE ev = OpenEventW(EVENT_MODIFY_STATE, FALSE, kReadyEventName);
    if (!ev) return;
    SetEvent(ev);
    CloseHandle(ev);
}

static void TapLogW(const wchar_t* fmt, const wchar_t* a, const wchar_t* b)
{
    wchar_t wide[512];
    _snwprintf_s(wide, _countof(wide), _TRUNCATE, fmt, a, b);
    char utf8[1024] = {};
    WideCharToMultiByte(CP_UTF8, 0, wide, -1, utf8, sizeof(utf8), nullptr, nullptr);
    TapLog("[tap] %s", utf8);
}

class Tap final : public IObjectWithSite, public IVisualTreeServiceCallback2
{
    LONG m_ref = 1;
    ComPtr<IUnknown> m_site;
    ComPtr<IXamlDiagnostics> m_diag;
    ComPtr<IVisualTreeService> m_tree;
    int m_hidden = 0;

    // True when the element's parent is a taskbar *flyout* background
    // (Taskbar.TaskbarBackground#HoverFlyoutBackgroundControl and friends), whose inner
    // rectangles are named exactly like the taskbar ones - those must stay untouched.
    bool ParentIsFlyout(InstanceHandle parent)
    {
        if (!parent || !m_diag) return false;
        ComPtr<IInspectable> obj;
        if (FAILED(m_diag->GetIInspectableFromHandle(parent, obj.GetAddressOf()))) return false;
        ComPtr<ABI::Windows::UI::Xaml::IFrameworkElement> fe;
        if (FAILED(obj.As(&fe))) return false;
        HSTRING name = nullptr;
        if (FAILED(fe->get_Name(&name)) || !name) return false;
        UINT32 len = 0;
        const wchar_t* raw = WindowsGetStringRawBuffer(name, &len);
        bool flyout = raw && wcsstr(raw, L"Flyout") != nullptr;
        WindowsDeleteString(name);
        return flyout;
    }

    bool Zero(InstanceHandle h, const wchar_t* name, const wchar_t* type)
    {
        ComPtr<IInspectable> obj;
        if (FAILED(m_diag->GetIInspectableFromHandle(h, obj.GetAddressOf()))) return false;
        ComPtr<ABI::Windows::UI::Xaml::IUIElement> ui;
        if (FAILED(obj.As(&ui))) return false;
        if (FAILED(ui->put_Opacity(0.0))) return false;
        ++m_hidden;
        TapLogW(L"hid %ls (%ls)", name, type);
        return true;
    }

public:
    // IUnknown (one AddRef/Release covers both bases)
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IObjectWithSite))
            *ppv = static_cast<IObjectWithSite*>(this);
        else if (riid == __uuidof(IVisualTreeServiceCallback) || riid == __uuidof(IVisualTreeServiceCallback2))
            *ppv = static_cast<IVisualTreeServiceCallback2*>(this);
        else { *ppv = nullptr; return E_NOINTERFACE; }
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&m_ref); }
    STDMETHODIMP_(ULONG) Release() override
    {
        ULONG r = InterlockedDecrement(&m_ref);
        if (!r) delete this;
        return r;
    }

    // IObjectWithSite - called by the XAML diagnostics infrastructure inside explorer.
    STDMETHODIMP SetSite(IUnknown* site) override
    {
        m_site = site;
        if (!site) return S_OK;

        HRESULT hr = site->QueryInterface(IID_PPV_ARGS(m_diag.GetAddressOf()));
        if (FAILED(hr)) { TapLog("[tap] no IXamlDiagnostics hr=0x%08X", (unsigned)hr); return hr; }

        ComPtr<IVisualTreeService> tree;
        hr = m_diag.As(&tree);
        if (FAILED(hr)) { TapLog("[tap] no IVisualTreeService hr=0x%08X", (unsigned)hr); return hr; }
        m_tree = tree;

        // Replays the existing tree as Add mutations, then keeps new elements coming.
        hr = m_tree->AdviseVisualTreeChange(this);
        TapLog("[tap] advise hr=0x%08X, hid %d element(s)", (unsigned)hr, m_hidden);
        SignalReady();
        return hr;
    }
    STDMETHODIMP GetSite(REFIID riid, void** ppv) override
    {
        return m_site ? m_site->QueryInterface(riid, ppv) : E_FAIL;
    }

    // IVisualTreeServiceCallback
    STDMETHODIMP OnVisualTreeChange(ParentChildRelation rel, VisualElement el, VisualMutationType type) override
    {
        if ((int)type != 0) return S_OK;              // 0 == Add
        if (!el.Handle || !el.Name || !el.Type) return S_OK;

        // The taskbar background control: clearing it takes the fill and the stroke with it.
        if (wcscmp(el.Name, L"BackgroundControl") == 0 && wcsstr(el.Type, L"TaskbarBackground") != nullptr)
        {
            Zero(el.Handle, el.Name, el.Type);
            return S_OK;
        }

        // Fallback / older builds: the background rectangles themselves.
        if (wcsstr(el.Type, L"Rectangle") != nullptr &&
            (wcscmp(el.Name, L"BackgroundFill") == 0 || wcscmp(el.Name, L"BackgroundStroke") == 0))
        {
            if (ParentIsFlyout(rel.Parent)) return S_OK;
            Zero(el.Handle, el.Name, el.Type);
        }
        return S_OK;
    }

    // IVisualTreeServiceCallback2
    STDMETHODIMP OnElementStateChanged(InstanceHandle, VisualElementState, LPCWSTR) override { return S_OK; }
};

class Factory final : public IClassFactory
{
public:
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override
    {
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IClassFactory)) { *ppv = this; return S_OK; }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return 2; }   // static object
    STDMETHODIMP_(ULONG) Release() override { return 1; }
    STDMETHODIMP CreateInstance(IUnknown* outer, REFIID riid, void** ppv) override
    {
        if (outer) return CLASS_E_NOAGGREGATION;
        Tap* t = new (std::nothrow) Tap();
        if (!t) return E_OUTOFMEMORY;
        HRESULT hr = t->QueryInterface(riid, ppv);
        t->Release();
        return hr;
    }
    STDMETHODIMP LockServer(BOOL) override { return S_OK; }
};

// ---------------------------------------------------------------------------------------------
// Attaching. Runs on explorer's UI thread (that is where the hook fires), which is also the
// thread that owns the taskbar's XAML objects, so everything below stays on the right thread.
// ---------------------------------------------------------------------------------------------

static volatile LONG g_attached = 0;
static volatile LONG g_attempts = 0;

static void TryStart()
{
    if (InterlockedCompareExchange(&g_attached, 0, 0) != 0) { SignalReady(); return; }

    wchar_t self[MAX_PATH];
    if (!GetModuleFileNameW(g_hinst, self, MAX_PATH))
    {
        TapLog("[tap] GetModuleFileName failed (%lu)", GetLastError());
        return;
    }

    HMODULE wux = LoadLibraryExW(L"Windows.UI.Xaml.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!wux)
    {
        TapLog("[tap] cannot load Windows.UI.Xaml.dll (%lu)", GetLastError());
        return;
    }
    auto ixde = reinterpret_cast<decltype(&InitializeXamlDiagnosticsEx)>(
        GetProcAddress(wux, "InitializeXamlDiagnosticsEx"));
    if (!ixde)
    {
        TapLog("[tap] InitializeXamlDiagnosticsEx missing");
        return;
    }

    // ERROR_NOT_FOUND means the connection name is taken; try the next one.
    // wszDllXamlDiagnostics must be an empty string, not nullptr.
    HRESULT hr = E_FAIL;
    for (int i = 1; i <= 500; i++)
    {
        wchar_t name[64];
        _snwprintf_s(name, _countof(name), _TRUNCATE, L"VisualDiagConnection%d", i);
        hr = ixde(name, GetCurrentProcessId(), L"", self, CLSID_TaskbarTap, nullptr);
        if (hr != HRESULT_FROM_WIN32(ERROR_NOT_FOUND)) break;
    }
    TapLog("[tap] InitializeXamlDiagnosticsEx hr=0x%08X", (unsigned)hr);

    if (SUCCEEDED(hr))
    {
        InterlockedExchange(&g_attached, 1);
        SignalReady();
    }
}

// Loaded into explorer by ClearTaskbar.exe via SetWindowsHookEx(WH_CALLWNDPROC).
extern "C" __declspec(dllexport) LRESULT CALLBACK TapHookProc(int nCode, WPARAM wParam, LPARAM lParam)
{
    if (nCode >= 0 && InterlockedIncrement(&g_attempts) <= 20)
        TryStart();
    return CallNextHookEx(nullptr, nCode, wParam, lParam);
}

#pragma comment(linker, "/EXPORT:DllGetClassObject,PRIVATE")
#pragma comment(linker, "/EXPORT:DllCanUnloadNow,PRIVATE")

extern "C" HRESULT __stdcall DllGetClassObject(REFCLSID clsid, REFIID riid, void** ppv)
{
    static Factory f;
    if (clsid != CLSID_TaskbarTap) return CLASS_E_CLASSNOTAVAILABLE;
    return f.QueryInterface(riid, ppv);
}

extern "C" HRESULT __stdcall DllCanUnloadNow() { return S_FALSE; }  // stay loaded in explorer

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        g_hinst = h;
        DisableThreadLibraryCalls(h);
    }
    return TRUE;
}
