@echo off
setlocal
REM LANTimeSync build script - locates MSVC + Windows SDK and builds x86 release.
REM Produces:
REM   bin\x86\timesync.exe + bin\timesync_x86.exe   student client
REM   bin\x86\teacher.exe + bin\teacher_x86.exe    teacher console
REM Portable: resolves every path from the script's own location (%~dp0).

set "ROOT=%~dp0"
if "%ROOT:~-1%"=="\" set "ROOT=%ROOT:~0,-1%"
set "SRC=%ROOT%\src"
set "OUT=%ROOT%\bin"
set "OUTX86=%OUT%\x86"
set "EXE=%OUTX86%\timesync.exe"
set "TEXE=%OUTX86%\teacher.exe"

REM ---- locate MSVC via vswhere ----
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" set "VSWHERE=%ProgramFiles%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
  echo [ERROR] vswhere.exe not found. Install VS Build Tools.
  exit /b 1
)

for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR (
  echo [ERROR] Visual Studio C++ workload not found.
  exit /b 1
)

REM ---- find the newest MSVC toolset ----
set "MTOOLS="
for /f "delims=" %%i in ('dir /b /ad "%VSDIR%\VC\Tools\MSVC" 2^>nul') do set "MTOOLS=%%i"
if not defined MTOOLS (
  echo [ERROR] No MSVC toolset under "%VSDIR%\VC\Tools\MSVC"
  exit /b 1
)

REM Prefer Hostx64\x86, fall back to Hostx86\x86
set "CL_EXE=%VSDIR%\VC\Tools\MSVC\%MTOOLS%\bin\Hostx64\x86\cl.exe"
if not exist "%CL_EXE%" set "CL_EXE=%VSDIR%\VC\Tools\MSVC\%MTOOLS%\bin\Hostx86\x86\cl.exe"
set "LINK_EXE=%VSDIR%\VC\Tools\MSVC\%MTOOLS%\bin\Hostx64\x86\link.exe"
if not exist "%LINK_EXE%" set "LINK_EXE=%VSDIR%\VC\Tools\MSVC\%MTOOLS%\bin\Hostx86\x86\link.exe"
if not exist "%CL_EXE%"   ( echo [ERROR] x86 cl.exe not found. Install the VS x86 tools. & exit /b 1 )
if not exist "%LINK_EXE%" ( echo [ERROR] x86 link.exe not found. & exit /b 1 )

REM ---- find the newest Windows SDK ----
set "SDKROOT=%ProgramFiles(x86)%\Windows Kits\10"
set "SDKVER="
for /f "delims=" %%i in ('dir /b /ad "%SDKROOT%\Include" 2^>nul') do set "SDKVER=%%i"
set "SDKINC=%SDKROOT%\Include\%SDKVER%"
set "SDKLIB=%SDKROOT%\Lib\%SDKVER%\um\x86"
if not exist "%SDKINC%\um\windows.h" ( echo [ERROR] Windows SDK headers missing & exit /b 1 )

REM ---- resource compiler ----
set "RC_EXE=%SDKROOT%\bin\%SDKVER%\x86\rc.exe"
if not exist "%RC_EXE%" set "RC_EXE=%SDKROOT%\bin\x86\rc.exe"
if not exist "%RC_EXE%" set "RC_EXE=%SDKROOT%\bin\%SDKVER%\x64\rc.exe"
if not exist "%RC_EXE%" set "RC_EXE=%SDKROOT%\bin\x64\rc.exe"
if not exist "%RC_EXE%" (
  echo [WARN] rc.exe not found, building without resources
  set "RC_EXE="
)

if not exist "%OUT%"    mkdir "%OUT%"
if not exist "%OUTX86%" mkdir "%OUTX86%"

REM Windows 7 SP1 target: 0x0601 = Win7 RTM/SP1, NTDDI 0x06010000.
REM /SUBSYSTEM:WINDOWS,6.01 + /OSVERSION:6.1 set the PE minimum OS fields.
set CFLAGS=/nologo /O1 /MT /W3 /utf-8 /D_CRT_SECURE_NO_WARNINGS /DWIN32_LEAN_AND_MEAN /D_WINSOCK_DEPRECATED_NO_WARNINGS /DFD_SETSIZE=512 /D_WIN32_WINNT=0x0601 /DWINVER=0x0601 /DNTDDI_VERSION=0x06010000
set LFLAGS=/nologo /OPT:REF /OPT:ICF /SUBSYSTEM:WINDOWS,6.01 /OSVERSION:6.1 /ENTRY:mainCRTStartup
set LIBS=version.lib kernel32.lib user32.lib gdi32.lib advapi32.lib shell32.lib ws2_32.lib ntdll.lib ole32.lib comctl32.lib comdlg32.lib bcrypt.lib wtsapi32.lib userenv.lib setupapi.lib cfgmgr32.lib iphlpapi.lib gdiplus.lib

echo [build-x86] toolset %MTOOLS%  SDK %SDKVER%  arch x86

pushd "%ROOT%"
if defined RC_EXE (
  echo [build-x86] compiling resources...
  "%RC_EXE%" /nologo /dSTUDENT_APP /fo student.res /i "%SDKINC%\um" /i "%SDKINC%\shared" src\resource.rc
  if errorlevel 1 goto :fail
  "%RC_EXE%" /nologo /dTEACHER_APP /fo teacher.res /i "%SDKINC%\um" /i "%SDKINC%\shared" src\resource.rc
  if errorlevel 1 goto :fail
)

echo [build-x86] compiling sqlite...
"%CL_EXE%" %CFLAGS% /W0 /DSQLITE_OMIT_LOAD_EXTENSION /DSQLITE_DQS=0 /DSQLITE_DEFAULT_MEMSTATUS=0 /DSQLITE_OMIT_DEPRECATED ^
  /I"%SDKINC%\um" /I"%SDKINC%\shared" /I"%SDKINC%\ucrt" /I"%VSDIR%\VC\Tools\MSVC\%MTOOLS%\include" ^
  /c src\third_party\sqlite\sqlite3.c
if errorlevel 1 goto :fail

echo [build-x86] compiling student sources...
"%CL_EXE%" %CFLAGS% /I"%SDKINC%\um" /I"%SDKINC%\shared" /I"%SDKINC%\ucrt" /I"%VSDIR%\VC\Tools\MSVC\%MTOOLS%\include" ^
  /c src\util.c src\config.c src\config_extra.c src\ntp.c src\timeset.c src\service.c src\task.c src\auth.c src\startup.c src\ntpserver.c src\watermark.c src\cguard.c src\trayguard.c src\netguard.c src\lms_net.c src\lms_scrrun.c src\lms_agent.c src\lms_guard.c src\lms_notify.c src\lms_studentcfg.c src\lms_rich.c src\lms_img.cpp src\window.c src\main.c
if errorlevel 1 goto :fail

echo [build-x86] compiling teacher sources...
"%CL_EXE%" %CFLAGS% /I"%SDKINC%\um" /I"%SDKINC%\shared" /I"%SDKINC%\ucrt" /I"%VSDIR%\VC\Tools\MSVC\%MTOOLS%\include" ^
  /Isrc\third_party\sqlite /c src\lms_teacher.c src\lms_teachui.c src\lms_roster.c src\lms_inflate.c src\lms_zip.c src\lms_xlsx.c src\lms_db.c src\lms_update.c src\lms_script.c src\lms_scrrun.c src\lms_teachrich.c src\lms_rich.c src\lms_img.cpp src\teacher_main.c
if errorlevel 1 goto :fail

set "SHARED=util.obj config.obj config_extra.obj ntpserver.obj lms_net.obj lms_rich.obj lms_img.obj"
REM lms_rich.obj / lms_img.obj are already in SHARED -- listing them again
REM here caused LNK4042 (duplicate object). Keep them only in SHARED.
set "STUDENT= ntp.obj timeset.obj service.obj task.obj auth.obj startup.obj watermark.obj cguard.obj trayguard.obj netguard.obj lms_agent.obj lms_scrrun.obj lms_guard.obj lms_notify.obj lms_studentcfg.obj window.obj main.obj"
set "TEACHER= lms_teacher.obj lms_teachui.obj lms_roster.obj lms_inflate.obj lms_zip.obj lms_xlsx.obj lms_db.obj lms_update.obj lms_script.obj lms_scrrun.obj lms_teachrich.obj sqlite3.obj teacher_main.obj"

if defined RC_EXE (
  "%LINK_EXE%" %LFLAGS% /LIBPATH:"%SDKLIB%" /LIBPATH:"%SDKROOT%\Lib\%SDKVER%\ucrt\x86" ^
    /LIBPATH:"%VSDIR%\VC\Tools\MSVC\%MTOOLS%\lib\x86" ^
    %SHARED%%STUDENT% student.res /OUT:"%OUTX86%\timesync_new.exe" %LIBS%
) else (
  "%LINK_EXE%" %LFLAGS% /LIBPATH:"%SDKLIB%" /LIBPATH:"%SDKROOT%\Lib\%SDKVER%\ucrt\x86" ^
    /LIBPATH:"%VSDIR%\VC\Tools\MSVC\%MTOOLS%\lib\x86" ^
    %SHARED%%STUDENT% /OUT:"%OUTX86%\timesync_new.exe" %LIBS%
)
if errorlevel 1 goto :fail

if defined RC_EXE (
  "%LINK_EXE%" %LFLAGS% /LIBPATH:"%SDKLIB%" /LIBPATH:"%SDKROOT%\Lib\%SDKVER%\ucrt\x86" ^
    /LIBPATH:"%VSDIR%\VC\Tools\MSVC\%MTOOLS%\lib\x86" ^
    %SHARED%%TEACHER% teacher.res /OUT:"%OUTX86%\teacher_new.exe" %LIBS%
) else (
  "%LINK_EXE%" %LFLAGS% /LIBPATH:"%SDKLIB%" /LIBPATH:"%SDKROOT%\Lib\%SDKVER%\ucrt\x86" ^
    /LIBPATH:"%VSDIR%\VC\Tools\MSVC\%MTOOLS%\lib\x86" ^
    %SHARED%%TEACHER% /OUT:"%OUTX86%\teacher_new.exe" %LIBS%
)
if errorlevel 1 goto :fail
popd

powershell -NoProfile -Command "Move-Item -Force '%OUTX86%\timesync_new.exe' '%EXE%' -ErrorAction Stop; Move-Item -Force '%OUTX86%\teacher_new.exe' '%TEXE%' -ErrorAction Stop; Copy-Item -Force '%EXE%' '%OUT%\timesync_x86.exe' -ErrorAction Stop; Copy-Item -Force '%TEXE%' '%OUT%\teacher_x86.exe' -ErrorAction Stop; Write-Host 'MOVE_OK'"
if errorlevel 1 (
  echo MOVE_FAILED - new binaries kept at %OUTX86%\timesync_new.exe / teacher_new.exe ^(old ones may be running^)
  exit /b 2
)

del /q "%ROOT%\*.obj" "%ROOT%\resource.res" "%ROOT%\student.res" "%ROOT%\teacher.res" 2>nul
echo [OK] built %EXE% and %OUT%\timesync_x86.exe
echo [OK] built %TEXE% and %OUT%\teacher_x86.exe
exit /b 0

:fail
popd
echo [ERROR] x86 build failed.
exit /b 1
