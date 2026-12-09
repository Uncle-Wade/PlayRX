@echo off
rem Quick rebuild of Play RX after a first scripts\Build-PlayRX.bat: no MSYS2 update, no toolchain step, only what
rem changed is compiled (scripts\build-windows.sh --quick). Result: build\run\PlayRX.exe (build\run-new while
rem build\run's is running). Log: build\build-log.txt.
cd /d "%~dp0.."
if not exist C:\msys64\msys2_shell.cmd (echo MSYS2 not found in C:\msys64: install it from https://www.msys2.org & pause & exit /b 1)
if not exist build\build.ninja (echo No build here yet: run scripts\Build-PlayRX.bat once first. & pause & exit /b 1)
echo Rebuilding Play RX...
call C:\msys64\msys2_shell.cmd -ucrt64 -defterm -no-start -here -c "scripts/build-windows.sh --quick 2>&1 | tee build/build-log.txt"
echo.
echo Finished (build\build-log.txt). Press any key to close.
pause >nul
