@echo off
rem run.cmd - builds and runs test_vsd_list.c, the host suite of the pure
rem half of NVMEWVSD.VXD (src\9X\vsd\vsd_list.c), with Open Watcom 2 under
rem WATCOM (default C:\WATCOM), the compiler the layer itself is built with.
rem Exit 0 when every check passes.
rem
rem Copyright (c) 2026 Retro Driver Consortium. Original author: Yeo Kheng Meng.
rem SPDX-License-Identifier: BSD-3-Clause; see LICENSE at the top of the repository.
setlocal
cd /d "%~dp0"
if "%WATCOM%"=="" set "WATCOM=C:\WATCOM"
set "WBIN="
for %%D in (BINNT64 BINNT) do (
    if not defined WBIN if exist "%WATCOM%\%%D\wcl386.exe" set "WBIN=%WATCOM%\%%D"
)
if not defined WBIN (
    echo test_vsd_list was not built: no Open Watcom wcl386.exe under %WATCOM%.
    exit /b 2
)
set "PATH=%WBIN%;%PATH%"
set "INCLUDE=%WATCOM%\H;%WATCOM%\H\NT"
if not exist obj mkdir obj
wcl386 -q -bt=nt -w4 -we -i=..\..\src\9X\vsd -fo=obj\ -fe=obj\test_vsd_list.exe test_vsd_list.c ..\..\src\9X\vsd\vsd_list.c || exit /b 1
obj\test_vsd_list.exe
exit /b %errorlevel%
