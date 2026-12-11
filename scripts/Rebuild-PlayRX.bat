@echo off
rem Rebuilds Play RX after you changed the code: only what changed is compiled (scripts\build-windows.sh --quick: no
rem MSYS2 update, no toolchain step), Play RX's tests run, and run\ gets the result (a Play RX running from run\ is
rem closed first). Log: build\build-log.txt.
setlocal
cd /d "%~dp0.."
if not defined MSYS2 set "MSYS2=C:\msys64"
if not exist "%MSYS2%\msys2_shell.cmd" (echo MSYS2 not found in %MSYS2%: install it from https://www.msys2.org, or set MSYS2 to where it is. & pause & exit /b 1)
echo Rebuilding Play RX...
call "%MSYS2%\msys2_shell.cmd" -ucrt64 -defterm -no-start -here -c "mkdir -p build; set -o pipefail; scripts/build-windows.sh --quick 2>&1 | tee build/build-log.txt"
echo.
if errorlevel 1 (echo The build failed: see above, or build\build-log.txt.) else (echo Done: run\PlayRX.exe)
echo Press any key to close.
pause >nul
