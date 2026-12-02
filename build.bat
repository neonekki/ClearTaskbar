@echo off
REM Builds ClearTaskbar.exe + taptb.dll. Works from any prompt or a double-click: it finds
REM Visual Studio's x64 C++ environment itself and calls vcvars64.bat before compiling.
setlocal
cd /d "%~dp0"

REM --- locate vcvars64.bat (Visual Studio 2022 / 2026 / 2019 / 2017, any edition) ----------
set "VCVARS="
for %%r in ("%ProgramFiles%" "%ProgramFiles(x86)%") do (
    for /d %%y in ("%%~r\Microsoft Visual Studio\*") do (
        for /d %%e in ("%%~y\*") do (
            if exist "%%~e\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%%~e\VC\Auxiliary\Build\vcvars64.bat"
        )
    )
)
if not defined VCVARS goto :novs

call "%VCVARS%" >nul
if errorlevel 1 goto :novs

rc /nologo /fo ClearTaskbar.res ClearTaskbar.rc || goto :fail
cl /nologo /O1 /MT /GS- /EHsc /LD tap.cpp /Fe:taptb.dll /link /NODEFAULTLIB:MSVCRT user32.lib advapi32.lib RuntimeObject.lib WindowsApp.lib || goto :fail
cl /nologo /O1 /MT /GS- /EHsc ClearTaskbar.cpp ClearTaskbar.res /Fe:ClearTaskbar.exe /link /SUBSYSTEM:WINDOWS user32.lib dwmapi.lib advapi32.lib comdlg32.lib uxtheme.lib gdi32.lib shell32.lib || goto :fail

del *.obj *.lib *.exp *.res 2>nul
echo.
echo Built ClearTaskbar.exe + taptb.dll. Keep them in the same folder.
echo Run ClearTaskbar.exe once; run it again after explorer restarts.
exit /b 0

:novs
echo Could not find Visual Studio with the C++ x64 tools and the Windows SDK.
exit /b 1

:fail
echo Build failed.
exit /b 1
