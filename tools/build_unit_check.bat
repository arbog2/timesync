@echo off
setlocal
REM Compile and run tools\unit_check.c (pure-function regression checks).
REM Locates MSVC + Windows SDK the same way build.bat does.
set "ROOT=%~dp0.."
for %%a in ("%ROOT%") do set "ROOT=%%~fa"

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" set "VSWHERE=%ProgramFiles%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" ( echo [ERROR] vswhere.exe not found. & exit /b 1 )

for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR ( echo [ERROR] VS C++ workload not found. & exit /b 1 )

set "MTOOLS="
for /f "delims=" %%i in ('dir /b /ad "%VSDIR%\VC\Tools\MSVC" 2^>nul') do set "MTOOLS=%%i"
set "CL_EXE=%VSDIR%\VC\Tools\MSVC\%MTOOLS%\bin\Hostx64\x64\cl.exe"

set "SDKROOT=%ProgramFiles(x86)%\Windows Kits\10"
set "SDKVER="
for /f "delims=" %%i in ('dir /b /ad "%SDKROOT%\Include" 2^>nul') do set "SDKVER=%%i"
set "SDKINC=%SDKROOT%\Include\%SDKVER%"

set CFLAGS=/nologo /O1 /MT /W3 /utf-8 /D_CRT_SECURE_NO_WARNINGS /DWIN32_LEAN_AND_MEAN /D_WINSOCK_DEPRECATED_NO_WARNINGS /DFD_SETSIZE=512 /D_WIN32_WINNT=0x0601 /DWINVER=0x0601 /DNTDDI_VERSION=0x06010000
set LIBS=version.lib kernel32.lib user32.lib advapi32.lib ws2_32.lib bcrypt.lib

pushd "%ROOT%"
echo [unit_check] compiling...
"%CL_EXE%" %CFLAGS% /I"%SDKINC%\um" /I"%SDKINC%\shared" /I"%SDKINC%\ucrt" /I"%VSDIR%\VC\Tools\MSVC\%MTOOLS%\include" /Isrc /I"src\third_party\sqlite" ^
  tools\unit_check.c src\lms_net.c src\util.c src\config.c src\config_extra.c src\lms_rich.c src\lms_roster.c src\lms_xlsx.c src\lms_zip.c src\lms_inflate.c ^
  /Fe"%TEMP%\unit_check.exe" %LIBS% /link /LIBPATH:"%SDKROOT%\Lib\%SDKVER%\um\x64" /LIBPATH:"%SDKROOT%\Lib\%SDKVER%\ucrt\x64" /LIBPATH:"%VSDIR%\VC\Tools\MSVC\%MTOOLS%\lib\x64"
if errorlevel 1 ( popd & echo [ERROR] unit_check build failed. & exit /b 1 )
popd

echo [unit_check] running...
"%TEMP%\unit_check.exe" "%ROOT%\tools\fixtures"
exit /b %errorlevel%
