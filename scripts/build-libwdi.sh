#!/usr/bin/env bash
# wdi-simple.exe from libwdi (github.com/pbatard/libwdi, LGPL-3.0, the library behind Zadig): the Windows installer
# uses it to set the WinUSB driver on the RTL8812BU adapters (installer/setup-adapters.cmd). In an MSYS2 UCRT64
# shell; scripts/build-windows.sh --installer (scripts\Build-Installer.bat) runs it the first time. It gets, into build/:
#   build/libwdi-src   libwdi (git clone, the tag below)
#   build/wdk8         Microsoft's "WDK 8 Redistributable Components" (wdfcoinstaller.msi, fwlink 253170), unpacked
#                      with msiexec /a (nothing is installed): libwdi's configure embeds its WinUSB co-installers
# Output: build/wdi/wdi-simple.exe (64-bit only; Windows 10 / 11).
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
SRC="$ROOT/build/libwdi-src"
WDK="$ROOT/build/wdk8/Windows Kits/8.0"
TAG=v1.5.1
die() { echo "build-libwdi: $*" >&2; exit 1; }
mkdir -p "$ROOT/build"
if [ ! -d "$SRC" ]; then
  echo "   libwdi $TAG (git clone)"
  rm -rf "$SRC.part"
  git -c advice.detachedHead=false clone -q --depth 1 --branch "$TAG" https://github.com/pbatard/libwdi.git "$SRC.part" ||
    die "git clone libwdi"
  mv "$SRC.part" "$SRC"
fi
if [ ! -f "$WDK/redist/wdf/x64/winusbcoinstaller2.dll" ]; then
  MSI="$ROOT/build/wdfcoinstaller.msi"
  if [ ! -s "$MSI" ]; then
    echo "   Microsoft's WDK 8 redistributable components (download, 2 MB)"
    curl -fsSL --retry 3 -o "$MSI.part" "https://go.microsoft.com/fwlink/?LinkID=253170" || die "downloading wdfcoinstaller.msi"
    mv "$MSI.part" "$MSI"
  fi
  echo "   unpacking it (msiexec /a: an unpacked copy, nothing is installed)"
  rm -rf "$ROOT/build/wdk8"
  mkdir -p "$ROOT/build/wdk8"
  # (MSYS2 would turn /a and /qn into paths)
  MSYS2_ARG_CONV_EXCL='*' msiexec.exe /a "$(cygpath -w "$MSI")" /qn TARGETDIR="$(cygpath -w "$ROOT/build/wdk8")" ||
    die "msiexec /a wdfcoinstaller.msi"
  [ -f "$WDK/redist/wdf/x64/winusbcoinstaller2.dll" ] || die "wdfcoinstaller.msi did not have redist/wdf/x64/winusbcoinstaller2.dll"
fi

# autotools cannot handle spaces in paths: build in a temporary copy, with the redist beside it
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
cp -r "$SRC" "$W/libwdi"
mkdir -p "$W/wdk"
cp -r "$WDK/redist" "$W/wdk/"
cd "$W/libwdi"
# (autogen.sh carries the author's own paths: bootstrap and configure directly; WinUSB only, 64-bit only)
# (the embedder is a native Windows tool: give it a Windows path, not MSYS's /tmp)
{ ./bootstrap.sh && ./configure --disable-32bit --enable-examples-build --disable-debug --with-wdkdir="$(cygpath -m "$W/wdk")" --with-wdfver=1011; } \
  > "$W/configure.log" 2>&1 || { tail -30 "$W/configure.log"; exit 1; }
make -j"$(nproc)" > "$W/make.log" 2>&1 || { tail -40 "$W/make.log"; exit 1; }
mkdir -p "$ROOT/build/wdi"
exe=$(find . -name 'wdi-simple.exe' -not -path '*/.libs/lt-*' | head -1)
[ -n "$exe" ] || { echo "wdi-simple.exe not built"; tail -20 "$W/make.log"; exit 1; }
cp "$exe" "$ROOT/build/wdi/wdi-simple.exe"
echo "built $ROOT/build/wdi/wdi-simple.exe"
