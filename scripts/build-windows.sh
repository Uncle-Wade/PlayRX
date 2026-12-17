#!/usr/bin/env bash
# Builds Play RX on Windows from a clone of this repository, in an MSYS2 UCRT64 shell. The .bat files beside this
# run it; double-click one of them:
#   Build-PlayRX.bat      the first build (and now and then): MSYS2 updated, then everything
#   Rebuild-PlayRX.bat    --quick: after changing the code, only what changed is compiled
#   Update-PlayRX.bat     the latest from GitHub (git pull), then --quick
#   Build-Installer.bat   --quick --installer: also dist\PlayRX-Setup-<version>.exe and dist\playrx-source-<version>.tar.gz
# Result: run\PlayRX.exe at the top of the repository, with all it needs beside it (PlayRX_sim.exe, gen_testsignal.exe,
# the web UI, the DLLs). run\, build\ and dist\ are made here and never committed (.gitignore). Steps:
#  1. the toolchain (scripts/setup-msys2.sh; --quick skips it once there is a build)
#  2. the source: kepyur at the commit this repository records with patches/, and wifi-sdr, devourer and libusb
#     with Play RX's patches (scripts/prepare-source.sh)
#  3. libusb with WinUSB RAW_IO, for 40 MS/s (scripts/build-libusb.sh: once, and when its source changes)
#  4. cmake + ninja, then Play RX's tests (the quick ones; scripts\test\Run-Tests.bat runs them all). A build whose
#     tests fail stops here and run\ is left as it was.
#  5. run\: a Play RX (or its simulator) running from there is closed first (asked, then made to after 5 s)
#  6. --installer: the WinUSB driver tool for it (scripts/build-libwdi.sh, once), the installer (scripts/package.sh) and
#     the source package that goes with it in a release (scripts/make-source.sh)
set -euo pipefail
QUICK=0
INSTALLER=0
for a in "$@"; do
  case $a in
    --quick) QUICK=1 ;;
    --installer) INSTALLER=1 ;;
    *) echo "unknown option: $a (use --quick and/or --installer)" >&2; exit 2 ;;
  esac
done
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
step() { echo; echo "=== $* ==="; }
die() { echo; echo "BUILD FAILED: $*"; exit 1; }
[ "${MSYSTEM:-}" = UCRT64 ] || die "run this in an MSYS2 UCRT64 shell (or double-click scripts\\Build-PlayRX.bat)"
case "$ROOT" in *" "*) echo "WARNING: the path has a space in it; if the build fails, clone into a folder without one" ;; esac

step "1/5 toolchain"
if [ $QUICK = 1 ] && [ -f build/build.ninja ]; then echo "skipped (--quick)"; else scripts/setup-msys2.sh; fi

step "2/5 source: kepyur and its patches, wifi-sdr, devourer, libusb (scripts/prepare-source.sh)"
scripts/prepare-source.sh || die "getting the source ready (above)"

step "3/5 libusb with WinUSB RAW_IO, for 40 MS/s (scripts/build-libusb.sh)"
scripts/build-libusb.sh || die "libusb (above)"

step "4/5 build and test"
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DARX_LIBUSB_DIR="$(cygpath -m /opt/arx-libusb)" || die "cmake"
# PlayLeagueCam.dll: the virtual cameras (the name is historical). PlayRX_sim.exe: the whole app with simulated adapters
# and transmitters; gen_testsignal.exe makes its transmitters.
cmake --build build --target PlayRX PlayLeagueCam PlayRX_sim gen_testsignal playrx_tests || die "compiling (above)"
ctest --test-dir build -L playrx -LE slow --output-on-failure || die "Play RX's tests (above): run\\ was left as it was"

step "5/5 run\\"
RUN="$ROOT/run"
# Play RX or its simulator, started from run\: their Windows process ids. MSYS2's own ps -W lists every Windows
# process with its full path (status, pid, ppid, pgid, winpid, ..., path); no PowerShell, which can hang when an
# MSYS2 script starts it
run_pids() {
  ps -W 2>/dev/null | RUNW=$(cygpath -w "$RUN") RUNU=$(cygpath -u "$RUN") awk '
    BEGIN { w = tolower(ENVIRON["RUNW"]); u = tolower(ENVIRON["RUNU"]) }
    { l = tolower($0)
      if (index(l, w "\\playrx.exe") || index(l, w "\\playrx_sim.exe") ||
          index(l, u "/playrx.exe") || index(l, u "/playrx_sim.exe")) { split(substr($0, 2), f, " "); print f[4] } }'
}
pids=$(run_pids)
if [ -n "$pids" ]; then
  echo "closing the Play RX running from run\\"
  for p in $pids; do taskkill //PID "$p" >/dev/null 2>&1 || true; done
  for i in $(seq 1 50); do [ -z "$(run_pids)" ] && break; sleep 0.1; done
  for p in $(run_pids); do taskkill //F //PID "$p" >/dev/null 2>&1 || true; done
  sleep 1
fi
mkdir -p "$RUN/web"
cp build/PlayRX.exe build/PlayRX_sim.exe build/gen_testsignal.exe "$RUN/" ||
  die "could not copy into run\\: close the Play RX running from there, then run this again"
cp -r web/. "$RUN/web/"
for f in build/*.dll; do cp "$f" "$RUN/"; done
# the DLLs from MSYS2 (and the patched libusb) the programs need
for exe in build/PlayRX.exe build/PlayRX_sim.exe build/gen_testsignal.exe; do
  ldd "$exe" | awk '/ucrt64|arx-libusb/ {print $3}'
done | sort -u | while read -r dll; do cp -u "$dll" "$RUN/"; done
echo "BUILD OK: $(cygpath -w "$RUN/PlayRX.exe")"

if [ $INSTALLER = 1 ]; then
  step "installer"
  if [ ! -f build/wdi/wdi-simple.exe ]; then
    echo "the WinUSB driver tool, for the installer's driver step (scripts/build-libwdi.sh, once)"
    scripts/build-libwdi.sh || echo "WARNING: no driver tool (above): this installer will not set up the adapters' WinUSB driver
         (use Zadig for that, or fix the step above and build the installer again)"
  fi
  rm -f dist/PlayRX-Setup-*.exe
  scripts/package.sh || die "the installer (above)"
  echo "INSTALLER OK: $(cygpath -w "$(ls dist/PlayRX-Setup-*.exe)")"

  step "source package"
  rm -f dist/playrx-source-*.tar.gz
  if scripts/make-source.sh; then
    echo "SOURCE OK: $(cygpath -w "$(ls dist/playrx-source-*.tar.gz)")"
  else
    rm -f dist/playrx-source-*.tar.gz
    echo "WARNING: no source package (above). The installer is fine; a release needs both"
  fi
fi
