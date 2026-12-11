@echo off
rem Updates Play RX: the latest of this branch from GitHub (git pull), then a quick rebuild into run\ (only what
rem changed is compiled). If Play RX is also installed on this PC (Program Files), it offers to update that one too
rem (Build-Installer.bat /install). Your own changes to the code are kept; if they clash with the update, it stops
rem before changing anything and says so. Log: build\build-log.txt.
setlocal EnableExtensions EnableDelayedExpansion
if not defined MSYS2 set "MSYS2=C:\msys64"
rem All of the rest is one block: cmd reads a .bat file as it runs it, and git pull may change this file meanwhile.
(
  cd /d "%~dp0.."
  if not exist "!MSYS2!\msys2_shell.cmd" (
    echo MSYS2 not found in !MSYS2!: install it from https://www.msys2.org, or set MSYS2 to where it is.
    pause
    exit /b 1
  )
  if not exist .git (
    echo This folder is not a git clone, so it cannot be updated: see README.md, Build from source.
    pause
    exit /b 1
  )
  echo Getting the latest Play RX from GitHub...
  call "!MSYS2!\msys2_shell.cmd" -ucrt64 -defterm -no-start -here -c "git pull --ff-only"
  if errorlevel 1 (
    echo.
    echo The update stopped at git pull, see above: nothing was changed.
    echo Your own changes clash with it, or this branch has commits GitHub does not have.
    pause
    exit /b 1
  )
  echo Building Play RX...
  call "!MSYS2!\msys2_shell.cmd" -ucrt64 -defterm -no-start -here -c "mkdir -p build; set -o pipefail; scripts/build-windows.sh --quick 2>&1 | tee build/build-log.txt"
  if errorlevel 1 (
    echo.
    echo The build failed: see above, or build\build-log.txt.
    pause
    exit /b 1
  )
  echo.
  echo Updated: run\PlayRX.exe
  set "INSTALLED="
  reg query "HKLM\Software\Play RX" /v InstallDir /reg:64 >nul 2>&1 && set "INSTALLED=1"
  if defined INSTALLED (
    echo.
    choice /c YN /m "Play RX is also installed on this PC. Update the installed one too"
    if not errorlevel 2 call "%~dp0Build-Installer.bat" /install
  )
  echo Press any key to close.
  pause >nul
  exit /b 0
)
