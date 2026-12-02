#!/usr/bin/env bash
# Builds Play RX from this checkout (with the decoder patches in patches/), in an MSYS2 UCRT64 shell.
# Run by Build-PlayRX.bat. Uses Play RX's release source package for the libraries (with Play RX's own patches
# already in place), this checkout's Play RX code (src, web), and our decoder patches from ../patches. Result: run\PlayRX.exe next to this script (no installer needed).
set -euo pipefail
VER=0.9.3.03
HERE=$(cd "$(dirname "$0")" && pwd)
step() { echo; echo "=== $* ==="; }

step "1/6 compiler and tools (pacman)"
pacman -S --needed --noconfirm git make vim diffutils patch autoconf automake libtool \
  mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-cmake mingw-w64-ucrt-x86_64-ninja \
  mingw-w64-ucrt-x86_64-pkgconf mingw-w64-ucrt-x86_64-libusb mingw-w64-ucrt-x86_64-webview \
  mingw-w64-ucrt-x86_64-libjpeg-turbo

step "2/6 Play RX $VER source package"
TGZ="$HERE/playrx-source-$VER.tar.gz"
[ -s "$TGZ" ] || curl -fL -o "$TGZ" "https://github.com/scerstt/PlayRX/releases/download/v$VER/playrx-source-$VER.tar.gz"
SRC="$HERE/playrx-$VER"
rm -rf "$SRC"
mkdir -p "$SRC"
tar xzf "$TGZ" -C "$SRC" --strip-components=1
cd "$SRC"

if [ -d "$HERE/../src" ] && [ -f "$HERE/../CMakeLists.txt" ]; then  # run from a clone of the fork: its own code
  cp -r "$HERE/../src/." src/
  cp -r "$HERE/../web/." web/
  cp "$HERE/../CMakeLists.txt" "$HERE/../VERSION" .
  echo "Play RX code from this checkout ($(cd "$HERE/.." && git rev-parse --short HEAD 2>/dev/null || echo 'no git'))"
fi

step "3/6 our patches"
K=third_party/kepyur
for p in "$HERE"/../patches/kepyur-0009*.patch "$HERE"/../patches/kepyur-001*.patch; do
  [ -f "$p" ] || continue
  # the package's files have Windows line endings; the patches don't
  files=$(grep -E '^\+\+\+ b/' "$p" | sed 's|^+++ b/||')
  for f in $files; do sed -i 's/\r$//' "$K/$f"; done
  (cd $K && patch -p1 --no-backup-if-mismatch < "$p")
  cp "$p" patches/
done

step "4/6 libusb with WinUSB RAW_IO (for 40 MS/s)"
OUT=/opt/arx-libusb
if [ -f $OUT/lib/pkgconfig/libusb-1.0.pc ]; then echo "already built"; else
  W=$(mktemp -d)
  cp -r $K/third_party/libusb "$W/libusb"
  (cd "$W/libusb" && ./bootstrap.sh >/dev/null 2>&1 && ./configure --prefix=$OUT --disable-static --enable-shared >/dev/null \
     && make -j"$(nproc)" >/dev/null && make install >/dev/null)
  rm -rf "$W"
  echo "libusb built in $OUT"
fi

step "5/6 build"
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release  # (AVX2 / FMA picked at run time: kepyur-0012)
cmake --build build --target PlayRX

step "6/6 ready-to-run folder"
RUN="$HERE/run"
mkdir -p "$RUN/web"
cp build/PlayRX.exe "$RUN/"
cp web/*.html web/*.js web/*.css "$RUN/web/"
for f in build/*.dll; do cp "$f" "$RUN/"; done
ldd build/PlayRX.exe | awk '/ucrt64|arx-libusb/ {print $3}' | while read -r dll; do cp -u "$dll" "$RUN/"; done
echo
echo "BUILD OK: $(cygpath -w "$RUN/PlayRX.exe")"
