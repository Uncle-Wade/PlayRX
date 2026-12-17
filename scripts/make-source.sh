#!/usr/bin/env bash
# The complete source of a release, as one file: dist/playrx-source-<version>.tar.gz. It is this repository with
# the kepyur submodule (and its own submodules) checked out and patches/ already applied, so it builds without git
# and is exactly the source the release's PlayRX.exe was built from. Attach it to the GitHub release.
# From a git clone of this repository, on any system (scripts/prepare-source.sh gets kepyur and the radio libraries
# ready first).
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
VERSION=$(tr -d ' \r\n' < "$ROOT/VERSION")
NAME="playrx-source-$VERSION"
[ -e "$ROOT/.git" ] || { echo "make-source.sh works from a git clone of this repository" >&2; exit 1; }
bash "$ROOT/scripts/prepare-source.sh"
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
mkdir -p "$W/$NAME"
# everything git tracks here, then kepyur as checked out (patched), without git data, builds, and what Play RX is not
# built from: kepyur's Android and web apps, wifi-sdr's test captures, notes and lab tools, devourer's documentation
WS=kepyur/third_party/wifi-sdr
leave_out=(kepyur/android kepyur/web "$WS"/{evidence,tx_research,notes,coord,lab,tools,web}
  "$WS"/{FINDINGS,HANDOVER,HUMAN-INVESTIGATION,LOG,NEEDS,REPORT,STATUS}.md "$WS"/external/devourer/docs)
git -C "$ROOT" archive --format=tar HEAD | tar -C "$W/$NAME" -xf -
rm -rf "$W/$NAME/third_party/kepyur"
mkdir -p "$W/$NAME/third_party"
tar -C "$ROOT/third_party" --exclude=.git "${leave_out[@]/#/--exclude=}" --exclude='*/build' --exclude='*.cs16' -cf - kepyur |
  tar -C "$W/$NAME/third_party" -xf -
mkdir -p "$ROOT/dist"
rm -f "$ROOT/dist/$NAME.tar.gz"
tar -C "$W" -czf "$ROOT/dist/$NAME.tar.gz" "$NAME"
echo "built $ROOT/dist/$NAME.tar.gz ($(du -h "$ROOT/dist/$NAME.tar.gz" | cut -f1))"
changed=$(git -C "$ROOT" status --porcelain --ignore-submodules=dirty)
if [ -n "$changed" ]; then
  echo "WARNING: these changes are not committed, so they are NOT in the source package. For a release: commit, then build again"
  echo "$changed"
fi
