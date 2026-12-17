@echo off
rem Builds the Windows installer from this repository as it is: dist\PlayRX-Setup-<version>.exe, and beside it the
rem source package for the same release, dist\playrx-source-<version>.tar.gz (also a quick build
rem into run\, as Rebuild-PlayRX.bat). The installer sets up the adapters' WinUSB driver too; the tool for that
rem (libwdi's wdi-simple) is built the first time (scripts\build-libwdi.sh). Then it offers to install it here.
rem   Build-Installer.bat            build it, then ask whether to install it on this PC
rem   Build-Installer.bat /install   build it and install it (Update-PlayRX.bat runs this)
rem Installing closes Play RX first; Windows asks for permission. Log: build\build-log.txt.
setlocal EnableExtensions
cd /d "%~dp0.."
if not defined MSYS2 set "MSYS2=C:\msys64"
if not exist "%MSYS2%\msys2_shell.cmd" (echo MSYS2 not found in %MSYS2%: install it from https://www.msys2.org, or set MSYS2 to where it is. & pause & exit /b 1)
echo Building Play RX and its installer...
call "%MSYS2%\msys2_shell.cmd" -ucrt64 -defterm -no-start -here -c "mkdir -p build; set -o pipefail; scripts/build-windows.sh --quick --installer 2>&1 | tee build/build-log.txt"
if errorlevel 1 (
  echo.
  echo The build failed: see above, or build\build-log.txt.
  goto end
)
set "SETUP="
for %%f in (dist\PlayRX-Setup-*.exe) do set "SETUP=%%~ff"
if not defined SETUP (
  echo No installer in dist\: see above.
  goto end
)
echo.
echo The installer: %SETUP%
for %%f in (dist\playrx-source-*.tar.gz) do echo The source package: %%~ff
if /i "%~1"=="/install" goto install
choice /c YN /m "Install it on this PC now"
if errorlevel 2 goto end
:install
echo Closing Play RX...
taskkill /im PlayRX.exe >nul 2>&1
taskkill /im PlayRX_sim.exe >nul 2>&1
set /a tries=0
:wait_closed
tasklist /fi "imagename eq PlayRX.exe" 2>nul | find /i "PlayRX.exe" >nul || goto closed
set /a tries+=1
if %tries% geq 8 (
  taskkill /f /im PlayRX.exe >nul 2>&1
  timeout /t 1 /nobreak >nul
  goto closed
)
timeout /t 1 /nobreak >nul
goto wait_closed
:closed
echo Installing: Windows asks for permission...
start "" /wait "%SETUP%" /S
if errorlevel 1 (
  echo The installer did not finish: permission refused?
  goto end
)
echo Installed: Play RX in the Start menu.
:end
if /i not "%~1"=="/install" (
  echo Press any key to close.
  pause >nul
)
exit /b 0
