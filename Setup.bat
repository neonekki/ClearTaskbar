@echo off
REM Opens the ClearTaskbar menu: preview background style + start with Windows.
cd /d "%~dp0"
"%~dp0ClearTaskbar.exe" --setup
if errorlevel 1 pause
