#!/usr/bin/env bash
# Build Play RX on Windows in one go, from a clone of this repository, in an MSYS2 UCRT64 shell (or double-click
# scripts\Build-PlayRX.bat, which runs this). Result: build\run\PlayRX.exe with what it needs beside it (no
# installer). Safe to run again: steps already done are skipped.
#  1. the toolchain (scripts/setup-msys2.sh)
#  2. kepyur at the commit this repository records, with patches/kepyur-00*.patch
#  3. wifi-sdr, devourer and libusb as Play RX builds them: wifi-sdr 9433c1f with Play RX's patches. That commit is
#     not on wifi-sdr's public branches, so they are taken from Play RX's last release source package
#     (playrx-source-<version>.tar.gz, from the GitHub release, kept in build\), where they are in place, patched
#  4. libusb with WinUSB RAW_IO into /opt/arx-libusb (once)
#  5. cmake + ninja: PlayRX.exe, PlayRX_sim.exe (the whole app with simulated adapters and transmitters),
#     gen_testsignal.exe (its test transmitters) and Play RX's tests (run: a build whose tests fail says so)
# --quick (scripts\Rebuild-PlayRX.bat): after a first full build, skips the toolchain (pacman): only what changed is
# compiled, in about a minute.
set -euo pipefail
QUICK=0
[ "${1:-}" = "--quick" ] && QUICK=1
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
REL=0.9.3.43  # the release whose source package carries the radio libraries
K=third_party/kepyur
step() { echo; echo "=== $* ==="; }

step "1/6 toolchain"
if [ $QUICK = 1 ] && [ -f build/build.ninja ]; then echo "skipped (--quick)"; else scripts/setup-msys2.sh; fi

step "2/6 kepyur and its patches"
git submodule update --init "$K"
PATCHES=(patches/kepyur-00*.patch)
# how many of them are in already: none on a clean tree; else the last one that comes off again (a pull can bring
# new ones: those go on top)
DONE=-1
if git -C "$K" diff --quiet -- native && [ -z "$(git -C "$K" status --porcelain -- native)" ]; then
  DONE=0
else
  for ((j = ${#PATCHES[@]}; j >= 1; j--)); do
    if git -C "$K" apply --reverse --check "../../${PATCHES[j-1]}" 2>/dev/null; then DONE=$j; break; fi
  done
fi
if [ "$DONE" -lt 0 ]; then
  echo "third_party/kepyur has changes that are not these patches:"
  echo "  git -C third_party/kepyur checkout -- native && git -C third_party/kepyur clean -fd -- native, then run this again"
  exit 1
fi
for ((j = DONE; j < ${#PATCHES[@]}; j++)); do echo "  ${PATCHES[j]}"; git -C "$K" apply "../../${PATCHES[j]}"; done
[ "$DONE" -eq ${#PATCHES[@]} ] && echo "in place"

step "3/6 wifi-sdr, devourer, libusb (from the $REL release source package)"
if grep -qs "set_usb3_recovery" "$K/third_party/wifi-sdr/src/receiver.h" && [ -f "$K/third_party/libusb/configure.ac" ]; then
  echo "in place"
else
  mkdir -p build
  TGZ="build/playrx-source-$REL.tar.gz"
  [ -s "$TGZ" ] || curl -fL -o "$TGZ" "https://github.com/scerstt/PlayRX/releases/download/v$REL/playrx-source-$REL.tar.gz"
  rm -rf "$K/third_party/wifi-sdr" "$K/third_party/libusb"
  mkdir -p "$K/third_party"
  tar xmzf "$TGZ" -C "$K/third_party" --strip-components=4 \
    "playrx-source-$REL/third_party/kepyur/third_party/wifi-sdr" "playrx-source-$REL/third_party/kepyur/third_party/libusb"
  grep -q "set_usb3_recovery" "$K/third_party/wifi-sdr/src/receiver.h"
  echo "taken from $TGZ"
fi
# Play RX's wifi-sdr patches newer than that release package (wifi-sdr-0004 on), in order, each once: a patch put on
# is written down in wifi-sdr/.playrx-patches. (A tree from before that list: a patch that comes off cleanly,
# patch -R --dry-run, counts as on. Later patches may change the same lines, so the list is what counts after.) The
# package was made on Windows: its text files may have Windows line ends (CR LF), so a patch is given them too.
W="$K/third_party/wifi-sdr"
L="$W/.playrx-patches"
if grep -q $'\r' "$W/src/receiver.h"; then crlf() { sed 's/$/\r/' "$1"; }; opt=--binary; else crlf() { cat "$1"; }; opt=; fi
for p in patches/wifi-sdr-000[4-9]*.patch patches/wifi-sdr-00[1-9]*.patch; do
  [ -f "$p" ] || continue
  n=$(basename "$p")
  grep -qxF "$n" "$L" 2>/dev/null && continue
  if [ ! -f "$L.started" ] && crlf "$p" | (cd "$W" && patch -p1 $opt -R --dry-run -s -f >/dev/null 2>&1); then
    echo "$n" >> "$L"
    continue
  fi
  echo "  $p"
  crlf "$p" | (cd "$W" && patch -p1 $opt --forward --no-backup-if-mismatch)
  echo "$n" >> "$L"
  touch "$L.started"
done

step "4/6 libusb with WinUSB RAW_IO (for 40 MS/s)"
OUT=/opt/arx-libusb
if [ -f $OUT/lib/pkgconfig/libusb-1.0.pc ]; then echo "already built"; else
  W=$(mktemp -d)
  cp -r "$K/third_party/libusb" "$W/libusb"
  (cd "$W/libusb" && ./bootstrap.sh >/dev/null 2>&1 && ./configure --prefix=$OUT --disable-static --enable-shared >/dev/null \
     && make -j"$(nproc)" >/dev/null && make install >/dev/null)
  rm -rf "$W"
  echo "libusb built in $OUT"
fi

step "5/6 build"
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --target PlayRX PlayLeagueCam PlayRX_sim gen_testsignal combine_tests  # (PlayLeagueCam.dll: the virtual cameras)
ctest --test-dir build -L playrx --output-on-failure

step "6/6 ready-to-run folder"
RUN=build/run
# Play RX (or its simulator) open: closed first, so the new build goes in build\run (asked to close, then made to
# after 5 s)
running() { tasklist //FI "IMAGENAME eq $1" //NH 2>/dev/null | grep -qi "$1"; }
for exe in PlayRX.exe PlayRX_sim.exe; do
  running "$exe" || continue
  echo "closing $exe"
  taskkill //IM "$exe" >/dev/null 2>&1 || true
  for i in $(seq 1 50); do running "$exe" || break; sleep 0.1; done
  running "$exe" && { taskkill //F //IM "$exe" >/dev/null 2>&1 || true; sleep 1; }
done
mkdir -p "$RUN/web"
cp build/PlayRX.exe "$RUN/"
cp build/PlayRX_sim.exe build/gen_testsignal.exe "$RUN/"
cp -r web/. "$RUN/web/"
for f in build/*.dll; do [ -f "$f" ] && cp "$f" "$RUN/"; done
ldd build/PlayRX.exe | awk '/ucrt64|arx-libusb/ {print $3}' | while read -r dll; do cp -u "$dll" "$RUN/"; done
echo
echo "BUILD OK: $(cygpath -w "$ROOT/$RUN/PlayRX.exe")"
