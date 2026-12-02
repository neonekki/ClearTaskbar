@echo off
REM Sets the taskbar thumbnail-preview background colour.
REM Enter = pure black (#000000), or type 6 hex digits (e.g. 101010), or "default" for Windows'.
cd /d "%~dp0"
echo.
echo Taskbar thumbnail preview background
echo   pure black .......... press Enter
echo   custom colour ....... type 6 hex digits, e.g. 101010
echo   Windows' own look ... type: default
echo.
set "COLOR="
set /p "COLOR=Colour: "
if not defined COLOR set "COLOR=000000"
"%~dp0ClearTaskbar.exe" --preview-color %COLOR% --install
echo.
pause
