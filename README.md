# ClearTaskbar

A tiny Windows 11 tool that makes the taskbar **completely see-through** and removes the
**1px separator line** along its top edge.

Windows 11 has no setting for either. The taskbar is drawn by XAML and paints its own opaque
background plus a border, so ClearTaskbar clears both layers it is painted on, applies the
result, and exits. There is no tray icon, no service, and no extra process left running.

## What it does

- **Taskbar background:** fully transparent - you see the wallpaper (or the window behind it)
  through the taskbar, including on secondary monitors.
- **Top separator line:** removed, both the XAML stroke and the 1px window border Windows draws.
- **Thumbnail previews:** the pop-up preview background is painted a solid colour - pure
  **`#000000`** by default, changeable - instead of being cleared like the taskbar.
- **Exit behaviour:** applies once and terminates; it is registered to run once per login, so
  it costs nothing while you work.

## How it works

The taskbar is a normal Win32 window (`Shell_TrayWnd`, plus `Shell_SecondaryTrayWnd` per extra
monitor) whose client area is a XAML island. Making it disappear therefore takes two steps.

### 1. Window level (done by `ClearTaskbar.exe`)

For every taskbar window:

- `SetWindowCompositionAttribute` with `ACCENT_ENABLE_TRANSPARENTGRADIENT` and a fully
  transparent colour, so the window itself is per-pixel transparent instead of painting an
  opaque backdrop behind the cleared XAML.
- `DwmSetWindowAttribute(hwnd, DWMWA_BORDER_COLOR, DWMWA_COLOR_NONE)`, which removes the 1px
  DWM border - that border is what is left of the separator line once the XAML stroke is gone.

### 2. XAML level (done by `taptb.dll` inside `explorer.exe`)

The taskbar's visual tree on current builds is:

```
Taskbar.TaskbarFrame
└─ Grid#RootGrid
   └─ Taskbar.TaskbarBackground#BackgroundControl
      └─ Grid
         ├─ Rectangle#BackgroundFill     <- the background
         └─ Rectangle#BackgroundStroke   <- the top separator line
```

`taptb.dll` attaches to **XAML diagnostics** (the same interface Visual Studio's Live Visual
Tree uses), subscribes to visual-tree changes, and sets `Opacity = 0` on `BackgroundControl`
and on both rectangles. Elements are re-sent as `Add` mutations whenever the shell rebuilds the
taskbar, so it re-applies itself instead of relying on a timer.

The taskbar's thumbnail-preview flyout reuses those element names inside
`Taskbar.TaskbarBackground#HoverFlyoutBackgroundControl > Grid > Rectangle#BackgroundFill`, so the
TAP detects a flyout by walking up the ancestor chain. Clearing that fill - which early versions
did, because the flyout's inner `Grid` has no name of its own - left the previews see-through.
Instead the fill gets a solid `SolidColorBrush`, created inside explorer's own XAML runtime,
pure **`#000000`** unless configured otherwise. The brush Windows had there is remembered, so
`--preview-color default` can put it back.

### Why the DLL is loaded from the inside

`InitializeXamlDiagnosticsEx` (exported by `Windows.UI.Xaml.dll`) fails with
`0x80070490` (`ERROR_NOT_FOUND`) when it is called by an external process targeting explorer.
The proven sequence, used here, is:

1. `ClearTaskbar.exe` installs a `WH_CALLWNDPROC` hook into explorer's taskbar thread, which
   makes Windows load `taptb.dll` into `explorer.exe`.
2. A sent message (`WM_NULL`) fires the hook on that thread - the thread that owns the taskbar's
   XAML objects.
3. From inside, the DLL calls
   `InitializeXamlDiagnosticsEx(L"VisualDiagConnection<n>", GetCurrentProcessId(), L"", <dll>, CLSID, nullptr)`,
   retrying connection names while it returns `ERROR_NOT_FOUND`.
4. Explorer creates the TAP object, `SetSite` receives `IXamlDiagnostics`, the visual tree is
   advised, and the elements above are cleared - all on the UI thread, which XAML requires.

Once attached, the DLL is pinned in explorer for the rest of that explorer session; the host
exits immediately after.

### Overhead

After startup the only resident code is `taptb.dll` inside `explorer.exe`: an event-driven
visual-tree callback with no timers, no polling, no IPC, and no separate process or service.
`ClearTaskbar.exe` itself lives for a second or two per login.

## Files

| File | Purpose |
| --- | --- |
| `ClearTaskbar.cpp` | Host: window-level transparency, hook-based loading of the DLL, login entry, logging |
| `tap.cpp` | `taptb.dll`: the XAML diagnostics TAP that hides the taskbar background elements |
| `build.bat` | Builds both binaries with MSVC (finds Visual Studio itself) |
| `Enable startup.bat` / `Disable startup.bat` | Double-click wrappers for the login entry |
| `Preview color.bat` | Asks for the thumbnail-preview background colour and applies it |
| `.gitignore` | Keeps build output out of the repo |

## Usage

Take `ClearTaskbar-1.0.0.zip` from the
[releases page](https://github.com/neonekki/ClearTaskbar/releases) and extract it - `ClearTaskbar.exe`
and `taptb.dll` must stay in the same folder.

- **`Enable startup.bat`** - applies the look now and starts it once at every login.
- **`Disable startup.bat`** - removes the login entry (the current look stays until explorer restarts).
- **`ClearTaskbar.exe`** - apply now, silently, and make sure the login entry exists.
- **`ClearTaskbar.exe --install`** / **`--uninstall`** - same, with a confirmation message.
- **`Preview color.bat`** - asks for the thumbnail-preview background colour and applies it.
- **`ClearTaskbar.exe --preview-color RRGGBB`** - set that colour, e.g. `--preview-color 101010`.
- **`ClearTaskbar.exe --preview-color default`** - leave Windows' own preview background.

The startup entry is a plain per-user value in
`HKCU\Software\Microsoft\Windows\CurrentVersion\Run` (no admin rights, no scheduled task), and it
is rewritten automatically if the folder moves.

The preview colour is stored per user in `HKCU\Software\ClearTaskbar` (`PreviewColor`). It is read
whenever a preview flyout appears, so a new colour shows up on the very next hover - no restart.

A short log is written to `%TEMP%\ClearTaskbar.log` on every run.

## Build

Open any command prompt (no Visual Studio developer prompt needed) and run:

```bat
build.bat
```

It locates Visual Studio's x64 C++ tools and the Windows 10/11 SDK, then produces
`ClearTaskbar.exe` and `taptb.dll`. Both are x64 and use the static CRT, so no runtime is needed.

## Requirements and caveats

- Windows 11 **x64**, 22H2 or newer. Developed and tested on build 26300 (26H2).
- **Explorer restarts reset the look.** Run the exe again, or log out and back in.
- Only **one** XAML diagnostics consumer can attach at a time: other taskbar tools
  (TranslucentTB, Windhawk taskbar mods) will conflict with this one.
- The element names above are internal to Windows and are not a stable public API; a future
  build may need them adjusted.
- The binaries are **unsigned**, so SmartScreen may warn on first run.
