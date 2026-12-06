# ClearTaskbar

A small Windows 11 utility for the taskbar: make it **fully see-through** (or give it a colour
and opacity), remove the **1px separator line** along its top edge, and style the background of
the window that pops up when you hover a taskbar button.

Windows 11 has no setting for any of this. The taskbar is drawn by XAML and paints its own opaque
background plus a border, so ClearTaskbar styles both layers it is painted on, applies the result,
and exits. There is no tray icon, no service, and no extra process left running.

## What it does

- **Taskbar background:** fully clear, or a solid colour at any opacity - on every monitor.
- **Top separator line:** removed (both the XAML stroke and the 1px window border), or kept, as
  you prefer.
- **Hover preview window:** clear, or left at Windows' own grey. The previews themselves keep
  working exactly as before.
- **Exit behaviour:** applies once and terminates; it is registered to run once per login, so it
  costs nothing while you work.

## First run: the setup window

Run `ClearTaskbar.exe` (or `ClearTaskbarSetup.exe`) the first time and a small dark WinUI 3 window
appears:

```
Taskbar background
  ( ) Fully clear (see-through)
  ( ) Colour: [colour picker]    Opacity: [slider] %
  [x] Remove the top separator line

Hover preview background
  ( ) Clear (see-through)   ( ) Windows default (grey)

[ ] Start ClearTaskbar with Windows
                                     [ Apply ]  [ Cancel ]
```

Press **Apply** and the look is applied immediately. The checkbox reflects whether ClearTaskbar is
actually registered to start with Windows, so unchecking it really removes the login entry and it
stays unchecked next time. The menu only opens on its own while nothing has been configured yet;
after that a plain run of the exe just applies and exits. `--setup` (or running `ClearTaskbarSetup.exe`)
reopens it at any time.

## How it works

The taskbar is a normal Win32 window (`Shell_TrayWnd`, plus `Shell_SecondaryTrayWnd` per extra
monitor) whose client area is a XAML island. Styling it therefore takes two steps.

### 1. Window level (`ClearTaskbar.exe`)

For every taskbar window:

- `SetWindowCompositionAttribute` with `ACCENT_ENABLE_TRANSPARENTGRADIENT` and a fully
  transparent colour, so the window itself is per-pixel transparent instead of painting an
  opaque backdrop behind the XAML.
- `DwmSetWindowAttribute(hwnd, DWMWA_BORDER_COLOR, DWMWA_COLOR_NONE)` when the separator line is
  set to be removed - that 1px DWM border is what is left of it once the XAML stroke is gone.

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
Tree uses), subscribes to visual-tree changes, then:

- `BackgroundFill`: at 0% opacity the fill is hidden (fully clear); above that it gets a solid
  `SolidColorBrush` in the chosen colour with that opacity as its alpha.
- `BackgroundStroke`: hidden when the separator should go, left alone when it should stay.
- `BackgroundControl`: hidden only in fully-clear mode, so nothing is painted behind the fill.

Elements are re-sent as `Add` mutations whenever the shell rebuilds the taskbar, so the styles are
re-applied instead of relying on a timer.

### 3. The hover preview window

That popup reuses the same element names one level deeper:

```
Taskbar.TaskbarBackground#HoverFlyoutBackgroundControl > Grid > Rectangle#BackgroundFill
```

The TAP tells the two apart by walking the parent chain for a `*Flyout*` name. The chain comes
from the `ParentChildRelation` the diagnostics API reports with every element, because
`FrameworkElement.Parent` is null for elements created inside templates - that is what made
earlier versions clear the preview fill by mistake. Those links live in a fixed-size
open-addressing table (4096 slots, bounded probe), and the walk plus the registry read only
happen for the handful of `Background*` elements rather than for every element in the tree.
The preview fill then gets:

| Style | What happens |
| --- | --- |
| Clear | `Opacity = 0` |
| Windows default | nothing is touched, the shell paints its own grey |

Recolouring the popup was tried and dropped: setting the fill and its parent containers reports
success, but the grey the popup actually paints comes from layers that are not exposed through
the diagnostics tree, so the popup kept its own colour. Clear works because opacity on the named
fill is what makes it see-through.

Settings are re-read whenever a preview appears, so a change shows up on the next hover.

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

Once attached, the DLL stays pinned in explorer for the rest of that explorer session; the host
exits immediately after.

### Overhead

After startup the only resident code is `taptb.dll` inside `explorer.exe`: an event-driven
visual-tree callback with no timers, no polling, no IPC, and no separate process or service.
`ClearTaskbar.exe` itself lives for a second or two per login.

## Files

| File | Purpose |
| --- | --- |
| `ClearTaskbar.cpp` | Host: setup menu, window-level transparency, hook-based loading of the DLL, login entry, logging |
| `tap.cpp` | `taptb.dll`: the XAML diagnostics TAP that styles the taskbar and the preview fill |
| `Setup/` | WinUI 3 setup app (`ClearTaskbarSetup.exe`): the primary setup window (dark, fluent) |
| `Enable startup.bat` / `Disable startup.bat` | Add or remove the login entry without the menu |
| `.gitignore` | Keeps build output out of the repo |

## Command line

```
ClearTaskbar.exe                          apply now; open the menu the first time
ClearTaskbar.exe --setup                  show the setup menu
ClearTaskbar.exe --taskbar clear          taskbar fully see-through
ClearTaskbar.exe --taskbar 202020         taskbar in a solid colour
ClearTaskbar.exe --opacity 60             opacity of that colour, 0-100
ClearTaskbar.exe --separator off          remove the top separator line (default)
ClearTaskbar.exe --separator on           keep the top separator line
ClearTaskbar.exe --preview clear          hover preview see-through
ClearTaskbar.exe --preview default        hover preview left at Windows' grey
ClearTaskbar.exe --install                apply and confirm (used by "Enable startup.bat")
ClearTaskbar.exe --uninstall              remove the login entry
ClearTaskbar.exe --startup                what the login entry runs: apply, never ask
```

Settings live in `HKCU\Software\ClearTaskbar` (`TaskbarColor`, `TaskbarOpacity`,
`RemoveSeparator`, `PreviewMode`; an old `PreviewColor` value is ignored) and the login entry is a plain per-user value in
`HKCU\Software\Microsoft\Windows\CurrentVersion\Run` - no admin rights, no service, no scheduled
task. The entry is rewritten automatically if the folder moves, and `--startup` means a login
never pops the menu up.

A short log is written to `%TEMP%\ClearTaskbar.log` on every run.

## Download

Grab the zip from the [latest release](https://github.com/neonekki/ClearTaskbar/releases/latest)
and extract it - `ClearTaskbar.exe`, `taptb.dll` and `ClearTaskbarSetup.exe` must stay in the same
folder. `ClearTaskbarSetup.exe` is the primary setup window (run it directly, or run
`ClearTaskbar.exe` / `ClearTaskbar.exe --setup` to open it).

## Build

The setup window is a WinUI 3 app built with MSBuild (Visual Studio with the "Windows application
development" workload + "C++ WinUI app development tools"):

```bat
msbuild Setup\ClearTaskbarSetup.vcxproj -restore -p:Configuration=Release -p:Platform=x64
```

The engine and its TAP are built with MSVC from a developer prompt:

```bat
rc /nologo /fo ClearTaskbar.res ClearTaskbar.rc
cl /nologo /O1 /MT /GS- /EHsc /LD tap.cpp /Fe:taptb.dll /link /NODEFAULTLIB:MSVCRT user32.lib advapi32.lib RuntimeObject.lib WindowsApp.lib
cl /nologo /O1 /MT /GS- /EHsc ClearTaskbar.cpp ClearTaskbar.res /Fe:ClearTaskbar.exe /link /SUBSYSTEM:WINDOWS user32.lib dwmapi.lib advapi32.lib comdlg32.lib uxtheme.lib gdi32.lib shell32.lib
del *.obj *.lib *.exp *.res
```

Prebuilt binaries are provided on the releases page, which is the recommended way to get them.

## Requirements and caveats

- Windows 11 **x64**, 22H2 or newer. Developed and tested on build 26300 (26H2).
- **Explorer restarts reset the look.** Run the exe again, or log out and back in.
- Only **one** XAML diagnostics consumer can attach at a time: other taskbar tools
  (TranslucentTB, Windhawk taskbar mods) will conflict with this one.
- The element names above are internal to Windows and are not a stable public API; a future
  build may need them adjusted.
- The binaries are **unsigned**, so SmartScreen may warn on first run.

## License

GPLv3 - see [LICENSE](LICENSE).
