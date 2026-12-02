@echo off
REM Double-click this to stop ClearTaskbar from starting with Windows.
setlocal
cd /d "%~dp0"

if not exist "%~dp0ClearTaskbar.exe" (
    echo ClearTaskbar.exe is not in this folder.
    echo Keep this file next to ClearTaskbar.exe and taptb.dll.
    echo.
    pause
    exit /b 1
)

"%~dp0ClearTaskbar.exe" --uninstall
if errorlevel 1 (
    echo.
    echo Could not remove the startup entry - see %TEMP%\ClearTaskbar.log
    echo.
    pause
    exit /b 1
)

echo.
echo ClearTaskbar will no longer start with Windows.
echo The taskbar keeps its current look until explorer restarts.
echo.
pause
