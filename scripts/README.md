# scripts/

Everything that builds, installs, updates and tests Play RX, from a clone of this repository. How to use them:
[README.md, Build from source](../README.md#build-from-source). What they make is never committed (`.gitignore`):
`build/`, `run/`, `dist/`, `diag/`, `rec/`.

## Build, install, update

| Script | System | What it does |
|---|---|---|
| `Build-PlayRX.bat` | Windows | The first build, and now and then: MSYS2 updated, then `build-windows.sh` → `run\PlayRX.exe` |
| `Rebuild-PlayRX.bat` | Windows | After changing the code: `build-windows.sh --quick` (only what changed) → `run\` |
| `Update-PlayRX.bat` | Windows | `git pull`, then as Rebuild; offers to update an installed Play RX too |
| `Build-Installer.bat` | Windows | `build-windows.sh --quick --installer` → `dist\PlayRX-Setup-<version>.exe` and `dist\playrx-source-<version>.tar.gz`, then offers to install it (`/install`: without asking) |
| `build-windows.sh` | Windows (MSYS2 UCRT64) | The Windows build the .bat files run: toolchain, source, libusb, cmake + ninja, tests, `run\`; `--installer` |
| `setup-msys2.sh` | Windows | The MSYS2 packages the build needs (`--mipsel`: also binutils to assemble the adapter's on-chip programs) |
| `build-libusb.sh` | Windows | libusb with WinUSB RAW_IO (for 40 MS/s) into `/opt/arx-libusb`, when its source changed |
| `build-libwdi.sh` | Windows | The installer's driver tool (libwdi's wdi-simple), with what it needs fetched into `build/` |
| `package.sh` | Windows | The installer (NSIS), from the build in `build/` |
| `install-linux.sh` | Linux | Packages, build, install to `/opt/play-rx` (a Pi: a service); run again to update. `--sim`, `--service`, `--no-service` |
| `uninstall-linux.sh` | Linux | Removes it again (installed as `/opt/play-rx/uninstall.sh`) |
| `build-mac.sh` | macOS | Homebrew packages, build, `dist/PlayRX-<version>-mac.dmg`; `--install`, `--sim` |
| `prepare-source.sh` | all | kepyur at the commit this repository records with `patches/`, and the radio libraries (wifi-sdr, devourer, libusb) with Play RX's patches; every build script runs it first, safe to run again |
| `make-source.sh` | all | A release's source package, `dist/playrx-source-<version>.tar.gz` (builds without git), of what is committed; `Build-Installer.bat` runs it |
| `build-fw.sh` | Linux, MSYS2 | The adapter's on-chip programs, `fw/prebuilt-fw`, from wifi-sdr's source (after moving wifi-sdr; needs mipsel binutils) |

## test/

| Script | System | What it does |
|---|---|---|
| `Run-Tests.bat`, `run-tests.sh` | all | Builds and runs every automated test (`tests/`, `ctest -L playrx`); `--all`: kepyur's own too |
| `Run-Simulator.bat`, `run-simulator.sh` | all | Play RX with simulated adapters and transmitters; makes the test transmitters in `rec/` the first time |
| `Test-Watchdog.bat` | Windows | The real Play RX crashes, freezes or throws on purpose; it must come back by itself |
| `Run-PlayRX-With.bat` | Windows | `run\PlayRX.exe` with radio settings that are not in the app (`WSDR_URB_DEPTH=256` ...) |
| `Collect-Diagnostics.bat` + `collect-diagnostics.ps1`, `collect-diagnostics.sh` | all | A zip / archive for a bug report in `diag/`: logs and settings (passwords, keys and addresses taken out), the adapters' driver and USB speed, crashes, the PC |
| `lib.sh` | all | Shared by the .sh scripts here: which build folder, and configuring one |
