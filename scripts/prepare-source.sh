#!/usr/bin/env bash
# Gets the third-party code ready to build Play RX, on every system: scripts/build-windows.sh (Windows),
# scripts/install-linux.sh and scripts/build-mac.sh run it first. Safe to run again: what is in place is left alone.
#  - kepyur at the commit this repository records, with patches/kepyur-00*.patch;
#  - wifi-sdr, devourer and libusb as Play RX builds them: wifi-sdr 9433c1f with Play RX's patches. That commit is
#    not on wifi-sdr's public branches, so they are taken from Play RX's last release source package
#    (playrx-source-<version>.tar.gz, from the GitHub release, kept in build/), where they are in place, patched.
# A release's source package has all of this in place already (no git needed); a git clone of this repository (any
# branch, with or without --recursive) is set up here.
set -uo pipefail
cd "$(dirname "$0")/.."
K=third_party/kepyur
ROOT=$(pwd)
REL=0.9.3.43  # the release whose source package carries the radio libraries (as scripts/build-windows.sh)
die() { echo "prepare-source: $*" >&2; exit 1; }

if [ -e .git ]; then
  command -v git >/dev/null 2>&1 || die "git is missing"
  WANT=$(git ls-tree HEAD "$K" 2>/dev/null | awk '{print $3}')
  HAVE=$(git -C "$K" rev-parse HEAD 2>/dev/null || echo none)
  if [ -n "$WANT" ] && [ "$HAVE" != "$WANT" ]; then
    # kepyur missing, or at another commit (a clone made before a pull: its older patches are on it). Those are
    # Play RX's own patches, so they come off; anything changed in there is kept in build/ first.
    if [ "$HAVE" != none ] && [ -n "$(git -C "$K" status --porcelain -- native 2>/dev/null)" ]; then
      mkdir -p build
      git -C "$K" diff -- native > build/kepyur-changes-before-update.diff 2>/dev/null
      echo "   kepyur had changes at another commit: kept in build/kepyur-changes-before-update.diff, then reset"
      git -C "$K" checkout -q -f -- native
      git -C "$K" clean -q -fd -- native
    fi
    echo "   kepyur ${WANT:0:7} (git submodule update)"
    git submodule sync -q -- "$K"
    git submodule update --init --force -- "$K" || die "git submodule update (kepyur): check the internet connection"
  fi
  [ -f "$K/native/CMakeLists.txt" ] || die "third_party/kepyur is missing after git submodule update"
  PATCHES=(patches/kepyur-00*.patch)
  # how many are in already: none on a clean tree; else the last one that comes off again (a pull can bring new
  # ones: those go on top)
  DONE=-1
  if git -C "$K" diff --quiet -- native && [ -z "$(git -C "$K" status --porcelain -- native)" ]; then
    DONE=0
  else
    for ((j = ${#PATCHES[@]}; j >= 1; j--)); do
      if git -C "$K" apply --reverse --check "../../${PATCHES[j-1]}" 2>/dev/null; then DONE=$j; break; fi
    done
  fi
  if [ "$DONE" -gt 0 ]; then
    # exactly patches 1..DONE, nothing more? (a pull can also take a patch away or change one: the tree is then
    # put back to kepyur's own and all of them applied again)
    IDX=$(mktemp)
    GIT_INDEX_FILE=$IDX git -C "$K" read-tree HEAD
    for ((j = 0; j < DONE; j++)); do GIT_INDEX_FILE=$IDX git -C "$K" apply --cached "../../${PATCHES[j]}" 2>/dev/null || DONE=-1; done
    [ "$DONE" -gt 0 ] && ! GIT_INDEX_FILE=$IDX git -C "$K" diff --quiet -- native && DONE=-1
    rm -f "$IDX"
  fi
  if [ "$DONE" -lt 0 ]; then
    # kepyur's tree is not this repository's patches (an older or newer set of them, or a change made by hand):
    # kept in build/, then kepyur put back to its own and the patches applied afresh
    mkdir -p build
    git -C "$K" diff -- native > build/kepyur-changes-before-update.diff 2>/dev/null
    echo "   kepyur's tree did not match patches/: kept in build/kepyur-changes-before-update.diff, patches applied afresh"
    git -C "$K" checkout -q -f -- native
    git -C "$K" clean -q -fd -- native
    DONE=0
  fi
  for ((j = DONE; j < ${#PATCHES[@]}; j++)); do
    echo "   ${PATCHES[j]}"
    git -C "$K" apply "../../${PATCHES[j]}" || die "applying ${PATCHES[j]}"
  done
  [ "$DONE" -eq ${#PATCHES[@]} ] && echo "   kepyur and its patches: in place"
fi
[ -f "$K/native/CMakeLists.txt" ] ||
  die "third_party/kepyur is missing: use the playrx-source-<version>.tar.gz from Releases, or git clone this repository"

# Play RX's wifi-sdr patches newer than that release package (wifi-sdr-0004 on), in order, each once: a patch put on
# is written down in wifi-sdr/.playrx-patches. (A tree from before that list: a patch that comes off cleanly,
# patch -R --dry-run, counts as on. Later patches may change the same lines, so the list is what counts after.)
# (A Windows tree unpacked by an older scripts/build-windows.sh kept the package's Windows line ends, CR LF: a patch is
# given them too, and applied byte for byte.)
wsdr_newer() {
  local p n W="$K/third_party/wifi-sdr" L="$K/third_party/wifi-sdr/.playrx-patches" opt=""
  if grep -q $'\r' "$W/src/receiver.h"; then
    crlf() { sed 's/$/\r/' "$ROOT/$1"; }
    opt=--binary
  else
    crlf() { cat "$ROOT/$1"; }
  fi
  for p in patches/wifi-sdr-000[4-9]*.patch patches/wifi-sdr-00[1-9]*.patch; do
    [ -f "$p" ] || continue
    n=$(basename "$p")
    grep -qxF "$n" "$L" 2>/dev/null && continue
    if [ ! -f "$L.started" ] && crlf "$p" | (cd "$W" && patch -p1 $opt -R --dry-run -s -f >/dev/null 2>&1); then
      echo "$n" >> "$L"
      continue
    fi
    echo "   $p"
    crlf "$p" | (cd "$W" && patch -p1 $opt --forward --no-backup-if-mismatch) || die "$p does not apply"
    echo "$n" >> "$L"
    touch "$L.started"
  done
}
if grep -qs "set_usb3_recovery" "$K/third_party/wifi-sdr/src/receiver.h" && [ -f "$K/third_party/libusb/configure.ac" ]; then
  echo "   wifi-sdr, devourer, libusb: in place"
  wsdr_newer
  exit 0
fi
mkdir -p build
TGZ="build/playrx-source-$REL.tar.gz"
if [ ! -s "$TGZ" ]; then
  URL="https://github.com/scerstt/PlayRX/releases/download/v$REL/playrx-source-$REL.tar.gz"
  echo "   wifi-sdr, devourer, libusb: downloading Play RX $REL's source package (about 40 MB)"
  { curl -fsSL --retry 3 -o "$TGZ.part" "$URL" || wget -q -O "$TGZ.part" "$URL"; } || { rm -f "$TGZ.part"; die "downloading $URL"; }
  mv "$TGZ.part" "$TGZ"
fi
rm -rf "$K/third_party/wifi-sdr" "$K/third_party/libusb"
mkdir -p "$K/third_party"
tar xmzf "$TGZ" -C "$K/third_party" --strip-components=4 \
  "playrx-source-$REL/third_party/kepyur/third_party/wifi-sdr" "playrx-source-$REL/third_party/kepyur/third_party/libusb" ||
  die "unpacking $TGZ (delete it and run this again)"
# That package was made on Windows, with Windows line ends (CR LF) in its text files: back to Unix ones, which every
# tool here takes (permissions kept: cat into the same file)
grep -rlI $'\r' "$K/third_party/wifi-sdr" "$K/third_party/libusb" | while IFS= read -r f; do
  tr -d '\r' < "$f" > "$f.lf" && cat "$f.lf" > "$f"
  rm -f "$f.lf"
done
grep -qs "set_usb3_recovery" "$K/third_party/wifi-sdr/src/receiver.h" || die "$TGZ does not have Play RX's wifi-sdr"
echo "   wifi-sdr, devourer, libusb: taken from $TGZ"
wsdr_newer
