#!/bin/bash
# The 8812BU stream's bank loop (wifi-sdr src/stream88xx.cpp, with Play RX's patches on) fed by a fake chip: late
# banks, lost trailers, short and overwritten banks, the chip's skips, refused and timed-out gain transfers. Each
# case checks how many banks reach the caller and whether the run ends. No adapter needed; Linux or MSYS2.
#   tests/stream_bench/run.sh <wifi-sdr dir with the patches on>   (e.g. third_party/kepyur/third_party/wifi-sdr)
# The files here stand in for session.h, bulkin88xx.h and the on-chip program (stream8822b.h); stubs.cpp for the
# registers, the LA, the CPU and the C2H path. stream88xx.cpp and .h are copied in (line ends made LF).
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
W=$(cd "${1:?wifi-sdr dir}" && pwd)
T=$(mktemp -d)
cp "$HERE"/{session.h,stream8822b.h,bulkin88xx.h,stubs.cpp,test.cpp} "$T/"
tr -d '\r' < "$W/src/stream88xx.cpp" > "$T/stream88xx.cpp"
tr -d '\r' < "$W/src/stream88xx.h" > "$T/stream88xx.h"
g++ -std=c++17 -O1 -Wall -Wextra -I"$T" -I"$W/src" $(pkg-config --cflags libusb-1.0) "$T"/stream88xx.cpp "$T"/stubs.cpp \
  "$T"/test.cpp $(pkg-config --libs libusb-1.0) -lpthread -o "$T/stream_bench"
"$T/stream_bench" 2>/dev/null
