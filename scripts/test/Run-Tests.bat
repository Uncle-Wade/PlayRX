@echo off
rem Builds and runs all of Play RX's automated tests (scripts\test\run-tests.sh), the slow watchdog test too; no
rem adapter or transmitter needed. Run scripts\Build-PlayRX.bat once first. Log: build\test-log.txt.
rem   Run-Tests.bat         Play RX's tests
rem   Run-Tests.bat --all   also kepyur's own tests
setlocal
cd /d "%~dp0..\.."
if not defined MSYS2 set "MSYS2=C:\msys64"
if not exist "%MSYS2%\msys2_shell.cmd" (echo MSYS2 not found in %MSYS2%: install it from https://www.msys2.org, or set MSYS2 to where it is. & pause & exit /b 1)
call "%MSYS2%\msys2_shell.cmd" -ucrt64 -defterm -no-start -here -c "mkdir -p build; set -o pipefail; scripts/test/run-tests.sh %* 2>&1 | tee build/test-log.txt"
echo.
if errorlevel 1 (echo Some tests failed, or they could not be built: see above, or build\test-log.txt.) else (echo All tests passed.)
echo Press any key to close.
pause >nul
