@echo off
rem build.cmd [qemu] - NVMEWVSD.VXD, the IOS layer of Windows 98 SE, Me and 95
rem that lets large requests reach the NVMe miniport whole (README.md, "Large
rem requests on Windows 98 SE, Me and 95"). Run on a Windows host (cmd), not
rem on the 9x build machine: Open Watcom 2 and Python do not run there.
rem
rem   (none)  the release image: obj\NVMEWVSD.VXD
rem           stage in releases\rdc-nvmewin-<version>\WIN9X
rem   qemu    the image that writes what it does to QEMU's debug console
rem           (port 0E9h): obj\qemu\NVMEWVSD.VXD; for tests, never shipped
rem
rem Exit 0 built, 1 failed, 2 not built (no Open Watcom 2, no Windows 98 SE
rem DDK or no Python that runs on this host).
rem
rem Compile: Open Watcom 2 wcc386 under WATCOM (default C:\WATCOM). Link:
rem the Windows 98 SE DDK's LINK 5.12 /VXD (DDK98, default C:\98DDK),
rem staged with the DDK's headers by stage-ddk.ps1 (each held to its
rem SHA-256), which reads Watcom's OMF objects (warning LNK4033). LINK 5.12
rem mislinks three OMF shapes Watcom writes (xHCI98's record 30, section
rem 6.1): so no file-scope static in the sources, the data in an object of
rem its own (vsd_data.c), omfpub.py moving every PUBDEF to just before
rem MODEND and setting the THEADR name to the source's base name,
rem omfcheck.py failing on any of the shapes left, and callcheck.py failing
rem if a call or a segment-relative fixup in the image lands anywhere but
rem where the compiler named.
rem
rem Copyright (c) 2026 Retro Driver Consortium. Original author: Yeo Kheng Meng.
rem SPDX-License-Identifier: BSD-3-Clause; see LICENSE at the top of the repository.
rem From xHCI98 3.6.0.0 (https://github.com/yeokm1/xhci98, src/vsd/build.cmd,
rem commit 044021d0178de83f8c6b0818bc3aa1ecc10cc2f5). Changed here: the layer's
rem names.
setlocal
cd /d "%~dp0"
set "FLAV=%~1"
set "O=obj"
set "DEF="
if /i "%FLAV%"=="qemu" (
    set "O=obj\qemu"
    set "DEF=-dVSD_DEBUGCON %VSD_TEST_DEFS%"
)
if not "%FLAV%"=="" if /i not "%FLAV%"=="qemu" (
    echo usage: build.cmd [qemu]
    exit /b 1
)
rem The flavour's image goes first: whatever fails below, none is left.
if exist "%O%\NVMEWVSD.VXD" del "%O%\NVMEWVSD.VXD"
if exist "%O%\NVMEWVSD.VXD" (
    echo NVMEWVSD.VXD: the old %O%\NVMEWVSD.VXD could not be deleted
    exit /b 1
)
if "%WATCOM%"=="" set "WATCOM=C:\WATCOM"
set "WBIN="
for %%D in (BINNT64 BINNT) do (
    if not defined WBIN if exist "%WATCOM%\%%D\wcc386.exe" set "WBIN=%WATCOM%\%%D"
)
if not defined WBIN (
    echo NVMEWVSD.VXD was not built: no Open Watcom wcc386.exe under %WATCOM%.
    exit /b 2
)
set "PY="
for %%P in (python.exe) do set "PY=%%~$PATH:P"
if not defined PY (
    echo NVMEWVSD.VXD was not built: no Python on PATH for its link checks.
    exit /b 2
)
rem The Microsoft Store's python.exe alias is found on PATH too, and runs
rem nothing (exit 9009): that is no Python, not a failed link check.
"%PY%" -I -c "import sys" >nul 2>&1 && goto pyok
echo NVMEWVSD.VXD was not built: %PY% on PATH does not run Python.
exit /b 2
:pyok
if not exist obj mkdir obj
powershell -NoProfile -ExecutionPolicy Bypass -File stage-ddk.ps1 >obj\stage.log 2>&1
if errorlevel 1 (
    type obj\stage.log
    echo NVMEWVSD.VXD was not built: the Windows 98 SE DDK members are missing or not the recorded ones.
    exit /b 2
)
if not exist "%O%" mkdir "%O%"
set "PATH=%WBIN%;%PATH%"
rem -zp1: the DDK's C headers mirror the packed MASM layouts. -zc: string
rem literals in the code segment. -s: no stack probes. -zl -zls: no
rem default-library records. -oxi: inline outp. -we: a warning fails. -zld:
rem no dependency records (each header's full path and time stamp), so with
rem omfpub.py's THEADR the objects do not depend on where they are built.
set "CF=-q -bt=windows -3r -zp1 -zc -s -zl -zls -zld -oxi -w4 -we -i=obj\inc -i=%WATCOM%\H %DEF%"
for %%F in (vsd vsd_list vsd_data) do (
    wcc386 %CF% -fo=%O%\%%F.obj %%F.c || exit /b 1
    "%PY%" -I omfpub.py %O%\%%F.obj || exit /b 1
)
"%PY%" -I omfcheck.py %O%\vsd.obj %O%\vsd_list.obj %O%\vsd_data.obj || exit /b 1
rem Linked as VSDNEW.VXD and made NVMEWVSD.VXD only once every check below
rem has passed (the old image is deleted at the start), so a build that
rem fails anywhere leaves no image to package.
if exist %O%\VSDNEW.VXD del %O%\VSDNEW.VXD
"%PY%" -I callcheck.py --self-test || exit /b 1
obj\bin\link.exe /VXD /NOD /NOLOGO /IGNORE:4033 /IGNORE:4078 /IGNORE:4039 /IGNORE:4070 /IMPLIB:%O%\nvmewvsd.lib /OUT:%O%\VSDNEW.VXD /MAP:%O%\nvmewvsd.map /DEF:nvmewvsd.def %O%\vsd.obj %O%\vsd_list.obj %O%\vsd_data.obj
if errorlevel 1 exit /b 1
"%PY%" -I callcheck.py %O%\VSDNEW.VXD %O%\nvmewvsd.map %O%\vsd.obj %O%\vsd_list.obj %O%\vsd_data.obj || exit /b 1
set "QF="
if /i "%FLAV%"=="qemu" set "QF=-Qemu"
rem The release image writes to no I/O port: Open Watcom's disassembler
rem lists every object's code, and no IN/OUT-family instruction may be in it
rem (the qemu image's debug-console writes are its alone).
if /i not "%FLAV%"=="qemu" (
    for %%F in (vsd vsd_list vsd_data) do (
        wdis %O%\%%F.obj > %O%\%%F.dis || (
            echo NVMEWVSD.VXD: wdis could not disassemble %%F.obj
            exit /b 1
        )
        findstr /r /i /c:"[ 	]out[sbwd]*[ 	]" /c:"[ 	]out$" /c:"[ 	]in[sbwd]*[ 	]" /c:"[ 	]in$" %O%\%%F.dis >nul && (
            echo NVMEWVSD.VXD: %%F.obj has a port instruction in the release build
            exit /b 1
        )
        findstr /r /c:"^0000 " %O%\%%F.dis >nul || (
            echo NVMEWVSD.VXD: %%F.dis holds no disassembled code
            exit /b 1
        )
    )
)
powershell -NoProfile -ExecutionPolicy Bypass -File check-vsd.ps1 -SelfTest || exit /b 1
powershell -NoProfile -ExecutionPolicy Bypass -File check-vsd.ps1 %O%\VSDNEW.VXD %QF% || exit /b 1
move /y %O%\VSDNEW.VXD %O%\NVMEWVSD.VXD >nul || exit /b 1
echo built %O%\NVMEWVSD.VXD
exit /b 0
