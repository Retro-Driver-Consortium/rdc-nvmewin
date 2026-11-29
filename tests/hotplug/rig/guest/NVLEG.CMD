@echo off
if "%2"=="legacy" goto legacy
if "%1"=="tool-legacy" goto legacytool
setlocal
set NV34_MEDIA=%~d0
if "%1"=="inst" goto install
if "%1"=="pnp-log" goto pnplog
if "%1"=="format" goto format
if "%1"=="tool" goto tool
"%~dp0NVPROBE.EXE" %2 %1 >COM1
goto end

:tool
"%~dp0NVCTOOL.EXE" %2 %3 >COM1 2>&1
goto end

:legacytool
echo NV tool BEGIN %2 %3
A:\NVCTOOL.EXE %2 %3
goto end

:legacy
if "%1"=="oem-restart" goto oemrestart
A:\NVPROBE.EXE legacy %1 >COM1
if errorlevel 1 goto end
if "%1"=="write" if "%3"=="restart" goto restart
if "%1"=="warm" if "%3"=="off" goto poweroff
if "%1"=="cold" if "%3"=="off" goto poweroff
goto end

:oemrestart
A:\NVOEM.EXE >COM1 2>&1
if errorlevel 1 goto end
:restart
A:\NVPROBE.EXE legacy restart >COM1
goto end

:poweroff
A:\NVPROBE.EXE legacy off >COM1
goto end

:install
echo NV install BEGIN >COM1
md C:\NV34
md C:\NV34\%2
copy /b "%~dp0NVMEWIN.INF" C:\NV34\NVMEWIN.INF >COM1
if errorlevel 1 goto instbad
copy /b "%~dp0NVMEWIN.SYS" C:\NV34\%2\NVMEWIN.SYS >COM1
if errorlevel 1 goto instbad
copy /b "%~dp0NVMEWPP.DLL" C:\NV34\%2\NVMEWPP.DLL >COM1
if errorlevel 1 goto instbad
rem The undecorated model uses root source files on Windows 2000.
copy /b "%~dp0NVMEWIN.SYS" C:\NV34\NVMEWIN.SYS >COM1
if errorlevel 1 goto instbad
copy /b "%~dp0NVMEWPP.DLL" C:\NV34\NVMEWPP.DLL >COM1
if errorlevel 1 goto instbad
if "%3"=="prestage" (
    "%~dp0NVPNP.EXE" >COM1 2>&1
) else (
    "%~dp0NVINST.EXE" >COM1 2>&1
)
set NVERR=%errorlevel%
goto instend
:instbad
set NVERR=2
:instend
echo NV install RC %NVERR% >COM1
echo NV install END >COM1
goto end

:pnplog
copy /b /y "%windir%\setupapi.log" A:\PNP.LOG
if errorlevel 1 (
    echo NV pnp-log END fail >COM1
) else (
    echo NV pnp-log END ok >COM1
)
goto end

:format
echo NV format BEGIN >COM1
"%~dp0NVPROBE.EXE" pnp guard >C:\NV34\DISK.TXT
set NVERR=%errorlevel%
type C:\NV34\DISK.TXT >COM1
if not "%NVERR%"=="0" goto fmtbad
set NVDISK=
for /f "tokens=4" %%D in ('findstr /b /c:"NV guard DISK " C:\NV34\DISK.TXT') do set NVDISK=%%D
if not defined NVDISK goto fmtbad
>C:\NV34\PART.TXT echo select disk %NVDISK%
type "%~dp0PART.TXT" >>C:\NV34\PART.TXT
diskpart /s C:\NV34\PART.TXT >COM1 2>&1
if errorlevel 1 goto fmtbad
rem XP/2003 DiskPart has no format command. The new blank partition is R:.
echo Y|format R: /fs:ntfs /q /v:NV34DATA >COM1 2>&1
if errorlevel 1 goto fmtbad
echo NV format END ok >COM1
goto end
:fmtbad
echo NV format END fail >COM1
:end
