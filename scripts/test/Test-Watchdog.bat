@echo off
rem The watchdog with the real Play RX (run\PlayRX.exe from scripts\Build-PlayRX.bat): Play RX starts, and 30 s later
rem it crashes, freezes or throws on purpose. It must come back by itself within a few seconds (a freeze: 10 s after
rem it froze), in front, with its windows where they were (open the low latency window first to see that too).
rem log.txt in %APPDATA%\Play RX says "watchdog: started again: ..." and why. A Play RX already running is closed first.
rem (Run-Tests.bat checks the same without the app, as the automatic test playrx_watchdog.)
setlocal
cd /d "%~dp0..\.."
if not exist run\PlayRX.exe (echo No run\PlayRX.exe yet: run scripts\Build-PlayRX.bat first. & pause & exit /b 1)
echo   1  a crash
echo   2  a freeze
echo   3  an exception nothing catches
choice /c 123 /m "Which test"
if errorlevel 3 (set "PLAYRX_TEST_THROW_S=30" & goto start)
if errorlevel 2 (set "PLAYRX_TEST_HANG_S=30" & goto start)
set "PLAYRX_TEST_CRASH_S=30"
:start
taskkill /im PlayRX.exe >nul 2>&1
timeout /t 2 /nobreak >nul
start "" "%CD%\run\PlayRX.exe"
echo Play RX started: in 30 s it goes wrong on purpose, then it should come back by itself.
echo (Only this start has the test switch: the restarted Play RX runs normally.)
pause
