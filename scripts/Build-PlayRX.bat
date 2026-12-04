@echo off
rem Builds Play RX from this repository (scripts\build-windows.sh) in MSYS2 (C:\msys64): build\run\PlayRX.exe.
cd /d "%~dp0.."
if not exist C:\msys64\msys2_shell.cmd (echo MSYS2 not found in C:\msys64: install it from https://www.msys2.org & pause & exit /b 1)
echo Updating MSYS2...
call C:\msys64\msys2_shell.cmd -ucrt64 -defterm -no-start -here -c "pacman -Syu --noconfirm"
echo Building Play RX...
call C:\msys64\msys2_shell.cmd -ucrt64 -defterm -no-start -here -c "mkdir -p build && scripts/build-windows.sh 2>&1 | tee build/build-log.txt"
echo.
echo Finished (build\build-log.txt). Press any key to close.
pause >nul
