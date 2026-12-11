# Shared by the scripts in scripts/test (sourced, not run): the build folder the build scripts use on this system,
# and one made there when there is none yet.
#   OS        windows, linux or mac
#   BUILD     build (Windows: scripts/build-windows.sh), build/linux (scripts/install-linux.sh),
#             build/mac.noindex (scripts/build-mac.sh)
#   ensure_build: the source made ready (scripts/prepare-source.sh) and BUILD configured if it is not yet
case "$(uname -s)" in
  MINGW* | MSYS* | CYGWIN*) OS=windows; BUILD=build ;;
  Darwin) OS=mac; BUILD=build/mac.noindex ;;
  *) OS=linux; BUILD=build/linux ;;
esac

ensure_build() {
  if [ ! -f "$BUILD/CMakeCache.txt" ] && [ $OS = windows ]; then
    echo "No build in $BUILD yet: run scripts\\Build-PlayRX.bat first (it gets the toolchain, the source and libusb)." >&2
    return 1
  fi
  # the source may have moved on since the last build (a pull): kepyur's and the radio libraries' patches first
  bash scripts/prepare-source.sh
  [ -f "$BUILD/CMakeCache.txt" ] && return 0
  echo "== no build in $BUILD yet: configuring one"
  if [ $OS = linux ]; then
    cmake -S . -B "$BUILD" -G Ninja -DCMAKE_BUILD_TYPE=Release -DARX_LINUX_WINDOW=OFF
  else
    cmake -S . -B "$BUILD" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_ARCHITECTURES="$(uname -m)"
  fi
}
