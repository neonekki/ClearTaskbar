// ClearTaskbar.exe - ONE-SHOT. Makes the Windows 11 taskbar fully transparent and removes
// the top separator line, then exits. Run it again after an explorer restart.
//
// Windows 11 draws the taskbar in XAML, so two things are needed:
//
//  1) Window level: SetWindowCompositionAttribute -> transparent accent, so the taskbar
//     window itself is per-pixel transparent (without it the cleared XAML area can paint
//     opaque), plus DWMWA_BORDER_COLOR = none for the 1px frame border.
//  2) XAML level: taptb.dll (next to this exe) is loaded into explorer with a WH_CALLWNDPROC
//     hook; from inside explorer it attaches to XAML diagnostics and zeroes the taskbar
//     background elements. See tap.cpp.
//
// The thumbnail-preview window (the popup shown when hovering a taskbar button) keeps working,
// with one of four backgrounds picked in the setup menu: clear, OLED black, the Windows accent
// colour, or a custom colour.
//
// Nothing stays resident except the TAP inside explorer, which only reacts to visual-tree
// events - no timers, no polling, no extra process.
//
// Startup: the login entry is HKCU\...\CurrentVersion\Run -> "ClearTaskbar.exe" --startup.
// So the exe runs once per login, applies the look and exits; --startup also tells it never to
// open the setup menu on its own.
//
//   ClearTaskbar.exe                        apply now; ask for the preview style the first time
//   ClearTaskbar.exe --setup                show the preview-style menu
//   ClearTaskbar.exe --preview <style>      clear | black | accent | RRGGBB
//   ClearTaskbar.exe --install              apply and confirm (used by "Enable startup.bat")
//   ClearTaskbar.exe --uninstall            remove the login entry
//   ClearTaskbar.exe --startup              what the login entry runs: apply, never ask
//
// Writes a short log to %TEMP%\ClearTaskbar.log so a failure can be diagnosed.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#include "resource.h"

// Themed (modern-looking) common controls in the setup dialog.
#pragma comment(linker, "/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' " \
                        "version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' " \
                        "language='*'\"")

#ifndef DWMWA_BORDER_COLOR
#define DWMWA_BORDER_COLOR 34
#endif
static const DWORD kColorNone = 0xFFFFFFFE;   // DWMWA_COLOR_NONE
static const wchar_t* kReadyEventName = L"Local\\ClearTaskbarTapReady";

// Preview background styles (shared with tap.cpp through the registry).
enum
{
    kPreviewClear = 0,     // see-through
    kPreviewBlack = 1,     // #000000, OLED
    kPreviewAccent = 2,    // whatever the Windows accent colour currently is
    kPreviewCustom = 3     // PreviewColor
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

static bool ReadConfig(DWORD* mode, DWORD* rgb)
{
    DWORD size = sizeof(*mode);
    DWORD type = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, kCfgKey, L"PreviewMode", RRF_RT_REG_DWORD, &type,
                     mode, &size) != ERROR_SUCCESS)
        return false;

    *rgb = 0;
    size = sizeof(*rgb);
    if (RegGetValueW(HKEY_CURRENT_USER, kCfgKey, L"PreviewColor", RRF_RT_REG_DWORD, &type,
                     rgb, &size) != ERROR_SUCCESS)
        *rgb = 0;
    return true;
}

static bool WriteConfig(DWORD mode, DWORD rgb)
{
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kCfgKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr,
                        &key, nullptr) != ERROR_SUCCESS)
        return false;
    const LONG a = RegSetValueExW(key, L"PreviewMode", 0, REG_DWORD, (const BYTE*)&mode, sizeof(mode));
    const LONG b = RegSetValueExW(key, L"PreviewColor", 0, REG_DWORD, (const BYTE*)&rgb, sizeof(rgb));
    RegCloseKey(key);
    return a == ERROR_SUCCESS && b == ERROR_SUCCESS;
}

static void DescribePreview(DWORD mode, DWORD rgb, wchar_t* out, size_t cch)
{
    switch (mode)
    {
    case kPreviewClear:  wcscpy_s(out, cch, L"clear (see-through)"); break;
    case kPreviewAccent: wcscpy_s(out, cch, L"the Windows accent colour"); break;
    case kPreviewCustom: _snwprintf_s(out, cch, _TRUNCATE, L"solid #%06X", (unsigned)(rgb & 0xFFFFFFu)); break;
    default:             wcscpy_s(out, cch, L"solid #000000 (OLED black)"); break;
    }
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

// 0 = not given, 1 = parsed, -1 = bad value. Accepts --preview and --preview-color.
static int ParsePreviewArg(LPCWSTR cmd, DWORD* mode, DWORD* rgb)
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
        if (_wcsicmp(token, L"black") == 0 || _wcsicmp(token, L"oled") == 0)
        {
            *mode = kPreviewBlack;
            *rgb = 0;
            return 1;
        }
        if (_wcsicmp(token, L"accent") == 0)
        {
            *mode = kPreviewAccent;
            return 1;
        }

        const wchar_t* hex = token[0] == L'#' ? token + 1 : token;
        if (wcslen(hex) != 6) return -1;
        wchar_t* end = nullptr;
        const unsigned long v = wcstoul(hex, &end, 16);
        if (!end || *end) return -1;
        *mode = kPreviewCustom;
        *rgb = (DWORD)(v & 0xFFFFFFul);
        return 1;
    }
    return 0;
}

// --- setup menu ---------------------------------------------------------------------------------
static DWORD g_mode = kPreviewBlack;
static DWORD g_color = 0;
static bool g_startup = true;

static void SyncColourControls(HWND dlg)
{
    const bool custom = IsDlgButtonChecked(dlg, IDC_PREVIEW_CUSTOM) == BST_CHECKED;
    EnableWindow(GetDlgItem(dlg, IDC_COLOR_EDIT), custom);
    EnableWindow(GetDlgItem(dlg, IDC_COLOR_PICK), custom);
}

static void SetColourEdit(HWND dlg, DWORD rgb)
{
    wchar_t hex[16];
    _snwprintf_s(hex, _countof(hex), _TRUNCATE, L"%06X", (unsigned)(rgb & 0xFFFFFFu));
    SetDlgItemTextW(dlg, IDC_COLOR_EDIT, hex);
}

static bool ReadColourEdit(HWND dlg, DWORD* rgb)
{
    wchar_t hex[16] = {};
    GetDlgItemTextW(dlg, IDC_COLOR_EDIT, hex, _countof(hex));
    const wchar_t* p = hex[0] == L'#' ? hex + 1 : hex;
    if (wcslen(p) != 6) return false;
    wchar_t* end = nullptr;
    const unsigned long v = wcstoul(p, &end, 16);
    if (!end || *end) return false;
    *rgb = (DWORD)(v & 0xFFFFFFul);
    return true;
}

static INT_PTR CALLBACK SetupProc(HWND dlg, UINT msg, WPARAM wp, LPARAM)
{
    switch (msg)
    {
    case WM_INITDIALOG:
    {
        const int id = g_mode == kPreviewClear  ? IDC_PREVIEW_CLEAR
                     : g_mode == kPreviewAccent ? IDC_PREVIEW_ACCENT
                     : g_mode == kPreviewCustom ? IDC_PREVIEW_CUSTOM
                                                : IDC_PREVIEW_BLACK;
        CheckRadioButton(dlg, IDC_PREVIEW_CLEAR, IDC_PREVIEW_CUSTOM, id);
        SetColourEdit(dlg, g_color);
        CheckDlgButton(dlg, IDC_STARTUP, g_startup ? BST_CHECKED : BST_UNCHECKED);
        SyncColourControls(dlg);
        return TRUE;
    }

    case WM_COMMAND:
        switch (LOWORD(wp))
        {
        case IDC_PREVIEW_CLEAR:
        case IDC_PREVIEW_BLACK:
        case IDC_PREVIEW_ACCENT:
        case IDC_PREVIEW_CUSTOM:
            if (HIWORD(wp) == BN_CLICKED) SyncColourControls(dlg);
            return TRUE;

        case IDC_COLOR_PICK:
        {
            if (HIWORD(wp) != BN_CLICKED) return TRUE;
            DWORD rgb = g_color;
            ReadColourEdit(dlg, &rgb);

            COLORREF custom[16] = {};
            CHOOSECOLORW cc = {};
            cc.lStructSize = sizeof(cc);
            cc.hwndOwner = dlg;
            cc.rgbResult = RGB((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF);
            cc.lpCustColors = custom;
            cc.Flags = CC_FULLOPEN | CC_RGBINIT;
            if (ChooseColorW(&cc))
            {
                g_color = ((DWORD)GetRValue(cc.rgbResult) << 16) |
                          ((DWORD)GetGValue(cc.rgbResult) << 8) |
                          (DWORD)GetBValue(cc.rgbResult);
                SetColourEdit(dlg, g_color);
                CheckRadioButton(dlg, IDC_PREVIEW_CLEAR, IDC_PREVIEW_CUSTOM, IDC_PREVIEW_CUSTOM);
                SyncColourControls(dlg);
            }
            return TRUE;
        }

        case IDOK:
            g_mode = IsDlgButtonChecked(dlg, IDC_PREVIEW_CLEAR) == BST_CHECKED  ? kPreviewClear
                   : IsDlgButtonChecked(dlg, IDC_PREVIEW_ACCENT) == BST_CHECKED ? kPreviewAccent
                   : IsDlgButtonChecked(dlg, IDC_PREVIEW_CUSTOM) == BST_CHECKED ? kPreviewCustom
                                                                                : kPreviewBlack;
            if (g_mode == kPreviewCustom && !ReadColourEdit(dlg, &g_color))
            {
                MessageBoxW(dlg, L"Enter a 6-digit hex colour, for example 101010.",
                            L"ClearTaskbar", MB_OK | MB_ICONWARNING);
                return TRUE;
            }
            g_startup = IsDlgButtonChecked(dlg, IDC_STARTUP) == BST_CHECKED;
            EndDialog(dlg, IDOK);
            return TRUE;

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
    return DialogBoxParamW(inst, MAKEINTRESOURCEW(IDD_SETUP), nullptr, SetupProc, 0) == IDOK;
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

static void ApplyWindowLevel(HWND* bars, int count)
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
        // Windows draws a 1px border around the taskbar window; it is what is left of the
        // separator line once the XAML stroke is gone.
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

static bool EnsureRunEntry(void)
{
    wchar_t exe[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (!n || n >= MAX_PATH) return false;

    // --startup: the exe then applies and exits, it never opens the setup menu at login.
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

    // --- which preview background? -----------------------------------------------------
    DWORD mode = kPreviewBlack;
    DWORD rgb = 0;
    const bool haveConfig = ReadConfig(&mode, &rgb);

    const int cli = ParsePreviewArg(cmdLine, &mode, &rgb);
    if (cli < 0)
    {
        Log("ignoring --preview: use clear, black, accent or a 6-digit hex colour");
    }
    else if (cli > 0)
    {
        Log("preview from the command line: mode %lu, %s (%s)", (unsigned)mode,
            mode == kPreviewCustom ? "custom" : "preset",
            WriteConfig(mode, rgb) ? "stored" : "NOT stored");
    }

    // Ask once, the first time the exe is run (unless it was started by the login entry).
    bool startupOn = true;
    const bool firstRun = !haveConfig && !startupRun && cli == 0 && !confirm;
    if (setupWanted || firstRun)
    {
        g_mode = mode;
        g_color = rgb;
        g_startup = true;
        if (!ShowSetup(inst))
        {
            Log("setup: cancelled");
            return 0;
        }
        mode = g_mode;
        rgb = g_color;
        startupOn = g_startup;
        Log("setup: mode %lu, #%06X, startup %s, %s", (unsigned)mode, (unsigned)(rgb & 0xFFFFFFu),
            startupOn ? "on" : "off", WriteConfig(mode, rgb) ? "stored" : "NOT stored");
    }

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
    ApplyWindowLevel(bars, barCount);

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
    ApplyWindowLevel(bars, barCount);

    CloseHandle(ready);

    // Register for the next login (or remove the entry if the menu turned it off).
    const bool startup = startupOn ? EnsureRunEntry() : RemoveRunEntry();
    Log("login entry: %s", startupOn ? (startup ? "ok" : "could not write it")
                                     : (startup ? "removed" : "could not remove"));

    if (confirm)
    {
        wchar_t preview[64];
        DescribePreview(mode, rgb, preview, _countof(preview));

        wchar_t msg[600];
        _snwprintf_s(msg, _countof(msg), _TRUNCATE, L"%ls%ls%ls",
                     ok && startup
                         ? L"Applied, and enabled at startup.\r\n"
                           L"ClearTaskbar runs once at every login, applies the look and exits -\r\n"
                           L"no extra process stays in the background.\r\n\r\n"
                         : L"Applied, but something failed - see \r\n"
                           L"%TEMP%\\ClearTaskbar.log\r\n\r\n",
                     L"Preview window background: ", preview);
        Feedback(msg, !(ok && startup));
    }

    return ok ? 0 : 3;
}
