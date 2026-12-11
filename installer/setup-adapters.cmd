@echo off
rem Puts the RTL8812BU USB Wi-Fi adapters on the WinUSB driver so Play RX can use them as receivers (they stop working
rem as Wi-Fi), and keeps them on it in every USB port. The work is in setup-adapters.ps1 (see there for why).
rem   setup-adapters.cmd            from the Start menu: asks for administrator rights, shows what it did
rem   setup-adapters.cmd /quiet     from setup (already administrator): exit code 0 adapters ready, 1 none plugged in,
rem                                 2 not administrator, 3 an adapter is not on WinUSB
rem   setup-adapters.cmd /restore   the adapters back to Wi-Fi (Start menu: Play RX - Use adapters as Wi-Fi again)
setlocal
set "QUIET="
set "RESTORE="
for %%a in (%*) do (
  if /i "%%~a"=="/quiet" set "QUIET=1"
  if /i "%%~a"=="/restore" set "RESTORE=1"
)
set "OPTS="
if defined QUIET set "OPTS=-Quiet"
if defined RESTORE set "OPTS=%OPTS% -Restore"

net session >nul 2>&1
if errorlevel 1 (
  if defined QUIET exit /b 2
  echo Asking for administrator rights...
  if defined RESTORE (
    powershell -NoProfile -Command "Start-Process -FilePath '%~f0' -ArgumentList '/restore' -Verb RunAs"
  ) else (
    powershell -NoProfile -Command "Start-Process -FilePath '%~f0' -Verb RunAs"
  )
  exit /b 0
)

rem the 64-bit PowerShell, also when started from the 32-bit installer (Sysnative exists only for 32-bit programs)
set "PS=%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe"
if exist "%SystemRoot%\Sysnative\WindowsPowerShell\v1.0\powershell.exe" set "PS=%SystemRoot%\Sysnative\WindowsPowerShell\v1.0\powershell.exe"
"%PS%" -NoProfile -ExecutionPolicy Bypass -File "%~dp0setup-adapters.ps1" %OPTS%
set RC=%errorlevel%
if not defined QUIET (
  echo.
  pause
)
exit /b %RC%
