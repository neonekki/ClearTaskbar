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
// Nothing stays resident except the TAP inside explorer, which only reacts to visual-tree
// events - no timers, no polling, no extra process.
//
// Startup: every run also makes sure HKCU\...\CurrentVersion\Run has an entry pointing at this
// exe (self-healing, so moving the folder is fine). That is the whole auto-apply mechanism: the
// exe is started once per login, applies the effect and exits. No service, no tray icon.
//   ClearTaskbar.exe              apply now, and register to run at login (silent)
//   ClearTaskbar.exe --install    same, but confirm with a message box
//   ClearTaskbar.exe --uninstall  remove the login entry
//
// Thumbnail previews: Windows paints their background with the same element names as the
// taskbar, so taptb.dll colours that fill instead of clearing it - pure #000000 by default.
//   ClearTaskbar.exe --preview-color 101010    any 6-digit hex colour
//   ClearTaskbar.exe --preview-color default   leave Windows' own preview background
//
// Writes a short log to %TEMP%\ClearTaskbar.log so a failure can be diagnosed.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dwmapi.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#ifndef DWMWA_BORDER_COLOR
#define DWMWA_BORDER_COLOR 34
#endif
static const DWORD kColorNone = 0xFFFFFFFE;   // DWMWA_COLOR_NONE
static const wchar_t* kReadyEventName = L"Local\\ClearTaskbarTapReady";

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

// --- login entry (HKCU, no admin needed) ------------------------------------------------------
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

    wchar_t quoted[MAX_PATH + 8];
    if (swprintf_s(quoted, L"\"%s\"", exe) < 0) return false;

    wchar_t existing[MAX_PATH + 8] = {};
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

// --- thumbnail preview background ---------------------------------------------------------------
// taptb.dll reads this value when it colours the preview fill (see tap.cpp).
static const wchar_t* kCfgKey = L"Software\\ClearTaskbar";
static const wchar_t* kCfgValue = L"PreviewColor";
static const DWORD kPreviewWindowsDefault = 0xFFFFFFFFu;

static bool WritePreviewColor(DWORD rgb)
{
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kCfgKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr,
                        &key, nullptr) != ERROR_SUCCESS)
        return false;
    const LONG rc = RegSetValueExW(key, kCfgValue, 0, REG_DWORD, (const BYTE*)&rgb, sizeof(rgb));
    RegCloseKey(key);
    return rc == ERROR_SUCCESS;
}

// "--preview-color RRGGBB" or "--preview-color default" (also accepts a leading '#').
static bool ParsePreviewColor(LPCWSTR cmd, DWORD* rgb, bool* found)
{
    *found = false;
    const wchar_t* p = cmd ? wcsstr(cmd, L"--preview-color") : nullptr;
    if (!p) return true;

    p += wcslen(L"--preview-color");
    while (*p == L' ' || *p == L'\t' || *p == L'=') p++;

    wchar_t token[32] = {};
    int n = 0;
    if (*p == L'"')
    {
        for (++p; *p && *p != L'"' && n < 31; p++) token[n++] = *p;
    }
    else
    {
        while (*p && *p != L' ' && *p != L'\t' && n < 31) token[n++] = *p++;
    }
    if (!n) return false;

    if (_wcsicmp(token, L"default") == 0 || _wcsicmp(token, L"auto") == 0)
    {
        *rgb = kPreviewWindowsDefault;
        *found = true;
        return true;
    }

    const wchar_t* hex = token[0] == L'#' ? token + 1 : token;
    if (wcslen(hex) != 6) return false;
    wchar_t* end = nullptr;
    const unsigned long v = wcstoul(hex, &end, 16);
    if (!end || *end) return false;

    *rgb = (DWORD)(v & 0xFFFFFFul);
    *found = true;
    return true;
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

int WINAPI wWinMain(HINSTANCE, HINSTANCE, LPWSTR cmdLine, int)
{
    const bool uninstall = cmdLine && wcsstr(cmdLine, L"--uninstall") != nullptr;
    const bool confirm = cmdLine && wcsstr(cmdLine, L"--install") != nullptr;

    if (uninstall || confirm) SetupFeedback();

    if (uninstall)
    {
        const bool ok = RemoveRunEntry();
        Log("---- uninstall: %s", ok ? "login entry removed" : "could not remove login entry");
        Feedback(ok ? L"Startup entry removed. ClearTaskbar no longer starts with Windows.\n"
                      L"The current taskbar look stays until explorer restarts."
                    : L"Could not remove the startup entry.",
                 !ok);
        return ok ? 0 : 1;
    }

    ClearTaskbarLog();
    Log("---- start (pid %lu)", GetCurrentProcessId());

    DWORD preview = 0;
    bool previewGiven = false;
    if (!ParsePreviewColor(cmdLine, &preview, &previewGiven))
    {
        Log("--preview-color needs 6 hex digits (000000) or \"default\"; keeping the stored value");
    }
    else if (previewGiven)
    {
        const bool stored = WritePreviewColor(preview);
        Log("preview colour %s: #%06X", stored ? "stored" : "NOT stored",
            (unsigned)(preview & 0xFFFFFFu));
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

    // Register for the next login. Done last so a broken taskbar never costs the entry.
    const bool startup = EnsureRunEntry();
    Log("login entry: %s", startup ? "ok" : "could not write it");

    if (confirm)
    {
        wchar_t extra[160] = L"";
        if (previewGiven)
        {
            if (preview == kPreviewWindowsDefault)
                wcscpy_s(extra, L"\nThumbnail previews: Windows' own background.");
            else
                _snwprintf_s(extra, _countof(extra), _TRUNCATE,
                             L"\nThumbnail previews: solid #%06X.", (unsigned)(preview & 0xFFFFFFu));
        }

        wchar_t msg[600];
        _snwprintf_s(msg, _countof(msg), _TRUNCATE, L"%ls%ls",
                     ok && startup
                         ? L"Applied, and enabled at startup.\n"
                           L"ClearTaskbar runs once at every login, applies the look and exits -\n"
                           L"no extra process stays in the background."
                         : L"Applied, but the startup entry could not be written - see \n"
                           L"%TEMP%\\ClearTaskbar.log",
                     extra);
        Feedback(msg, !(ok && startup));
    }

    return ok ? 0 : 3;
}
