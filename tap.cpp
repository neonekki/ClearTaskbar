// taptb.dll - XAML diagnostics TAP. It is loaded INTO explorer.exe (by ClearTaskbar.exe,
// through a WH_CALLWNDPROC hook) and it is the piece that actually styles the taskbar:
//
//   Taskbar.TaskbarFrame > Grid#RootGrid > Taskbar.TaskbarBackground#BackgroundControl > Grid
//       > Rectangle#BackgroundFill     <- the taskbar background
//       > Rectangle#BackgroundStroke   <- the 1px separator line on top
//
// The fill is either cleared or painted with a colour + opacity, the stroke is cleared unless
// the user wants to keep the separator line, and the hover-preview flyout gets one of four
// backgrounds instead of being cleared.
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
#include <windows.ui.xaml.controls.h>
#include <windows.ui.xaml.media.h>
#include <windows.ui.xaml.shapes.h>
#include <xamlom.h>
#include <roapi.h>
#include <wrl/client.h>
#include <wrl/wrappers/corewrappers.h>

using Microsoft::WRL::ComPtr;
using Microsoft::WRL::Wrappers::HStringReference;

// Settings shared with ClearTaskbar.exe through HKCU\Software\ClearTaskbar.
static const wchar_t* kCfgKey = L"Software\\ClearTaskbar";

// Preview background styles.
static const DWORD kPreviewClear = 0;
static const DWORD kPreviewBlack = 1;
static const DWORD kPreviewAccent = 2;
static const DWORD kPreviewCustom = 3;

static bool ReadDword(const wchar_t* key, const wchar_t* name, DWORD* out)
{
    DWORD size = sizeof(*out), type = 0;
    return RegGetValueW(HKEY_CURRENT_USER, key, name, RRF_RT_REG_DWORD, &type, out, &size) == ERROR_SUCCESS;
}

// Windows keeps the accent colour as 0xAABBGGRR.
static DWORD ReadAccentColor()
{
    DWORD v = 0;
    if (ReadDword(L"Software\\Microsoft\\Windows\\DWM", L"AccentColor", &v))
        return ((v & 0xFF) << 16) | (v & 0xFF00) | ((v >> 16) & 0xFF);

    v = 0;
    if (ReadDword(L"Software\\Microsoft\\Windows\\DWM", L"ColorizationColor", &v))
        return v & 0xFFFFFF;                                  // 0xAARRGGBB

    return 0x000000;
}

struct Settings
{
    DWORD taskbarColor = 0x000000;
    DWORD taskbarOpacity = 0;          // percent; 0 means fully clear
    bool  removeSeparator = true;
    DWORD previewMode = kPreviewBlack;
    DWORD previewColor = 0;
};

static Settings ReadSettings()
{
    Settings s;
    ReadDword(kCfgKey, L"TaskbarColor", &s.taskbarColor);
    if (!ReadDword(kCfgKey, L"TaskbarOpacity", &s.taskbarOpacity)) s.taskbarOpacity = 0;
    if (s.taskbarOpacity > 100) s.taskbarOpacity = 100;

    DWORD sep = 1;
    if (ReadDword(kCfgKey, L"RemoveSeparator", &sep)) s.removeSeparator = sep != 0;

    if (!ReadDword(kCfgKey, L"PreviewMode", &s.previewMode)) s.previewMode = kPreviewBlack;
    ReadDword(kCfgKey, L"PreviewColor", &s.previewColor);
    return s;
}

static DWORD PreviewColorOf(const Settings& s)
{
    switch (s.previewMode)
    {
    case kPreviewClear:  return 0;
    case kPreviewAccent: return ReadAccentColor();
    case kPreviewCustom: return s.previewColor & 0xFFFFFF;
    default:             return 0x000000;
    }
}

// The brush has to be created inside explorer's XAML runtime, on its UI thread (we are on it).
static ComPtr<ABI::Windows::UI::Xaml::Media::ISolidColorBrush> MakeSolidBrush(DWORD rgb, BYTE alpha)
{
    ComPtr<ABI::Windows::UI::Xaml::Media::ISolidColorBrush> brush;
    ComPtr<IActivationFactory> factory;
    HStringReference cls(RuntimeClass_Windows_UI_Xaml_Media_SolidColorBrush);
    if (FAILED(RoGetActivationFactory(cls.Get(), IID_PPV_ARGS(factory.GetAddressOf())))) return brush;
    ComPtr<IInspectable> instance;
    if (FAILED(factory->ActivateInstance(instance.GetAddressOf()))) return brush;
    if (FAILED(instance.As(&brush))) return brush;

    ABI::Windows::UI::Color c;
    c.A = alpha;
    c.R = (BYTE)((rgb >> 16) & 0xFF);
    c.G = (BYTE)((rgb >> 8) & 0xFF);
    c.B = (BYTE)(rgb & 0xFF);
    if (FAILED(brush->put_Color(c))) brush.Reset();
    return brush;
}

// ---------------------------------------------------------------------------------------------
// Parent links. FrameworkElement::Parent is null for elements created inside templates (the
// flyout fill is one), so the ancestry comes from the ParentChildRelation the diagnostics API
// hands us with every Add instead. This code runs inside explorer for every element of the
// taskbar's tree, so the table is fixed-size open addressing with a bounded probe: O(1), no
// allocations, no locks.
// ---------------------------------------------------------------------------------------------
static const int kLinkSlots = 4096;          // power of two, ~64 KB of pointers
static const int kLinkProbe = 16;            // bounded probe, keeps a miss cheap
static InstanceHandle g_linkKey[kLinkSlots];
static InstanceHandle g_linkValue[kLinkSlots];

static inline unsigned LinkHash(InstanceHandle h)
{
    unsigned long long x = (unsigned long long)h;
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    return (unsigned)x & (kLinkSlots - 1);
}

static void RememberLink(InstanceHandle child, InstanceHandle parent)
{
    if (!child) return;

    const unsigned start = LinkHash(child);
    unsigned i = start;
    for (int probes = 0; probes < kLinkProbe; probes++, i = (i + 1) & (kLinkSlots - 1))
    {
        if (g_linkKey[i] == child) { g_linkValue[i] = parent; return; }
        if (!g_linkKey[i]) { g_linkKey[i] = child; g_linkValue[i] = parent; return; }
    }
    g_linkKey[start] = child;                        // table crowded: drop one old entry
    g_linkValue[start] = parent;
}

static InstanceHandle ParentOf(InstanceHandle child)
{
    if (!child) return 0;

    unsigned i = LinkHash(child);
    for (int probes = 0; probes < kLinkProbe; probes++, i = (i + 1) & (kLinkSlots - 1))
    {
        if (g_linkKey[i] == child) return g_linkValue[i];
        if (!g_linkKey[i]) return 0;
    }
    return 0;
}

// Elements we have styled, so a second run of the exe can restyle them without a restart.
static const int kSlots = 16;
struct HandleList
{
    InstanceHandle h[kSlots];
    int n = 0;
};
static HandleList g_taskbarControls;
static HandleList g_taskbarFills;
static HandleList g_taskbarStrokes;
static HandleList g_previewFills;

static void Remember(IXamlDiagnostics* diag, HandleList& list, InstanceHandle h)
{
    for (int i = 0; i < list.n; i++)
        if (list.h[i] == h) return;

    if (list.n < kSlots) { list.h[list.n++] = h; return; }

    ComPtr<IInspectable> probe;
    for (int i = 0; i < list.n; i++)
        if (FAILED(diag->GetIInspectableFromHandle(list.h[i], probe.GetAddressOf())))
        {
            list.h[i] = h;              // a closed flyout's slot: reuse it
            return;
        }
}

class Tap;

static Tap* g_instance = nullptr;   // live TAP, so a second run can restyle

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

class Tap;

class Tap final : public IObjectWithSite, public IVisualTreeServiceCallback2
{
    LONG m_ref = 1;
    ComPtr<IUnknown> m_site;
    ComPtr<IXamlDiagnostics> m_diag;
    ComPtr<IVisualTreeService> m_tree;
    int m_controls = 0;
    int m_fills = 0;
    int m_strokes = 0;
    int m_preview = 0;

    bool NameIs(InstanceHandle h, const wchar_t* name, bool exact)
    {
        ComPtr<IInspectable> obj;
        if (FAILED(m_diag->GetIInspectableFromHandle(h, obj.GetAddressOf()))) return false;
        ComPtr<ABI::Windows::UI::Xaml::IFrameworkElement> fe;
        if (FAILED(obj.As(&fe))) return false;

        HSTRING s = nullptr;
        if (FAILED(fe->get_Name(&s)) || !s) return false;
        UINT32 len = 0;
        const wchar_t* raw = WindowsGetStringRawBuffer(s, &len);
        const bool hit = raw && (exact ? wcscmp(raw, name) == 0 : wcsstr(raw, name) != nullptr);
        WindowsDeleteString(s);
        return hit;
    }

    bool AncestorIs(InstanceHandle h, const wchar_t* name, bool exact)
    {
        InstanceHandle p = ParentOf(h);
        for (int depth = 0; depth < 16 && p; depth++)
        {
            if (NameIs(p, name, exact)) return true;
            p = ParentOf(p);
        }
        return false;
    }

    // The taskbar's fill and stroke live under Taskbar.TaskbarBackground#BackgroundControl. The
    // hover-preview popup reuses the element names (BackgroundFill, BackgroundStroke) but its
    // container is HoverFlyoutBackgroundControl - or, on some builds, something else again. So
    // the exact "BackgroundControl" ancestor is the only reliable test: whatever is not under it
    // belongs to a preview and must be coloured, never hidden.
    bool UnderTaskbarBackground(InstanceHandle h)
    {
        // Both, so a preview popup that reuses the plain "BackgroundControl" name (without the
        // taskbar's RootGrid above it) still lands on the preview side.
        return AncestorIs(h, L"BackgroundControl", true) && AncestorIs(h, L"RootGrid", true);
    }

    bool SetOpacity(InstanceHandle h, double v)
    {
        ComPtr<IInspectable> obj;
        if (FAILED(m_diag->GetIInspectableFromHandle(h, obj.GetAddressOf()))) return false;
        ComPtr<ABI::Windows::UI::Xaml::IUIElement> ui;
        if (FAILED(obj.As(&ui))) return false;
        return SUCCEEDED(ui->put_Opacity(v));
    }

    bool PaintSolid(InstanceHandle h, DWORD rgb, BYTE alpha)
    {
        ComPtr<IInspectable> obj;
        if (FAILED(m_diag->GetIInspectableFromHandle(h, obj.GetAddressOf()))) return false;
        ComPtr<ABI::Windows::UI::Xaml::Shapes::IShape> shape;
        if (FAILED(obj.As(&shape))) return false;

        ComPtr<ABI::Windows::UI::Xaml::Media::ISolidColorBrush> brush = MakeSolidBrush(rgb, alpha);
        if (!brush) { TapLog("[tap] could not create a solid brush"); return false; }

        ComPtr<ABI::Windows::UI::Xaml::Media::IBrush> asBrush;
        brush.As(&asBrush);
        if (FAILED(shape->put_Fill(asBrush.Get()))) { TapLog("[tap] put_Fill failed"); return false; }

        ComPtr<ABI::Windows::UI::Xaml::IUIElement> ui;
        if (SUCCEEDED(obj.As(&ui))) ui->put_Opacity(1.0);
        return true;
    }

    void StyleTaskbarControl(InstanceHandle h, const Settings& s)
    {
        SetOpacity(h, s.taskbarOpacity == 0 ? 0.0 : 1.0);
        ++m_controls;
    }

    void StyleTaskbarFill(InstanceHandle h, const Settings& s)
    {
        if (s.taskbarOpacity == 0)
            SetOpacity(h, 0.0);
        else
            PaintSolid(h, s.taskbarColor, (BYTE)((s.taskbarOpacity * 255) / 100));
        ++m_fills;
    }

    void StyleTaskbarStroke(InstanceHandle h, const Settings& s)
    {
        SetOpacity(h, s.removeSeparator ? 0.0 : 1.0);
        ++m_strokes;
    }

    // The popup's surface differs between builds: sometimes the fill rectangle is what you see,
    // sometimes the container above it carries its own (acrylic) brush. Colour both, and report
    // whether the fill write survived - if the shell overwrites it, that shows in the log.
    bool PaintPreviewContainers(InstanceHandle h, DWORD rgb, bool clear)
    {
        ComPtr<ABI::Windows::UI::Xaml::Media::ISolidColorBrush> brush;
        ComPtr<ABI::Windows::UI::Xaml::Media::IBrush> asBrush;
        if (!clear)
        {
            brush = MakeSolidBrush(rgb, 0xFF);
            if (!brush) return false;
            brush.As(&asBrush);
        }

        bool painted = false;
        InstanceHandle p = ParentOf(h);
        for (int depth = 0; depth < 4 && p; depth++)
        {
            ComPtr<IInspectable> obj;
            ComPtr<ABI::Windows::UI::Xaml::Controls::IPanel> panel;
            if (SUCCEEDED(m_diag->GetIInspectableFromHandle(p, obj.GetAddressOf())) &&
                SUCCEEDED(obj.As(&panel)) &&
                SUCCEEDED(panel->put_Background(asBrush.Get())))
                painted = true;
            p = ParentOf(p);
        }
        return painted;
    }

    // Compact ancestry of a preview fill, for the one log line per preview.
    void ChainInto(char* out, size_t cch, InstanceHandle h)
    {
        size_t used = 0;
        out[0] = 0;
        InstanceHandle p = ParentOf(h);
        for (int depth = 0; depth < 4 && p; depth++)
        {
            char narrow[96] = "(unnamed)";
            ComPtr<IInspectable> obj;
            ComPtr<ABI::Windows::UI::Xaml::IFrameworkElement> fe;
            if (SUCCEEDED(m_diag->GetIInspectableFromHandle(p, obj.GetAddressOf())) &&
                SUCCEEDED(obj.As(&fe)))
            {
                HSTRING s = nullptr;
                if (SUCCEEDED(fe->get_Name(&s)) && s)
                {
                    UINT32 len = 0;
                    const wchar_t* raw = WindowsGetStringRawBuffer(s, &len);
                    if (raw && len)
                        WideCharToMultiByte(CP_UTF8, 0, raw, -1, narrow, sizeof(narrow), nullptr, nullptr);
                    WindowsDeleteString(s);
                }
            }
            used += (size_t)snprintf(out + used, cch - used, "%s%s", used ? "<-" : "", narrow);
            if (used >= cch - 1) break;
            p = ParentOf(p);
        }
    }

    void StylePreviewFill(InstanceHandle h, const Settings& s)
    {
        const bool clear = s.previewMode == kPreviewClear;
        const DWORD rgb = clear ? 0 : PreviewColorOf(s);

        bool fillOk = false;
        if (clear)
        {
            fillOk = SetOpacity(h, 0.0);
        }
        else
        {
            ComPtr<ABI::Windows::UI::Xaml::Media::ISolidColorBrush> brush = MakeSolidBrush(rgb, 0xFF);
            ComPtr<ABI::Windows::UI::Xaml::Media::IBrush> asBrush;
            ComPtr<IInspectable> obj;
            ComPtr<ABI::Windows::UI::Xaml::Shapes::IShape> shape;
            if (brush) brush.As(&asBrush);
            if (asBrush &&
                SUCCEEDED(m_diag->GetIInspectableFromHandle(h, obj.GetAddressOf())) &&
                SUCCEEDED(obj.As(&shape)) &&
                SUCCEEDED(shape->put_Fill(asBrush.Get())))
            {
                ComPtr<ABI::Windows::UI::Xaml::Media::IBrush> readBack;
                shape->get_Fill(readBack.GetAddressOf());
                fillOk = readBack.Get() == asBrush.Get();
            }
        }

        const bool containerOk = PaintPreviewContainers(h, rgb, clear);

        char chain[200] = {};
        ChainInto(chain, sizeof(chain), h);
        TapLog("[tap] preview %s: fill %s, container %s (%s)",
               clear ? "clear" : "colour",
               fillOk ? "ok" : "no", containerOk ? "ok" : "no", chain);
        ++m_preview;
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
        g_instance = this;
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

        // One summary line: the log is the only trace we get out of explorer, and a line per
        // element made it unreadable.
        const Settings s = ReadSettings();
        TapLog("[tap] attached hr=0x%08X: taskbar %s, separator %s, preview %s, %d element(s)",
               (unsigned)hr,
               s.taskbarOpacity == 0 ? "clear" : "coloured",
               s.removeSeparator ? "removed" : "kept",
               s.previewMode == kPreviewClear  ? "clear"
             : s.previewMode == kPreviewAccent ? "accent"
             : s.previewMode == kPreviewCustom ? "custom" : "oled black",
               m_controls + m_fills + m_strokes + m_preview);
        SignalReady();
        return hr;
    }
    STDMETHODIMP GetSite(REFIID riid, void** ppv) override
    {
        return m_site ? m_site->QueryInterface(riid, ppv) : E_FAIL;
    }

    // Called when the exe runs again while this TAP is still attached, so changed settings take
    // effect without an explorer restart.
    void RefreshStyles()
    {
        const Settings s = ReadSettings();

        for (int i = 0; i < g_taskbarControls.n; i++) StyleTaskbarControl(g_taskbarControls.h[i], s);
        for (int i = 0; i < g_taskbarFills.n; i++) StyleTaskbarFill(g_taskbarFills.h[i], s);
        for (int i = 0; i < g_taskbarStrokes.n; i++) StyleTaskbarStroke(g_taskbarStrokes.h[i], s);
        for (int i = 0; i < g_previewFills.n; i++) StylePreviewFill(g_previewFills.h[i], s);

        TapLog("[tap] settings re-applied: taskbar %s, separator %s, preview %s",
               s.taskbarOpacity == 0 ? "clear" : "coloured",
               s.removeSeparator ? "removed" : "kept",
               s.previewMode == kPreviewClear  ? "clear"
             : s.previewMode == kPreviewAccent ? "accent"
             : s.previewMode == kPreviewCustom ? "custom" : "oled black");
    }

    // IVisualTreeServiceCallback
    STDMETHODIMP OnVisualTreeChange(ParentChildRelation rel, VisualElement el, VisualMutationType type) override
    {
        if ((int)type != 0) return S_OK;              // 0 == Add
        if (!el.Handle || !el.Name || !el.Type) return S_OK;

        // Links are kept for every element (the ancestry of the ones we style runs through
        // unnamed containers), but nothing else happens until a name we style shows up: the
        // ancestor walk and the registry read are only paid for those few elements.
        RememberLink(el.Handle, rel.Parent);

        const bool isControl = wcsstr(el.Type, L"TaskbarBackground") != nullptr &&
                               wcscmp(el.Name, L"BackgroundControl") == 0;
        const bool isRectangle = wcsstr(el.Type, L"Rectangle") != nullptr;
        const bool isFill = isRectangle && wcscmp(el.Name, L"BackgroundFill") == 0;
        const bool isStroke = isRectangle && wcscmp(el.Name, L"BackgroundStroke") == 0;
        if (!isControl && !isFill && !isStroke) return S_OK;

        const Settings s = ReadSettings();
        const bool taskbar = isControl || UnderTaskbarBackground(el.Handle);
        if (!taskbar && AncestorIs(el.Handle, L"BackgroundControl", true))
            TapLog("[tap] fill under BackgroundControl without a RootGrid ancestor: preview");

        // The background control: opaque holder of the fill and the stroke.
        if (isControl)
        {
            Remember(m_diag.Get(), g_taskbarControls, el.Handle);
            StyleTaskbarControl(el.Handle, s);
            return S_OK;
        }

        if (!taskbar)
        {
            if (isFill)
            {
                Remember(m_diag.Get(), g_previewFills, el.Handle);
                StylePreviewFill(el.Handle, s);
            }
            return S_OK;
        }

        if (isFill)
        {
            Remember(m_diag.Get(), g_taskbarFills, el.Handle);
            StyleTaskbarFill(el.Handle, s);
        }
        else
        {
            Remember(m_diag.Get(), g_taskbarStrokes, el.Handle);
            StyleTaskbarStroke(el.Handle, s);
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
    if (InterlockedCompareExchange(&g_attached, 0, 0) != 0)
    {
        // Already attached in this explorer session (the exe was run again).
        if (g_instance) g_instance->RefreshStyles();
        SignalReady();
        return;
    }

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
