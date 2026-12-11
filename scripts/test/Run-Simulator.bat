@echo off
rem Play RX with simulated adapters and transmitters (run\PlayRX_sim.exe): the whole app, no hardware needed. The
rem first time it makes three test transmitters in rec\ (run\gen_testsignal.exe: colour bars and a moving box on
rem R1 5658, R3 5732 and F4 5800 MHz; about 80 MB each; rec\ is not part of the repository). Its log: log.sim.txt.
rem Options go to the simulator, e.g. Run-Simulator.bat --sim-two-antennas --sim-snr 12
rem Test modes (set before starting it): PLAYRX_SIM_DEAF=S (both antennas go deaf S seconds in, until the radio is
rem reprogrammed; with PLAYRX_SIM_DEAF_STUBBORN=1 only reopening ends it), PLAYRX_SIM_DCF=0 (no DC filter),
rem PLAYRX_SIM_20=fold or avg (20 MS/s without the 20 MHz filter, or averaged).
setlocal
cd /d "%~dp0..\.."
if not exist run\PlayRX_sim.exe (echo No run\PlayRX_sim.exe yet: run scripts\Build-PlayRX.bat first. & pause & exit /b 1)
if exist rec\sim_*.cs16 goto start
echo Making the test transmitters in rec\ - the first time only...
if not exist rec mkdir rec
run\gen_testsignal.exe rec\sim_R1 --mhz 5658 --label R1 --frames 15 || goto failed
run\gen_testsignal.exe rec\sim_R3 --mhz 5732 --label R3 --frames 15 || goto failed
run\gen_testsignal.exe rec\sim_F4 --mhz 5800 --label F4 --frames 15 || goto failed
:start
start "" /d "%CD%" "%CD%\run\PlayRX_sim.exe" %*
exit /b 0
:failed
echo Making the test transmitters failed: see above.
pause
exit /b 1
