#!/usr/bin/env bash
# Assembles the adapter's on-chip programs (wifi-sdr's src/fw/*.S, MIPS16e2) into fw/prebuilt-fw, which every build
# takes them from (fw/mips-stub.sh), and writes down in fw/prebuilt-fw/SOURCES which source each one is of. Run it
# after moving wifi-sdr to another commit; a build with a program older than its source stops and says so. (Play RX up
# to 0.9.5.3 shipped the stream program of November with the host code of December: the chip's own recovery from the
# USB 3 stall, its skipping of late banks and the packets' time stamps were in the source and never ran.)
# Needs mipsel binutils: apt install binutils-mipsel-linux-gnu, or scripts/setup-msys2.sh --mipsel (MSYS2).
set -euo pipefail
cd "$(dirname "$0")/.."
W=third_party/kepyur/third_party/wifi-sdr
[ -f "$W/CMakeLists.txt" ] || { echo "no wifi-sdr: run scripts/prepare-source.sh first" >&2; exit 1; }
P=mipsel-linux-gnu-
command -v ${P}as >/dev/null || P=/opt/mipsel/bin/mipsel-linux-gnu-
command -v ${P}as >/dev/null || { echo "mipsel binutils are missing (see the top of this script)" >&2; exit 1; }
OUT=fw/prebuilt-fw
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
rm -f "$OUT"/*.bin
: > "$T/SOURCES"
# the programs wifi-sdr's CMake builds: its foreach(fw ...) lists
for n in $(sed -n 's/^foreach(fw \(.*\))$/\1/p' "$W/CMakeLists.txt"); do
  case $n in *8822c) a=0x8003003c ;; *) a=0x80000230 ;; esac  # (as wifi-sdr's CMake links them)
  ${P}as -EL -march=mips32r2 -mips16 -mmips16e2 "$W/src/fw/$n.S" -o "$T/$n.o"
  ${P}ld -EL -Ttext=$a -e _start -o "$T/$n.elf" "$T/$n.o"
  ${P}objcopy -O binary -j .text "$T/$n.elf" "$OUT/$n.bin"
  chmod 644 "$OUT/$n.bin"
  echo "$n $(tr -d '\r' < "$W/src/fw/$n.S" | cksum)" >> "$T/SOURCES"
done
cp "$T/SOURCES" "$OUT/SOURCES"
echo "$(wc -l < "$OUT/SOURCES") programs in $OUT"
