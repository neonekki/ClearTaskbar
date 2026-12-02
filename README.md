# ClearTaskbar

A tiny Windows 11 tool that makes the taskbar **completely see-through** and removes the
**1px separator line** along its top edge - and gives the window that pops up when you hover a
taskbar button a background of your choice: clear, OLED black, the Windows accent colour, or a
custom colour.

Windows 11 has no setting for any of this. The taskbar is drawn by XAML and paints its own opaque
background plus a border, so ClearTaskbar clears both layers it is painted on, applies the result,
and exits. There is no tray icon, no service, and no extra process left running.

## What it does

- **Taskbar background:** fully transparent - wallpaper, or the window behind it, shows through,
  including on secondary monitors.
- **Top separator line:** removed, both the XAML stroke and the 1px window border Windows draws.
- **Thumbnail preview window:** one of four backgrounds (see below). The previews themselves keep
  working exactly as before.
- **Exit behaviour:** applies once and terminates; it is registered to run once per login, so it
  costs nothing while you work.

## First run: the menu

Run `ClearTaskbar.exe` (or `Setup.bat`) the first time and a small dialog appears:

```
Taskbar itself: fully clear (always)

Preview window background
  ( ) Clear (see-through)
  ( ) OLED black (#000000)
  ( ) Follow the Windows accent colour
  ( ) Custom colour: [ 000000 ] [ Pick... ]

[x] Start ClearTaskbar with Windows

                            [ Apply ]  [ Cancel ]
```

Pick a style, press **Apply** - the look is applied immediately and, with the checkbox on, the
login entry is written. The menu only appears while nothing has been chosen yet; after that a
plain run of the exe just applies and exits. `--setup` reopens it at any time.

## How it works

The taskbar is a normal Win32 window (`Shell_TrayWnd`, plus `Shell_SecondaryTrayWnd` per extra
monitor) whose client area is a XAML island. Making it disappear therefore takes two steps.

### 1. Window level (`ClearTaskbar.exe`)

For every taskbar window:

- `SetWindowCompositionAttribute` with `ACCENT_ENABLE_TRANSPARENTGRADIENT` and a fully
  transparent colour, so the window itself is per-pixel transparent instead of painting an
  opaque backdrop behind the cleared XAML.
- `DwmSetWindowAttribute(hwnd, DWMWA_BORDER_COLOR, DWMWA_COLOR_NONE)`, which removes the 1px
  DWM border - that border is what is left of the separator line once the XAML stroke is gone.

### 2. XAML level (`taptb.dll`, inside `explorer.exe`)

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
Tree uses), subscribes to visual-tree changes, and sets `Opacity = 0` on `BackgroundControl` and
on both rectangles. Elements are re-sent as `Add` mutations whenever the shell rebuilds the
taskbar, so it re-applies itself instead of relying on a timer.

### 3. The thumbnail preview window

That popup reuses the same element names one level deeper:

```
Taskbar.TaskbarBackground#HoverFlyoutBackgroundControl > Grid > Rectangle#BackgroundFill
```

The TAP spots it by walking up the ancestor chain for a `*Flyout*` name (the inner `Grid` has no
name of its own), then styles that fill from the stored choice:

| Style | What happens to the fill |
| --- | --- |
| Clear | `Opacity = 0` - see-through, like the taskbar |
| OLED black | solid `SolidColorBrush` `#000000` |
| Windows accent | solid brush in the current accent colour, read from `HKCU\Software\Microsoft\Windows\DWM` (`AccentColor`, then `ColorizationColor`) |
| Custom | solid brush in the `#RRGGBB` you entered |

The brush is created inside explorer's own XAML runtime, on its UI thread, so it behaves like a
brush Windows itself set. The choice is read each time a preview appears, which is why a new
colour shows up on the very next hover - and why the accent style follows the accent when you
change it.

### Why the DLL is loaded from the inside

`InitializeXamlDiagnosticsEx` (exported by `Windows.UI.Xaml.dll`) fails with `0x80070490`
(`ERROR_NOT_FOUND`) when it is called by an external process targeting explorer. The sequence
used here:

1. `ClearTaskbar.exe` installs a `WH_CALLWNDPROC` hook into explorer's taskbar thread, which
   makes Windows load `taptb.dll` into `explorer.exe`.
2. A sent message (`WM_NULL`) fires the hook on that thread - the thread that owns the taskbar's
   XAML objects.
3. From inside, the DLL calls
   `InitializeXamlDiagnosticsEx(L"VisualDiagConnection<n>", GetCurrentProcessId(), L"", <dll>, CLSID, nullptr)`,
   retrying connection names while it returns `ERROR_NOT_FOUND`.
4. Explorer creates the TAP object, `SetSite` receives `IXamlDiagnostics`, the visual tree is
   advised, and the elements above are styled - all on the UI thread, which XAML requires.

Once attached, the DLL is pinned in explorer for the rest of that explorer session; the host
exits immediately after.

### Overhead

After startup the only resident code is `taptb.dll` inside `explorer.exe`: an event-driven
visual-tree callback with no timers, no polling, no IPC, and no separate process or service.
`ClearTaskbar.exe` itself lives for a second or two per login.

## Files

| File | Purpose |
| --- | --- |
| `ClearTaskbar.cpp` | Host: setup menu, window-level transparency, hook-based loading of the DLL, login entry, logging |
| `tap.cpp` | `taptb.dll`: the XAML diagnostics TAP that clears the taskbar and styles the preview fill |
| `ClearTaskbar.rc`, `resource.h` | The setup dialog |
| `build.bat` | Builds both binaries plus the dialog with MSVC (finds Visual Studio itself) |
| `Setup.bat` | Opens the setup menu |
| `Enable startup.bat` / `Disable startup.bat` | Add or remove the login entry without the menu |
| `.gitignore` | Keeps build output out of the repo |

## Command line

```
ClearTaskbar.exe                        apply now; ask for the preview style the first time
ClearTaskbar.exe --setup                show the setup menu
ClearTaskbar.exe --preview clear        preview window see-through
ClearTaskbar.exe --preview black        preview window OLED black
ClearTaskbar.exe --preview accent       preview window in the Windows accent colour
ClearTaskbar.exe --preview 101010       preview window in a custom colour
ClearTaskbar.exe --install              apply and confirm (used by "Enable startup.bat")
ClearTaskbar.exe --uninstall            remove the login entry
ClearTaskbar.exe --startup              what the login entry runs: apply, never ask
```

Settings live in `HKCU\Software\ClearTaskbar` (`PreviewMode`, `PreviewColor`) and the login entry
is a plain per-user value in `HKCU\Software\Microsoft\Windows\CurrentVersion\Run` - no admin
rights, no service, no scheduled task. The entry is rewritten automatically if the folder moves,
and `--startup` means a login never pops the menu up.

A short log is written to `%TEMP%\ClearTaskbar.log` on every run.

## Build

Open any command prompt (no Visual Studio developer prompt needed) and run:

```bat
build.bat
```

It locates Visual Studio's x64 C++ tools and the Windows 10/11 SDK, compiles the dialog with
`rc`, then produces `ClearTaskbar.exe` and `taptb.dll`. Both are x64 and use the static CRT, so no
runtime is needed.

## Requirements and caveats

- Windows 11 **x64**, 22H2 or newer. Developed and tested on build 26300 (26H2).
- **Explorer restarts reset the look.** Run the exe again, or log out and back in.
- Only **one** XAML diagnostics consumer can attach at a time: other taskbar tools
  (TranslucentTB, Windhawk taskbar mods) will conflict with this one.
- The element names above are internal to Windows and are not a stable public API; a future
  build may need them adjusted.
- The binaries are **unsigned**, so SmartScreen may warn on first run.
