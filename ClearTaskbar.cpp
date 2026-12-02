// ClearTaskbar.exe - applies the chosen taskbar look once, then exits. Run it again after an
// explorer restart.
//
// Windows 11 draws the taskbar in XAML, so two things are needed:
//
//  1) Window level: SetWindowCompositionAttribute -> transparent accent, so the taskbar window
//     itself is per-pixel transparent (without it the cleared XAML area can paint opaque), plus
//     DWMWA_BORDER_COLOR = none for the 1px frame border when the separator line is removed.
//  2) XAML level: taptb.dll (next to this exe) is loaded into explorer with a WH_CALLWNDPROC
//     hook; from inside explorer it attaches to XAML diagnostics and styles the taskbar and the
//     hover-preview background. See tap.cpp.
//
// Nothing stays resident except the TAP inside explorer, which only reacts to visual-tree
// events - no timers, no polling, no extra process.
//
// The menu lives in ClearTaskbarSetup.exe (WinUI 3) when it is installed; this exe asks it once
// on the first run and otherwise only applies settings. The small built-in dialog stays as a
// fallback, so the tool still works as just these two files.
//
// Startup: the login entry is HKCU\...\CurrentVersion\Run -> "ClearTaskbar.exe" --startup.
// So the exe runs once per login, applies the look and exits; --startup also tells it never to
// open the menu on its own.
//
//   ClearTaskbar.exe                        apply now; open the menu the first time
//   ClearTaskbar.exe --setup                show the menu
//   ClearTaskbar.exe --preview <style>      clear | default
//   ClearTaskbar.exe --taskbar <colour>     clear | RRGGBB
//   ClearTaskbar.exe --opacity <0-100>      taskbar background opacity
//   ClearTaskbar.exe --separator <on|off>   keep (on) or remove (off) the top separator line
//   ClearTaskbar.exe --install              apply and confirm (used by "Enable startup.bat")
//   ClearTaskbar.exe --uninstall            remove the login entry
//   ClearTaskbar.exe --startup              what the login entry runs: apply, never ask
//
// Writes a short log to %TEMP%\ClearTaskbar.log so a failure can be diagnosed.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <uxtheme.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#include "resource.h"

// Themed common controls in the built-in dialog.
#pragma comment(linker, "/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' " \
                        "version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' " \
                        "language='*'\"")

#ifndef DWMWA_BORDER_COLOR
#define DWMWA_BORDER_COLOR 34
#endif
#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
static const DWORD kColorNone = 0xFFFFFFFE;   // DWMWA_COLOR_NONE
static const wchar_t* kReadyEventName = L"Local\\ClearTaskbarTapReady";

// Hover-preview backgrounds (shared with tap.cpp through the registry).
enum
{
    kPreviewClear = 0,     // see-through
    kPreviewGray = 1       // Windows' own grey, left untouched
};

struct ACCENT_POLICY { int State; int Flags; unsigned Color; int Anim; };
struct WCAD          { int Attr; void* Data; ULONG Size; };
typedef BOOL (WINAPI* PFN_SWCA)(HWND, WCAD*);

static void Log(const char* fmt, ...)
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

// --- settings (HKCU\Software\ClearTaskbar) ------------------------------------------------------
static const wchar_t* kCfgKey = L"Software\\ClearTaskbar";

struct Config
{
    DWORD taskbarColor = 0x000000;
    DWORD taskbarOpacity = 0;          // percent; 0 = fully clear
    bool  removeSeparator = true;
    DWORD previewMode = kPreviewGray;
    bool  exists = false;              // false until the menu (or a flag) has been used
};

static bool ReadDword(const wchar_t* key, const wchar_t* name, DWORD* out)
{
    DWORD size = sizeof(*out), type = 0;
    return RegGetValueW(HKEY_CURRENT_USER, key, name, RRF_RT_REG_DWORD, &type, out, &size) == ERROR_SUCCESS;
}

static Config ReadConfig()
{
    Config c;
    c.exists = ReadDword(kCfgKey, L"PreviewMode", &c.previewMode);

    DWORD v = 0;
    if (ReadDword(kCfgKey, L"TaskbarColor", &v)) c.taskbarColor = v & 0xFFFFFF;
    if (ReadDword(kCfgKey, L"TaskbarOpacity", &v)) c.taskbarOpacity = v > 100 ? 100 : v;
    if (ReadDword(kCfgKey, L"RemoveSeparator", &v)) c.removeSeparator = v != 0;

    if (c.previewMode != kPreviewClear) c.previewMode = kPreviewGray;   // old values map to grey
    return c;
}

static bool WriteConfig(const Config& c)
{
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kCfgKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr,
                        &key, nullptr) != ERROR_SUCCESS)
        return false;

    const DWORD sep = c.removeSeparator ? 1u : 0u;
    const DWORD mode = c.previewMode == kPreviewClear ? kPreviewClear : kPreviewGray;
    bool ok = true;
    ok = RegSetValueExW(key, L"TaskbarColor", 0, REG_DWORD, (const BYTE*)&c.taskbarColor, sizeof(DWORD)) == ERROR_SUCCESS && ok;
    ok = RegSetValueExW(key, L"TaskbarOpacity", 0, REG_DWORD, (const BYTE*)&c.taskbarOpacity, sizeof(DWORD)) == ERROR_SUCCESS && ok;
    ok = RegSetValueExW(key, L"RemoveSeparator", 0, REG_DWORD, (const BYTE*)&sep, sizeof(DWORD)) == ERROR_SUCCESS && ok;
    ok = RegSetValueExW(key, L"PreviewMode", 0, REG_DWORD, (const BYTE*)&mode, sizeof(DWORD)) == ERROR_SUCCESS && ok;
    RegCloseKey(key);
    return ok;
}

static void DescribeTaskbar(const Config& c, wchar_t* out, size_t cch)
{
    if (c.taskbarOpacity == 0)
        wcscpy_s(out, cch, L"fully clear");
    else
        _snwprintf_s(out, cch, _TRUNCATE, L"#%06X at %lu%%",
                     (unsigned)(c.taskbarColor & 0xFFFFFFu), (unsigned)c.taskbarOpacity);
}

static const wchar_t* DescribePreview(const Config& c)
{
    return c.previewMode == kPreviewClear ? L"clear (see-through)" : L"Windows default";
}

// --- command line -------------------------------------------------------------------------------
// A flag only counts as a whole word, so "--install" does not match inside another argument.
static bool HasArg(LPCWSTR cmd, const wchar_t* flag)
{
    if (!cmd) return false;
    const size_t n = wcslen(flag);
    for (const wchar_t* p = cmd; (p = wcsstr(p, flag)) != nullptr; p += n)
    {
        const wchar_t before = (p == cmd) ? L' ' : p[-1];
        const wchar_t after = p[n];
        if ((before == L' ' || before == L'\t' || before == L'"') &&
            (after == 0 || after == L' ' || after == L'\t' || after == L'='))
            return true;
    }
    return false;
}

// Reads the word after a flag, honouring quotes. Returns false when the flag is not there.
static bool ValueAfter(LPCWSTR cmd, const wchar_t* flag, wchar_t* out, size_t cch)
{
    if (!cmd) return false;
    const wchar_t* p = wcsstr(cmd, flag);
    if (!p) return false;
    p += wcslen(flag);
    while (*p == L' ' || *p == L'\t' || *p == L'=') p++;

    size_t n = 0;
    if (*p == L'"')
    {
        for (++p; *p && *p != L'"' && n + 1 < cch; p++) out[n++] = *p;
    }
    else
    {
        while (*p && *p != L' ' && *p != L'\t' && n + 1 < cch) out[n++] = *p++;
    }
    out[n] = 0;
    return n > 0;
}

static bool ParseHex(const wchar_t* token, DWORD* rgb)
{
    const wchar_t* p = token[0] == L'#' ? token + 1 : token;
    if (wcslen(p) != 6) return false;
    wchar_t* end = nullptr;
    const unsigned long v = wcstoul(p, &end, 16);
    if (!end || *end) return false;
    *rgb = (DWORD)(v & 0xFFFFFFul);
    return true;
}

// 0 = not given, 1 = parsed, -1 = bad value. Accepts --preview and --preview-color.
static int ParsePreviewArg(LPCWSTR cmd, DWORD* mode)
{
    const wchar_t* p = cmd;
    while (p && *p)
    {
        p = wcsstr(p, L"--preview");
        if (!p) return 0;

        const wchar_t* name = p + 9;                       // past "--preview"
        if (wcsncmp(name, L"-color", 6) == 0) name += 6;
        if (*name != L' ' && *name != L'\t' && *name != L'=') { p += 9; continue; }

        while (*name == L' ' || *name == L'\t' || *name == L'=') name++;
        wchar_t token[32] = {};
        int n = 0;
        if (*name == L'"')
        {
            for (++name; *name && *name != L'"' && n < 31; name++) token[n++] = *name;
        }
        else
        {
            while (*name && *name != L' ' && *name != L'\t' && n < 31) token[n++] = *name++;
        }
        if (!n) return -1;

        if (_wcsicmp(token, L"clear") == 0 || _wcsicmp(token, L"none") == 0)
        {
            *mode = kPreviewClear;
            return 1;
        }
        if (_wcsicmp(token, L"default") == 0 || _wcsicmp(token, L"gray") == 0 ||
            _wcsicmp(token, L"grey") == 0 || _wcsicmp(token, L"windows") == 0)
        {
            *mode = kPreviewGray;
            return 1;
        }
        return -1;
    }
    return 0;
}

// --- built-in menu (fallback when ClearTaskbarSetup.exe is not installed) ------------------------
static Config g_cfg;
static bool g_startup = true;

static HBRUSH g_darkBrush = nullptr;
static const COLORREF kDarkBg = RGB(32, 32, 32);
static const COLORREF kDarkText = RGB(255, 255, 255);

typedef BOOL (WINAPI* PFN_ALLOW_DARK)(HWND, BOOL);
static PFN_ALLOW_DARK g_allowDark = nullptr;   // uxtheme ordinal 133, null when unavailable

// The dark brushes are only used when the controls themselves really went dark; otherwise the
// dialog stays on the normal light theme instead of ending up white-on-white.
static void InitDarkMode()
{
    HMODULE ux = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!ux) return;

    // Undocumented but long-stable: 135 = SetPreferredAppMode, 133 = AllowDarkModeForWindow.
    auto setPreferredAppMode = (int(WINAPI*)(int))GetProcAddress(ux, MAKEINTRESOURCEA(135));
    g_allowDark = (PFN_ALLOW_DARK)GetProcAddress(ux, MAKEINTRESOURCEA(133));
    if (!setPreferredAppMode || !g_allowDark) { g_allowDark = nullptr; return; }

    setPreferredAppMode(2);                      // ForceDark
    g_darkBrush = CreateSolidBrush(kDarkBg);
}

static BOOL CALLBACK DarkenChild(HWND child, LPARAM)
{
    if (g_allowDark) g_allowDark(child, TRUE);   // per control, or the theme stays light
    SetWindowTheme(child, L"DarkMode_Explorer", nullptr);
    return TRUE;
}

static void DarkenDialog(HWND dlg)
{
    if (!g_darkBrush) return;

    const BOOL on = TRUE;
    DwmSetWindowAttribute(dlg, DWMWA_USE_IMMERSIVE_DARK_MODE, &on, sizeof(on));
    if (g_allowDark) g_allowDark(dlg, TRUE);
    SetWindowTheme(dlg, L"DarkMode_Explorer", nullptr);
    EnumChildWindows(dlg, DarkenChild, 0);
}

static void SetColourEdit(HWND dlg, int id, DWORD rgb)
{
    wchar_t hex[16];
    _snwprintf_s(hex, _countof(hex), _TRUNCATE, L"%06X", (unsigned)(rgb & 0xFFFFFFu));
    SetDlgItemTextW(dlg, id, hex);
}

static bool ReadColourEdit(HWND dlg, int id, DWORD* rgb)
{
    wchar_t hex[16] = {};
    GetDlgItemTextW(dlg, id, hex, _countof(hex));
    return ParseHex(hex, rgb);
}

static INT_PTR CALLBACK SetupProc(HWND dlg, UINT msg, WPARAM wp, LPARAM)
{
    switch (msg)
    {
    case WM_INITDIALOG:
    {
        DarkenDialog(dlg);

        const bool solid = g_cfg.taskbarOpacity > 0;
        CheckRadioButton(dlg, IDC_TASKBAR_CLEAR, IDC_TASKBAR_COLOR,
                         solid ? IDC_TASKBAR_COLOR : IDC_TASKBAR_CLEAR);
        SetColourEdit(dlg, IDC_TASKBAR_COLOR_EDIT, g_cfg.taskbarColor);
        {
            wchar_t buf[8];
            _snwprintf_s(buf, _countof(buf), _TRUNCATE, L"%lu", (unsigned)g_cfg.taskbarOpacity);
            SetDlgItemTextW(dlg, IDC_OPACITY_EDIT, buf);
        }
        CheckDlgButton(dlg, IDC_SEPARATOR, g_cfg.removeSeparator ? BST_CHECKED : BST_UNCHECKED);
        CheckRadioButton(dlg, IDC_PREVIEW_CLEAR, IDC_PREVIEW_GRAY,
                         g_cfg.previewMode == kPreviewClear ? IDC_PREVIEW_CLEAR : IDC_PREVIEW_GRAY);
        CheckDlgButton(dlg, IDC_STARTUP, g_startup ? BST_CHECKED : BST_UNCHECKED);
        return TRUE;
    }

    case WM_CTLCOLORDLG:
        return g_darkBrush ? (INT_PTR)g_darkBrush : FALSE;

    case WM_CTLCOLOREDIT:
        if (g_darkBrush)
        {
            SetTextColor((HDC)wp, kDarkText);
            SetBkColor((HDC)wp, kDarkBg);
            SetBkMode((HDC)wp, OPAQUE);
            return (INT_PTR)g_darkBrush;
        }
        return FALSE;

    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
        if (g_darkBrush)
        {
            SetTextColor((HDC)wp, kDarkText);          // white labels on the dark background
            SetBkColor((HDC)wp, kDarkBg);
            SetBkMode((HDC)wp, TRANSPARENT);
            return (INT_PTR)g_darkBrush;
        }
        return FALSE;

    case WM_COMMAND:
        switch (LOWORD(wp))
        {
        case IDC_TASKBAR_COLOR_PICK:
        {
            if (HIWORD(wp) != BN_CLICKED) return TRUE;
            DWORD rgb = g_cfg.taskbarColor;
            ReadColourEdit(dlg, IDC_TASKBAR_COLOR_EDIT, &rgb);

            COLORREF custom[16] = {};
            CHOOSECOLORW cc = {};
            cc.lStructSize = sizeof(cc);
            cc.hwndOwner = dlg;
            cc.rgbResult = RGB((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF);
            cc.lpCustColors = custom;
            cc.Flags = CC_FULLOPEN | CC_RGBINIT;
            if (ChooseColorW(&cc))
            {
                g_cfg.taskbarColor = ((DWORD)GetRValue(cc.rgbResult) << 16) |
                                     ((DWORD)GetGValue(cc.rgbResult) << 8) |
                                     (DWORD)GetBValue(cc.rgbResult);
                SetColourEdit(dlg, IDC_TASKBAR_COLOR_EDIT, g_cfg.taskbarColor);
                CheckRadioButton(dlg, IDC_TASKBAR_CLEAR, IDC_TASKBAR_COLOR, IDC_TASKBAR_COLOR);
            }
            return TRUE;
        }

        case IDOK:
        {
            const bool solid = IsDlgButtonChecked(dlg, IDC_TASKBAR_COLOR) == BST_CHECKED;
            DWORD taskbarColor = g_cfg.taskbarColor;
            DWORD opacity = 0;

            if (solid)
            {
                if (!ReadColourEdit(dlg, IDC_TASKBAR_COLOR_EDIT, &taskbarColor))
                {
                    MessageBoxW(dlg, L"Enter a 6-digit hex colour for the taskbar, for example 101010.",
                                L"ClearTaskbar", MB_OK | MB_ICONWARNING);
                    return TRUE;
                }

                wchar_t buf[16] = {};
                GetDlgItemTextW(dlg, IDC_OPACITY_EDIT, buf, _countof(buf));
                wchar_t* end = nullptr;
                const unsigned long v = wcstoul(buf, &end, 10);
                if (!end || *end || buf[0] == 0 || v > 100)
                {
                    MessageBoxW(dlg, L"Opacity must be a whole number from 0 to 100.",
                                L"ClearTaskbar", MB_OK | MB_ICONWARNING);
                    return TRUE;
                }
                opacity = v;
            }

            g_cfg.taskbarColor = taskbarColor & 0xFFFFFF;
            g_cfg.taskbarOpacity = opacity;
            g_cfg.removeSeparator = IsDlgButtonChecked(dlg, IDC_SEPARATOR) == BST_CHECKED;
            g_cfg.previewMode = IsDlgButtonChecked(dlg, IDC_PREVIEW_CLEAR) == BST_CHECKED
                                    ? kPreviewClear : kPreviewGray;
            g_startup = IsDlgButtonChecked(dlg, IDC_STARTUP) == BST_CHECKED;
            EndDialog(dlg, IDOK);
            return TRUE;
        }

        case IDCANCEL:
            EndDialog(dlg, IDCANCEL);
            return TRUE;
        }
        return FALSE;
    }
    return FALSE;
}

static bool ShowSetup(HINSTANCE inst)
{
    InitDarkMode();
    const bool ok = DialogBoxParamW(inst, MAKEINTRESOURCEW(IDD_SETUP), nullptr, SetupProc, 0) == IDOK;
    if (g_darkBrush) { DeleteObject(g_darkBrush); g_darkBrush = nullptr; }
    return ok;
}

// --- taskbar ------------------------------------------------------------------------------------
// Collect the main taskbar plus every secondary (multi-monitor) taskbar.
static int CollectTaskbars(HWND* out, int max)
{
    int n = 0;
    HWND h = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (h && n < max) out[n++] = h;
    h = nullptr;
    while (n < max && (h = FindWindowExW(nullptr, h, L"Shell_SecondaryTrayWnd", nullptr)) != nullptr)
        out[n++] = h;
    return n;
}

static void ApplyWindowLevel(HWND* bars, int count, bool removeSeparator)
{
    auto swca = (PFN_SWCA)GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetWindowCompositionAttribute");
    if (!swca) Log("SetWindowCompositionAttribute missing");

    for (int i = 0; i < count; i++)
    {
        if (swca)
        {
            ACCENT_POLICY ap = { 2 /*TRANSPARENTGRADIENT*/, 2, 0x00000000, 0 };
            WCAD d = { 19 /*WCA_ACCENT_POLICY*/, &ap, sizeof(ap) };
            if (!swca(bars[i], &d)) Log("SetWindowCompositionAttribute failed on %p", (void*)bars[i]);
        }
        if (!removeSeparator) continue;      // keep the 1px window border as well

        HRESULT hr = DwmSetWindowAttribute(bars[i], DWMWA_BORDER_COLOR, &kColorNone, sizeof(kColorNone));
        if (FAILED(hr)) Log("DwmSetWindowAttribute border failed hr=0x%08X", (unsigned)hr);
    }
}

// --- login entry (HKCU, no admin needed) --------------------------------------------------------
static const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const wchar_t* kRunValue = L"ClearTaskbar";

static bool ReadRunEntry(wchar_t* out, DWORD cch)
{
    DWORD size = cch * sizeof(wchar_t);
    DWORD type = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, kRunKey, kRunValue, RRF_RT_REG_SZ, &type, out, &size) != ERROR_SUCCESS)
        return false;
    return true;
}

static bool HasRunEntry()
{
    wchar_t existing[MAX_PATH + 32] = {};
    return ReadRunEntry(existing, _countof(existing));
}

static bool EnsureRunEntry(void)
{
    wchar_t exe[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (!n || n >= MAX_PATH) return false;

    // --startup: the exe then applies and exits, it never opens the menu at login.
    wchar_t quoted[MAX_PATH + 32];
    if (swprintf_s(quoted, L"\"%s\" --startup", exe) < 0) return false;

    wchar_t existing[MAX_PATH + 32] = {};
    if (ReadRunEntry(existing, _countof(existing)) && wcscmp(existing, quoted) == 0)
        return true;                      // already correct, leave the registry alone

    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr,
                        &key, nullptr) != ERROR_SUCCESS)
        return false;
    const LONG rc = RegSetValueExW(key, kRunValue, 0, REG_SZ, (const BYTE*)quoted,
                                   (DWORD)((wcslen(quoted) + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
    return rc == ERROR_SUCCESS;
}

static bool RemoveRunEntry(void)
{
    const LONG rc = RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, kRunValue);
    return rc == ERROR_SUCCESS || rc == ERROR_FILE_NOT_FOUND;
}

// --- user feedback ------------------------------------------------------------------------------
// Started from a .bat/.cmd we print into that console; started by Windows at login (or by a
// double-click on the exe) there is no console, so we use a message box. Never both.
static bool g_console = false;

static void SetupFeedback(void)
{
    if (!AttachConsole(ATTACH_PARENT_PROCESS)) return;
    FILE* f = nullptr;
    if (freopen_s(&f, "CONOUT$", "w", stdout) != 0 || !f) return;
    freopen_s(&f, "CONOUT$", "w", stderr);
    g_console = true;
}

static void Feedback(const wchar_t* text, bool warning)
{
    if (g_console)
    {
        wprintf(L"%ls\n", text);
        fflush(stdout);
        return;
    }
    MessageBoxW(nullptr, text, L"ClearTaskbar", MB_OK | (warning ? MB_ICONWARNING : MB_ICONINFORMATION));
}

static void ClearTaskbarLog(void)
{
    wchar_t path[MAX_PATH];
    if (!GetTempPathW(MAX_PATH, path)) return;
    if (wcscat_s(path, MAX_PATH, L"ClearTaskbar.log") != 0) return;
    DeleteFileW(path);
}

// The WinUI setup app, when it ships next to this exe.
static bool LaunchSetupApp(void)
{
    wchar_t exe[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (!n || n >= MAX_PATH) return false;

    wchar_t* slash = wcsrchr(exe, L'\\');
    if (!slash) return false;
    slash[1] = 0;
    if (wcscat_s(exe, MAX_PATH, L"ClearTaskbarSetup.exe") != 0) return false;
    if (GetFileAttributesW(exe) == INVALID_FILE_ATTRIBUTES) return false;

    const HINSTANCE r = ShellExecuteW(nullptr, L"open", exe, nullptr, nullptr, SW_SHOWNORMAL);
    return (INT_PTR)r > 32;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, LPWSTR cmdLine, int)
{
    const bool uninstall = HasArg(cmdLine, L"--uninstall");
    const bool setupWanted = HasArg(cmdLine, L"--setup");
    const bool confirm = HasArg(cmdLine, L"--install");
    const bool startupRun = HasArg(cmdLine, L"--startup");

    if (uninstall || confirm || setupWanted) SetupFeedback();

    if (uninstall)
    {
        const bool ok = RemoveRunEntry();
        Log("---- uninstall: %s", ok ? "login entry removed" : "could not remove login entry");
        Feedback(ok ? L"Startup entry removed. ClearTaskbar no longer starts with Windows.\r\n"
                      L"The current taskbar look stays until explorer restarts."
                    : L"Could not remove the startup entry.",
                 !ok);
        return ok ? 0 : 1;
    }

    ClearTaskbarLog();
    Log("---- start (pid %lu)", GetCurrentProcessId());

    // --- settings, command line overrides ------------------------------------------------
    Config cfg = ReadConfig();
    bool dirty = false;
    bool anyCli = false;

    const int cli = ParsePreviewArg(cmdLine, &cfg.previewMode);
    if (cli < 0) Log("ignoring --preview: use clear or default");
    else if (cli > 0) anyCli = dirty = true;

    wchar_t token[32];
    if (ValueAfter(cmdLine, L"--taskbar", token, _countof(token)))
    {
        if (_wcsicmp(token, L"clear") == 0)
        {
            cfg.taskbarOpacity = 0;
            anyCli = dirty = true;
        }
        else if (ParseHex(token, &cfg.taskbarColor))
        {
            if (cfg.taskbarOpacity == 0) cfg.taskbarOpacity = 60;
            anyCli = dirty = true;
        }
        else Log("ignoring --taskbar: use clear or a 6-digit hex colour");
    }

    if (ValueAfter(cmdLine, L"--opacity", token, _countof(token)))
    {
        wchar_t* end = nullptr;
        const unsigned long v = wcstoul(token, &end, 10);
        if (end && !*end && v <= 100) { cfg.taskbarOpacity = (DWORD)v; anyCli = dirty = true; }
        else Log("ignoring --opacity: use 0-100");
    }

    if (ValueAfter(cmdLine, L"--separator", token, _countof(token)))
    {
        // --separator on keeps the line, off removes it (which is also the default).
        if (_wcsicmp(token, L"on") == 0) { cfg.removeSeparator = false; anyCli = dirty = true; }
        else if (_wcsicmp(token, L"off") == 0) { cfg.removeSeparator = true; anyCli = dirty = true; }
        else Log("ignoring --separator: use on or off");
    }

    // --- menu: the WinUI app if installed, else the built-in dialog ----------------------
    const bool firstRun = !cfg.exists && !startupRun && !confirm && !anyCli;
    g_startup = HasRunEntry() || !cfg.exists;      // reflect what is really registered

    if (setupWanted || firstRun)
    {
        if (LaunchSetupApp())
        {
            Log("menu: handed over to ClearTaskbarSetup.exe");
            return 0;
        }

        g_cfg = cfg;
        if (!ShowSetup(inst))
        {
            Log("setup: cancelled");
            return 0;
        }
        cfg = g_cfg;
        dirty = true;
        Log("setup: taskbar %lu%% #%06X, separator %s, preview %lu",
            (unsigned)cfg.taskbarOpacity, (unsigned)cfg.taskbarColor,
            cfg.removeSeparator ? "removed" : "kept", (unsigned)cfg.previewMode);
    }

    if (dirty) Log("settings %s", WriteConfig(cfg) ? "stored" : "NOT stored");

    // Wait for the taskbar (max ~30 s) - at login explorer may not be ready yet.
    HWND tray = nullptr;
    int waited = 0;
    while (!(tray = FindWindowW(L"Shell_TrayWnd", nullptr)) && waited < 60)
    {
        Sleep(500);
        waited++;
    }
    if (!tray) { Log("taskbar never appeared"); return 1; }
    if (waited) Sleep(4000);   // fresh login: let the taskbar XAML finish loading

    HWND bars[16];
    int barCount = CollectTaskbars(bars, 16);
    Log("taskbars: %d", barCount);
    ApplyWindowLevel(bars, barCount, cfg.removeSeparator);

    // --- stage the TAP ---------------------------------------------------------------
    wchar_t dll[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, dll, MAX_PATH);
    if (!n || n >= MAX_PATH) { Log("GetModuleFileName failed"); return 1; }
    wchar_t* slash = wcsrchr(dll, L'\\');
    if (!slash) return 1;
    slash[1] = 0;
    if (wcscat_s(dll, MAX_PATH, L"taptb.dll") != 0) return 1;
    if (GetFileAttributesW(dll) == INVALID_FILE_ATTRIBUTES)
    {
        Log("taptb.dll not found next to exe");
        return 2;
    }

    HMODULE tapMod = LoadLibraryExW(dll, nullptr,
                                    LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!tapMod) { Log("LoadLibrary(taptb.dll) failed (%lu)", GetLastError()); return 2; }
    auto hookProc = (HOOKPROC)GetProcAddress(tapMod, "TapHookProc");
    if (!hookProc) { Log("TapHookProc missing in taptb.dll"); return 2; }

    HANDLE ready = CreateEventW(nullptr, FALSE /*auto-reset*/, FALSE, kReadyEventName);
    if (!ready) { Log("CreateEvent failed (%lu)", GetLastError()); return 2; }
    while (WaitForSingleObject(ready, 0) == WAIT_OBJECT_0) {}   // drain a stale signal

    DWORD pid = 0;
    const DWORD tid = GetWindowThreadProcessId(tray, &pid);
    Log("explorer pid %lu tid %lu", pid, tid);

    HHOOK hook = SetWindowsHookExW(WH_CALLWNDPROC, hookProc, tapMod, tid);
    if (!hook) { Log("SetWindowsHookEx failed (%lu)", GetLastError()); return 2; }

    // A sent message makes explorer run the hook, which loads the DLL and attaches there.
    bool ok = false;
    for (int i = 0; i < 40 && !ok; i++)
    {
        DWORD_PTR res = 0;
        SendMessageTimeoutW(tray, WM_NULL, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 2000, &res);
        if (WaitForSingleObject(ready, 700) == WAIT_OBJECT_0) ok = true;
    }
    Log(ok ? "tap attached" : "tap did NOT attach");

    // InitializeXamlDiagnosticsEx pins the DLL in explorer forever, so the hook is no longer
    // needed once we are attached. Leave it in place on failure so the log stays honest.
    if (ok) UnhookWindowsHookEx(hook);

    // Re-apply the window level once more: attaching can make the shell touch its own accent.
    ApplyWindowLevel(bars, barCount, cfg.removeSeparator);

    CloseHandle(ready);

    // Register for the next login (or remove the entry if the menu turned it off).
    const bool startup = g_startup ? EnsureRunEntry() : RemoveRunEntry();
    Log("login entry: %s", g_startup ? (startup ? "ok" : "could not write it")
                                     : (startup ? "removed" : "could not remove"));

    if (confirm)
    {
        wchar_t taskbar[64], msg[600];
        DescribeTaskbar(cfg, taskbar, _countof(taskbar));

        _snwprintf_s(msg, _countof(msg), _TRUNCATE, L"%ls%ls%ls%ls%ls",
                     ok && startup
                         ? L"Applied, and enabled at startup.\r\n"
                           L"ClearTaskbar runs once at every login, applies the look and exits -\r\n"
                           L"no extra process stays in the background.\r\n\r\n"
                         : L"Applied, but something failed - see \r\n"
                           L"%TEMP%\\ClearTaskbar.log\r\n\r\n",
                     L"Taskbar background: ", taskbar, L"\r\nHover preview: ", DescribePreview(cfg));
        Feedback(msg, !(ok && startup));
    }

    return ok ? 0 : 3;
}
