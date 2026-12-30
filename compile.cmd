@echo off
rem Double-click to build SmartPack on Windows. Runs compile.ps1 (see its header),
rem passing on any arguments, e.g.  compile.cmd -Deps
rem With no arguments (as from a double-click) it waits for a key at the end, so the
rem window stays open to read.
setlocal
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0compile.ps1" %*
set "result=%errorlevel%"
if "%~1"=="" pause
exit /b %result%
