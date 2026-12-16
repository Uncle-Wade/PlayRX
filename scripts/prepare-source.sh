#!/usr/bin/env bash
# Gets the third-party code ready to build Play RX, on every system: scripts/build-windows.sh (Windows),
# scripts/install-linux.sh and scripts/build-mac.sh run it first. Safe to run again: what is in place is left alone.
#  - kepyur at the commit this repository records (a git submodule), with its own submodules wifi-sdr, devourer (in
#    wifi-sdr) and libusb at the commits they record in turn;
#  - Play RX's changes on top of each: patches/kepyur-*.patch, wifi-sdr-*.patch, devourer-*.patch, libusb-*.patch.
# A release's source package has all of this in place already (no git needed); a git clone of this repository (any
# branch, with or without --recursive) is set up here.
set -uo pipefail
cd "$(dirname "$0")/.."
ROOT=$(pwd)
K=third_party/kepyur
die() { echo "prepare-source: $*" >&2; exit 1; }
export GIT_LFS_SKIP_SMUDGE=1

if [ ! -e .git ]; then
  [ -f "$K/native/CMakeLists.txt" ] && [ -f "$K/third_party/wifi-sdr/src/receiver.h" ] ||
    die "third_party/kepyur is missing: use the playrx-source-<version>.tar.gz from Releases, or git clone this repository"
  echo "   source package: kepyur, wifi-sdr, devourer, libusb in place"
  exit 0
fi
command -v git >/dev/null 2>&1 || die "git is missing"

# submodule PARENT PATH: PATH checked out at the commit PARENT records
submodule() {
  local parent=$1 path=$2 d="$1/$2" want have
  want=$(git -C "$parent" ls-files -s -- "$path" | awk '{print $2}')
  [ -n "$want" ] || die "$parent does not record $path"
  if [ -d "$d" ] && [ ! -e "$d/.git" ] && [ -n "$(ls -A "$d" 2>/dev/null)" ]; then
    # not a git tree: the radio libraries as Play RX up to 0.9.5.3 unpacked them from a source package
    mkdir -p build
    local keep; keep="build/$(basename "$path")-before-$(date +%Y%m%d-%H%M%S)"
    mv "$d" "$keep" || die "moving the old $d out of the way"
    echo "   $(basename "$path"): the old copy moved to $keep (not used any more: delete it when you like)"
  fi
  have=$(git -C "$d" rev-parse HEAD 2>/dev/null || echo none)
  # (an empty folder: git answers for the repository around it)
  [ -e "$d/.git" ] || have=none
  # (a download that broke off leaves a clone at the right commit with nothing checked out)
  [ "$have" = none ] || [ -n "$(git -C "$d" ls-files | head -n 1)" ] || have=none
  [ "$have" = "$want" ] && return 0
  echo "   $(basename "$path") ${want:0:7} (git submodule update)"
  [ "$have" = none ] || keep_changes "$d"
  git -C "$parent" submodule sync -q -- "$path"
  git -C "$parent" submodule update -q --init --force -- "$path" ||
    die "git submodule update ($path): check the internet connection"
}

# keep_changes DIR: what differs there from its commit, written to build/ before it is replaced
keep_changes() {
  local f; f="build/$(basename "$1")-changes-before-update.diff"
  git -C "$1" diff --quiet --ignore-submodules=all 2>/dev/null && return 0
  mkdir -p build
  git -C "$1" diff --ignore-submodules=all > "$f" 2>/dev/null && echo "   $(basename "$1"): what was in place is kept in $f"
}

# patched DIR PREFIX SUB...: DIR/SUB (files or folders) are its commit's with patches/PREFIX-*.patch on, exactly. Files already so are not
# touched (nothing is built again for them).
patched() {
  local d=$1 pre=$2 idx p bad
  shift 2
  # Unix line ends whatever git is set to: libusb's autotools and the patches want them
  git -C "$d" config core.autocrlf false
  git -C "$d" config core.safecrlf false
  idx=$(mktemp) && rm -f "$idx"
  export GIT_INDEX_FILE="$idx"
  git -C "$d" read-tree HEAD || die "reading $d"
  for p in "$ROOT"/patches/"$pre"-*.patch; do
    [ -f "$p" ] || continue
    tr -d '\r' < "$p" | git -C "$d" apply --cached - || die "$(basename "$p") does not apply to $d"
  done
  git -C "$d" update-index -q --refresh >/dev/null 2>&1
  bad=$( { git -C "$d" ls-files -m -- "$@"; git -C "$d" ls-files -o --exclude-standard -- "$@"; } | sort -u | wc -l)
  if [ "$bad" -gt 0 ]; then
    # something other than upstream's own files there (older patches, a change made by hand): kept first
    ( unset GIT_INDEX_FILE; keep_changes "$d" )
    git -C "$d" ls-files -o --exclude-standard -z -- "$@" | (cd "$d" && xargs -0 rm -f --)
    git -C "$d" ls-files -m -z -- "$@" | git -C "$d" checkout-index -f -z --stdin || die "writing $d"
    for p in "$ROOT"/patches/"$pre"-*.patch; do [ -f "$p" ] && echo "   $(basename "$p")"; done
  else
    echo "   $(basename "$d") and its patches: in place"
  fi
  unset GIT_INDEX_FILE
  rm -f "$idx"
}

submodule . "$K"
submodule "$K" third_party/wifi-sdr
submodule "$K" third_party/libusb
submodule "$K/third_party/wifi-sdr" external/devourer
patched "$K" kepyur native
patched "$K/third_party/wifi-sdr" wifi-sdr src CMakeLists.txt
patched "$K/third_party/wifi-sdr/external/devourer" devourer src
patched "$K/third_party/libusb" libusb libusb
