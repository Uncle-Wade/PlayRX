@echo off
rem One zip with what helps find out why Play RX misbehaved on this PC, to attach to a bug report:
rem diag\PlayRX-diagnostics-<date>-<time>.zip (diag\ is not part of the repository). Play RX's logs and settings
rem (passwords, keys and addresses taken out), the adapters' driver and USB speed, Play RX's crashes in Windows' event
rem log, the PC and its load. Nothing is sent anywhere. Details: collect-diagnostics.ps1.
setlocal
cd /d "%~dp0..\.."
echo Collecting (about 15 s)...
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0collect-diagnostics.ps1"
echo.
pause
