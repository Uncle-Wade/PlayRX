@echo off
rem Builds Play RX from this repository into run\PlayRX.exe (run\ at the top of the repository; it is not part of
rem the repository, nor are build\ and dist\). Use it for the first build, and now and then: MSYS2 is updated first,
rem then scripts\build-windows.sh does the rest (toolchain, source, libusb, build, tests, run\).
rem After that: Rebuild-PlayRX.bat (your own changes), Update-PlayRX.bat (the latest from GitHub),
rem Build-Installer.bat (dist\PlayRX-Setup-<version>.exe). Needs MSYS2 (https://www.msys2.org) in C:\msys64, or
rem MSYS2 set to where it is. Log: build\build-log.txt.
setlocal
cd /d "%~dp0.."
if not defined MSYS2 set "MSYS2=C:\msys64"
if not exist "%MSYS2%\msys2_shell.cmd" (echo MSYS2 not found in %MSYS2%: install it from https://www.msys2.org, or set MSYS2 to where it is. & pause & exit /b 1)
echo Updating MSYS2 (twice: the first pass may update MSYS2 itself)...
call "%MSYS2%\msys2_shell.cmd" -ucrt64 -defterm -no-start -here -c "pacman -Syu --noconfirm"
call "%MSYS2%\msys2_shell.cmd" -ucrt64 -defterm -no-start -here -c "pacman -Syu --noconfirm"
echo Building Play RX...
call "%MSYS2%\msys2_shell.cmd" -ucrt64 -defterm -no-start -here -c "mkdir -p build; set -o pipefail; scripts/build-windows.sh 2>&1 | tee build/build-log.txt"
echo.
if errorlevel 1 (echo The build failed: see above, or build\build-log.txt.) else (echo Done: run\PlayRX.exe)
echo Press any key to close.
pause >nul
