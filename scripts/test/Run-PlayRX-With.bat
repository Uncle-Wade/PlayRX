@echo off
rem run\PlayRX.exe with radio settings that are not in the app, for trying things out: each NAME=VALUE (or NAME VALUE)
rem is set for this start only (nothing is kept). A Play RX already running is closed first. For example
rem   Run-PlayRX-With.bat WSDR_URB_DEPTH=256 WSDR_GUARD_US=20
rem The radio libraries read (patches\README.md has the story of each):
rem   WSDR_URB_DEPTH=N      bulk-IN transfers kept posted to the adapter (default: 768 at 40 MS/s, 256 below)
rem   WSDR_GUARD_US=N       the wait after the trailer before the next bank, in us (default 20)
rem   WSDR_WEDGE_US=N       the wait before the adapter frees a wedged C2H engine itself, in us (0: never)
rem   WSDR_SKIP=0           the adapter ships late banks too, instead of skipping them on the chip
rem   WSDR_NO_BOGUS=1       leave out the check that drops banks with impossible time stamps (wifi-sdr-0006)
rem   WSDR_FW_TABLE_OFLD=0  tune without the on-chip table offload
rem   LIBUSB_WINUSB_RAW_IO=0  no WinUSB RAW_IO (40 MS/s needs it)
rem   PLAYRX_NO_WATCHDOG=1  no restart after a crash or freeze
rem The radio libraries' own messages, stamped: radio-log.txt in %APPDATA%\Play RX (log.txt is Play RX's).
setlocal
cd /d "%~dp0..\.."
if not exist run\PlayRX.exe (echo No run\PlayRX.exe yet: run scripts\Build-PlayRX.bat first. & pause & exit /b 1)
rem (cmd splits NAME=VALUE at the = itself: the arguments come in pairs)
:next
if "%~1"=="" goto start
if "%~2"=="" (echo %~1 has no value: use NAME=VALUE & pause & exit /b 1)
set "%~1=%~2"
echo %~1=%~2
shift
shift
goto next
:start
taskkill /im PlayRX.exe >nul 2>&1
timeout /t 2 /nobreak >nul
start "" "%CD%\run\PlayRX.exe"
