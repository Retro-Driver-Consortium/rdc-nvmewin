@echo off
setlocal
cd /d "%~dp0"
if not defined WATCOM set "WATCOM=C:\WATCOM"
set "WBIN="
for %%D in (BINNT64 BINNT) do (
    if not defined WBIN if exist "%WATCOM%\%%D\wcl386.exe" set "WBIN=%WATCOM%\%%D"
)
if not defined WBIN (
    echo bar9x: no Open Watcom wcl386.exe under %WATCOM%.
    exit /b 2
)
set "PATH=%WBIN%;%PATH%"
set "INCLUDE=%WATCOM%\H;%WATCOM%\H\NT"
if not exist obj mkdir obj
set "TMP=%CD%\obj"
set "TEMP=%TMP%"
wcl386 -q -bt=nt -w4 -we -i=..\..\src -fo=obj\ -fe=obj\test_bar.exe test_bar.c || exit /b 1
obj\test_bar.exe
exit /b %errorlevel%
