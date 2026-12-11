#!/usr/bin/env bash
# Play RX with simulated adapters and transmitters: the whole app, no hardware needed. Linux and macOS (Windows:
# scripts\test\Run-Simulator.bat). Builds the simulator if it is not built yet (in the build folder the install and
# build scripts use), makes three test transmitters in rec/ the first time (colour bars and a moving box on R1 5658,
# R3 5732 and F4 5800 MHz; about 80 MB each; rec/ is not part of the repository), then runs it from the top of the
# repository. The UI: its window, or http://localhost:8090/. Ctrl+C stops it. Its log: log.sim.txt in the data folder.
#   scripts/test/run-simulator.sh [the simulator's options, e.g. --sim-two-antennas --sim-snr 12]
# Test modes (environment): PLAYRX_SIM_DEAF=S (both antennas go deaf S seconds in, until the radio is reprogrammed;
# with PLAYRX_SIM_DEAF_STUBBORN=1 only reopening ends it), PLAYRX_SIM_DCF=0 (no DC filter), PLAYRX_SIM_20=fold|avg.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
cd "$ROOT"
. scripts/test/lib.sh
case $OS in
  windows) echo "On Windows: scripts\\test\\Run-Simulator.bat" >&2; exit 1 ;;
  mac) SIM="$BUILD/Play RX Sim.app/Contents/MacOS/Play RX Sim" ;;
  linux) SIM="$BUILD/play-rx-sim" ;;
esac
ensure_build
cmake --build "$BUILD" --target PlayRX_sim gen_testsignal
if ! ls rec/sim_*.cs16 >/dev/null 2>&1; then
  echo "== making the test transmitters in rec/ (the first time only)"
  mkdir -p rec
  "$BUILD/gen_testsignal" rec/sim_R1 --mhz 5658 --label R1 --frames 15
  "$BUILD/gen_testsignal" rec/sim_R3 --mhz 5732 --label R3 --frames 15
  "$BUILD/gen_testsignal" rec/sim_F4 --mhz 5800 --label F4 --frames 15
fi
exec "$SIM" "$@"
