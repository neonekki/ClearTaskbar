@echo off
REM Opens the ClearTaskbar menu: taskbar background, hover preview, start with Windows.
title ClearTaskbar
color 0F
cd /d "%~dp0"
"%~dp0ClearTaskbar.exe" --setup
if errorlevel 1 pause
