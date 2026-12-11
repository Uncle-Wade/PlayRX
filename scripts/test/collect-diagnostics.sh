#!/usr/bin/env bash
# Play RX diagnostics on Linux and macOS (Windows: scripts\test\Collect-Diagnostics.bat): one archive with what helps
# find out why Play RX misbehaved on this computer, to attach to a bug report. Nothing is sent anywhere.
#   scripts/test/collect-diagnostics.sh     -> diag/PlayRX-diagnostics-<date>-<time>.tar.gz (diag/ is not committed)
# In it: summary.txt (Play RX's version, the system, the RTL8812BU adapters and the USB speed they are connected at,
# the service's state, the kernel's recent USB messages), logs/ (log*.txt and radio-log*.txt from the data folder)
# and settings/ (playrx_settings.cfg and playrx_adapters.cfg with passwords, user names, addresses and keys taken
# out; the feeds file, with stream addresses and keys, is left out). Have a look before posting it in public.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
cd "$ROOT"
STAMP=$(date +%Y%m%d-%H%M%S)
W=$(mktemp -d)/PlayRX-diagnostics-$STAMP
mkdir -p "$W/logs" "$W/settings" diag
S="$W/summary.txt"
say() { echo "$*" | tee -a "$S"; }
section() { say ""; say "=== $*"; }
redact() { sed -E 's#(rtmps?|srt|rtsp|https?)://[^[:space:]]+#\1://<removed>#g; s#(pass(word)?|pwd|user(name)?|token|secret|stream_?key|api_?key)[[:space:]]*[=:][[:space:]]*[^[:space:]]+#\1=<removed>#gI'; }

if [ "$(uname -s)" = Darwin ]; then DATA="$HOME/Library/Application Support/Play RX"; else DATA="${XDG_DATA_HOME:-$HOME/.local/share}/play-rx"; fi

section "Play RX"
say "collected   $(date '+%Y-%m-%d %H:%M:%S %z')"
say "this repo   $(tr -d ' \r\n' < VERSION)  $(git log -1 --format='%h on %D' 2>/dev/null | cut -c1-80)"
[ -x /opt/play-rx/play-rx ] && say "installed   /opt/play-rx/play-rx ($(date -r /opt/play-rx/play-rx '+%Y-%m-%d %H:%M' 2>/dev/null))"
[ -d "/Applications/Play RX.app" ] && say "installed   /Applications/Play RX.app"
pgrep -fl "play-rx|Play RX" 2>/dev/null | grep -v collect-diagnostics | sed 's/^/running     /' | tee -a "$S"
if command -v systemctl >/dev/null 2>&1 && systemctl list-unit-files play-rx.service >/dev/null 2>&1; then
  say "service     $(systemctl is-enabled play-rx 2>/dev/null), $(systemctl is-active play-rx 2>/dev/null)"
fi

section "This computer"
say "system      $(uname -srm)"
[ -f /etc/os-release ] && say "distro      $(. /etc/os-release; echo "$PRETTY_NAME")"
[ -f /proc/device-tree/model ] && say "model       $(tr -d '\0' < /proc/device-tree/model)"
if [ "$(uname -s)" = Darwin ]; then
  say "macOS       $(sw_vers -productVersion)"
  say "processor   $(sysctl -n machdep.cpu.brand_string) ($(sysctl -n hw.ncpu) threads)"
  say "memory      $(( $(sysctl -n hw.memsize) / 1073741824 )) GB"
else
  say "processor   $(grep -m1 'model name' /proc/cpuinfo | cut -d: -f2- | sed 's/^ //') ($(nproc) threads)"
  say "memory      $(awk '/MemTotal/ {printf "%.1f GB", $2/1048576}' /proc/meminfo), $(awk '/MemAvailable/ {printf "%.1f GB", $2/1048576}' /proc/meminfo) free"
  say "load        $(cut -d' ' -f1-3 /proc/loadavg)"
  for t in /sys/class/thermal/thermal_zone*/temp; do [ -f "$t" ] && say "temperature $(cat "${t%temp}type") $(( $(cat "$t") / 1000 )) C"; done
fi

section "RTL8812BU adapters"
found=0
if [ "$(uname -s)" = Darwin ]; then
  system_profiler SPUSBDataType 2>/dev/null | grep -B2 -A12 -iE "Vendor ID: 0x(0bda|2357)" | grep -iE "Product ID|Vendor ID|Speed|Location" | tee -a "$S" && found=1
else
  for d in /sys/bus/usb/devices/*; do
    [ -f "$d/idVendor" ] || continue
    id="$(cat "$d/idVendor"):$(cat "$d/idProduct")"
    case $id in
      0bda:b812 | 2357:0115 | 2357:012d | 2357:0138)
        found=1
        drv=$(basename "$(readlink -f "$d"/*:1.0/driver 2>/dev/null)" 2>/dev/null)
        speed=$(cat "$d/speed")
        say "$id  $(basename "$d")  USB link $speed Mbit/s ($( [ "$speed" -ge 5000 ] && echo 'USB 3' || echo 'USB 2: too slow for video, needs USB 3')), kernel driver: ${drv:-none (good: Play RX talks to it through libusb)}"
        ;;
    esac
  done
fi
[ $found = 0 ] && say "none plugged in"
if [ "$(uname -s)" != Darwin ]; then
  section "The kernel's recent USB messages"
  { journalctl -k -n 400 --no-pager 2>/dev/null || dmesg 2>/dev/null; } | grep -iE "usb|rtw|8822|8812" | tail -40 | tee -a "$S"
fi

section "Files"
if [ -d "$DATA" ]; then
  for f in "$DATA"/*log*.txt; do
    [ -f "$f" ] || continue
    redact < "$f" > "$W/logs/$(basename "$f")"
    say "logs/$(basename "$f")"
  done
  for n in playrx_settings.cfg playrx_adapters.cfg; do
    [ -f "$DATA/$n" ] || continue
    sed -E 's#^([A-Za-z0-9_]*(pass|user|url|host|key|token|secret|nodes|node_name)[A-Za-z0-9_]*)[[:space:]]*=.*#\1=<removed>#' "$DATA/$n" | redact > "$W/settings/$n"
    say "settings/$n"
  done
else
  say "no Play RX data folder ($DATA): Play RX has not run here as this user"
fi

OUT="$ROOT/diag/PlayRX-diagnostics-$STAMP.tar.gz"
tar czf "$OUT" -C "$(dirname "$W")" "$(basename "$W")"
rm -rf "$(dirname "$W")"
echo
echo "Written: $OUT"
echo "Have a look through it before posting it in public (passwords, keys and stream addresses are taken out)."
