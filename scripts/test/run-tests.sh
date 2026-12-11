#!/usr/bin/env bash
# Builds and runs all of Play RX's automated tests; no adapter or transmitter needed. Windows (in MSYS2 UCRT64, or
# double-click scripts\test\Run-Tests.bat), Linux and macOS.
#   scripts/test/run-tests.sh                  Play RX's tests (label playrx), the slow ones too
#   scripts/test/run-tests.sh --all            also kepyur's own tests (label kp; builds all of kepyur's targets)
#   scripts/test/run-tests.sh --build-dir DIR  in that build folder (default: the one the build scripts use)
# The tests (tests/, CMakeLists.txt):
#   playrx_combine        the two-antenna combiner
#   playrx_dc_restore     undoing the adapter's DC filter (fpvDROID's tests)
#   playrx_stderr_log     radio-log.txt's stamped lines: on Windows for real, elsewhere the line splitting
#   playrx_stream_bench   the 8812BU stream's bank loop (wifi-sdr with Play RX's patches) against a fake chip: late,
#                         lost, short and overwritten banks, the chip's skips, refused gain transfers, 20 and 40 MS/s
#   playrx_watchdog       (Windows, ~20 s) copies crash, freeze and throw; each must be started again
# The build scripts run all but the slow one (playrx_watchdog) on every build.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
cd "$ROOT"
ALL=0
B=""
while [ $# -gt 0 ]; do
  case $1 in
    --all) ALL=1 ;;
    --build-dir) B=${2:?--build-dir needs a folder}; shift ;;
    *) echo "unknown option: $1 (use --all and/or --build-dir DIR)" >&2; exit 2 ;;
  esac
  shift
done

. scripts/test/lib.sh
[ -n "$B" ] && BUILD=$B
ensure_build

echo "== building the tests ($BUILD)"
if [ $ALL = 1 ]; then cmake --build "$BUILD"; else cmake --build "$BUILD" --target playrx_tests; fi
echo "== running them"
if [ $ALL = 1 ]; then
  ctest --test-dir "$BUILD" --output-on-failure
else
  ctest --test-dir "$BUILD" -L playrx --output-on-failure
fi
echo
echo "TESTS OK"
