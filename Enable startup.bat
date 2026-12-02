@echo off
REM Double-click this to make ClearTaskbar apply itself at every login.
setlocal
cd /d "%~dp0"

if not exist "%~dp0ClearTaskbar.exe" (
    echo ClearTaskbar.exe is not in this folder.
    echo Keep this file next to ClearTaskbar.exe and taptb.dll.
    echo.
    pause
    exit /b 1
)

"%~dp0ClearTaskbar.exe" --install
if errorlevel 1 (
    echo.
    echo Could not enable startup - see %TEMP%\ClearTaskbar.log
    echo.
    pause
    exit /b 1
)

echo.
echo Enabled. From now on ClearTaskbar starts with Windows, applies the look
echo and exits. Nothing extra stays running in the background.
echo.
echo Use "Disable startup.bat" in this folder to undo the login part.
echo.
pause
