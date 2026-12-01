@echo off
rem Builds Play RX with the ClearView-style patches. Needs MSYS2 in C:\msys64.
cd /d "%~dp0"
if not exist C:\msys64\msys2_shell.cmd (echo MSYS2 not found in C:\msys64 & pause & exit /b 1)
echo Updating MSYS2 (pass 1 of 2)...
call C:\msys64\msys2_shell.cmd -ucrt64 -defterm -no-start -here -c "pacman -Syu --noconfirm 2>&1 | tee update-log.txt"
echo Updating MSYS2 (pass 2 of 2)...
call C:\msys64\msys2_shell.cmd -ucrt64 -defterm -no-start -here -c "pacman -Syu --noconfirm 2>&1 | tee -a update-log.txt"
echo Building Play RX...
call C:\msys64\msys2_shell.cmd -ucrt64 -defterm -no-start -here -c "./build-playrx.sh 2>&1 | tee build-log.txt"
echo.
echo Finished. Press any key to close.
pause >nul
