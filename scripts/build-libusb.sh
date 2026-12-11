#!/usr/bin/env bash
# Windows: libusb with WinUSB RAW_IO on request (patches/libusb-0001-winusb-raw-io.patch, already on the libusb that
# scripts/prepare-source.sh puts in third_party/kepyur/third_party/libusb) into /opt/arx-libusb, where CMake looks
# for it first (ARX_LIBUSB_DIR). Without it Play RX still builds, but 40 MS/s does not stream. scripts/build-windows.sh
# runs this; it builds again only when that libusb source changed (--force: always).
# Autotools cannot work in a path with spaces, so it builds from a copy in a temporary folder.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
SRC="$ROOT/third_party/kepyur/third_party/libusb"
OUT=/opt/arx-libusb
[ -f "$SRC/configure.ac" ] || { echo "no libusb source in $SRC: run scripts/prepare-source.sh first" >&2; exit 1; }
grep -q "LIBUSB_WINUSB_RAW_IO" "$SRC/libusb/os/windows_winusb.c" ||
  { echo "$SRC is not Play RX's libusb (no WinUSB RAW_IO): run scripts/prepare-source.sh" >&2; exit 1; }
# which source the build in $OUT came from
ID=$(cat "$SRC/configure.ac" "$SRC/libusb/os/windows_winusb.c" "$SRC/libusb/os/windows_winusb.h" | md5sum | cut -c1-12)
if [ "${1:-}" != "--force" ] && [ -f "$OUT/lib/pkgconfig/libusb-1.0.pc" ] && [ "$(cat "$OUT/.playrx-source" 2>/dev/null)" = "$ID" ]; then
  echo "already built ($OUT)"
  exit 0
fi
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
cp -r "$SRC" "$W/libusb"
cd "$W/libusb"
{ ./bootstrap.sh && ./configure --prefix="$OUT" --disable-static --enable-shared && make -j"$(nproc)" && make install; } \
  > "$W/build.log" 2>&1 || { tail -30 "$W/build.log"; echo "building libusb failed" >&2; exit 1; }
echo "$ID" > "$OUT/.playrx-source"
echo "libusb built in $OUT"
