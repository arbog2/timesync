@echo off
setlocal
cd /d "%~dp0"

REM Build both x64 and x86. Run from anywhere; scripts resolve via their own folder.
REM Exit codes from the arch scripts: 0 ok, 1 compile/link fail, 2 built but
REM MOVE_FAILED (old exe still running, new binary kept as *_new.exe).
REM 2 is a warning only -- it must not mask as success (old behavior) nor
REM abort the other arch. Only 1 fails the whole build; a final exit code
REM of 2 signals "built but stale exes kept running" to any caller/CI.
set "ANYWARN=0"
call "%~dp0build.bat"
set "RC=%errorlevel%"
if "%RC%"=="1" exit /b 1
if "%RC%"=="2" set "ANYWARN=1" & echo [WARN] x64 built but move failed ^(exe running? close it and re-run^)
call "%~dp0build_x86.bat"
set "RC=%errorlevel%"
if "%RC%"=="1" exit /b 1
if "%RC%"=="2" set "ANYWARN=1" & echo [WARN] x86 built but move failed ^(exe running? close it and re-run^)

echo.
if "%ANYWARN%"=="1" (
  echo [OK] all architectures built, with move warnings ^(stale exes still running^).
  exit /b 2
)
echo [OK] all architectures built.
