#!/bin/sh
# Stands in for the mipsel binutils (as, ld, objcopy), which most systems lack. The adapter's on-chip programs come
# prebuilt instead (fw/prebuilt-fw/*.bin, made from wifi-sdr's src/fw/*.S by scripts/build-fw.sh): "objcopy -O binary
# ... X.elf X.bin" copies the prebuilt X.bin; "as" checks that the prebuilt program is of the source it is given
# (fw/prebuilt-fw/SOURCES) and, like "ld", only makes its output file so the build's steps line up. wifi-sdr's CMake
# then turns X.bin into X.h with xxd as usual.
here=$(cd "$(dirname "$0")" && pwd)
out=""
src=""
prev=""
binary=0
for a in "$@"; do
  [ "$prev" = "-o" ] && out="$a"
  [ "$prev" = "-O" ] && [ "$a" = "binary" ] && binary=1
  case "$a" in *.S) src="$a" ;; esac
  prev="$a"
done
if [ -n "$src" ]; then
  name=$(basename "$src" .S)
  want=$(tr -d '\r' < "$src" | cksum)
  have=$(tr -d '\r' < "$here/prebuilt-fw/SOURCES" | sed -n "s/^$name //p")
  if [ "$want" != "$have" ]; then
    echo "mips-stub: fw/prebuilt-fw/$name.bin is not of this source ($src): run scripts/build-fw.sh" >&2
    exit 1
  fi
fi
if [ "$binary" = 1 ]; then
  for last in "$@"; do :; done  # objcopy's last argument: the .bin to write
  name=$(basename "$last")
  if [ ! -f "$here/prebuilt-fw/$name" ]; then
    echo "mips-stub: no prebuilt $name in $here/prebuilt-fw: run scripts/build-fw.sh" >&2
    exit 1
  fi
  cp "$here/prebuilt-fw/$name" "$last"
  exit 0
fi
[ -n "$out" ] && : > "$out"
exit 0
