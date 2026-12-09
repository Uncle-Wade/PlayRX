# Play RX

Analog 5.8 GHz FPV video on a PC or Mac, received with cheap **RTL8812BU USB Wi-Fi adapters** used as
software-defined radios. Each adapter receives one transmitter; Play RX decodes the picture and shows it in its
window, as OBS sources, as streams for FPV Trackside and (on Windows) as webcams for other programs.

Built on [kepyur](https://github.com/gilankpam/kepyur), which does the radio and the video decoding through
[wifi-sdr](https://github.com/gilankpam/wifi-sdr) and [devourer](https://github.com/OpenIPC/devourer). The
decoder is [fpvDROID](https://github.com/Auburn/fpvDROID)'s analog decoder, as kepyur carries it.

This is a fork of [scerstt/PlayRX](https://github.com/scerstt/PlayRX). What's different here (0.9.5):

- **The decoder moved to kepyur `3c9f51d`** (fpvDROID's decoder), with Play RX's picture work carried over onto it
  (smooth lines, sparkle repair, HD / Sharp OSD, low latency lines) and **steady lines**: a line timing loop that
  settles in on a good signal, for edges that don't shimmer.
- **fpvDROID's fixes since then:** a picture locked upside down while a VTX boots is acquired again the right way
  up ([#44](https://github.com/Auburn/fpvDROID/pull/44)), and a weak antenna no longer drags diversity down
  ([#42](https://github.com/Auburn/fpvDROID/pull/42)).
- **DVR** (Windows): record a feed to MP4, below; also from the low latency window (R, or its record button).
- **Diversity: Combine, Best or Off** (fpvDROID [#40](https://github.com/Auburn/fpvDROID/pull/40)): the two
  antennas lined up in time before they are combined, faster combining, and *Best* (the cleaner antenna alone, for
  less CPU). If the picture is lost with both antennas in use, other ways (afresh, A alone, B alone) are tried
  until one locks.
- **A receiver that goes deaf is caught in ~0.25 s:** the 8812BU's receive path can stop mid-flight (black, no
  noise, through stream restarts, for tens of seconds). Play RX sees the flat input within 40 ms and sets the
  radio up again (the channel retuned so its synthesizer re-latches), or reopens the adapter if that isn't enough.
- **20 MS/s through the adapter's 20 MHz filter** (fpvDROID [#60](https://github.com/Auburn/fpvDROID/pull/60)):
  nothing from 10 to 20 MHz away folds into the stream any more, about 2 dB less noise at the default rate.
- **Blind spot repair** (fpvDROID's): the adapter's own filter at the centre of its tuning is undone, so a channel
  near that centre has no edge stripes or ghosting; Settings > Receivers, on by default. The 20 MHz filter has a
  toggle there too.
- **Fewer 40 MS/s restarts on a PC that pauses** (fpvDROID [#58](https://github.com/Auburn/fpvDROID/pull/58),
  [#59](https://github.com/Auburn/fpvDROID/pull/59)): a watch at 40 MS/s on USB 3 keeps 768 USB transfers waiting
  instead of 256 (31.5 ms of samples against 10.5), so a Windows pause of 10 to 30 ms no longer runs the adapter dry
  and restarts the stream; and the adapter sends each bank 4 µs after the ADC is done with it instead of 20, so a
  slow USB link no longer hands over samples from two banks before. The log's status line counts those as `stale`.
  If a PC's USB driver won't take 768 transfers, the adapter goes back to 256 by itself.
- **Full colour at 20 MS/s** (fpvDROID's tuning rule): with Blind spot repair on, *Tune beside the channel* at 20 MS/s
  tunes to the 5 MHz step nearest the channel (on the channel itself for R2, R7 and bands A, E and Fatshark) and
  lets the repair take the chip's DC point, instead of 5 MHz to the side, where the 20 MS/s stream's edge cut the
  brightest colours' upper sideband (measured on a real 8812BU capture: the carrier swung to 7.5 MHz from the centre).
  With the repair off it tunes beside as before. `tools/rf-lab/` has the measurements behind this and behind the
  ideas that were tried and not shipped (a multipath equalizer, a threshold-extension discriminator, auto gain).
- **The low latency window has the feed to itself:** the main window stops drawing that feed meanwhile (no CPU spent
  on the same picture twice).
- **A log file:** `%APPDATA%\Play RX\log.txt` (the last run's in `log.prev.txt`), every line timed, with both
  antennas' levels each second, to look into a dropout after the flight.
- **Busy laptops:** USB data the PC fell behind on is bridged instead of breaking the picture, *Keep up on a busy
  PC* draws 30 pictures a second while the PC can't keep up with 60 (and goes back by itself), a battery saver,
  the PC kept awake while you watch, and a replugged adapter locks again.
- Fix: on Windows, a web request that timed out while the app was busy could crash it.

The kepyur changes are in [patches/](patches/README.md).

> **Status: experimental.** It works on the hardware it was developed with (TP-Link Archer T4U v3 and Cudy
> AC1300 adapters on USB 3); other PCs and adapters may behave differently. Not affiliated with Realtek, TP-Link,
> Cudy, Apple, OBS or FPV Trackside.

## Install

| System | How | Guide |
|---|---|---|
| **Windows** 10 / 11 (64-bit) | Installer from [Releases](../../releases) | [below](#windows) |
| **macOS** 13 or newer, Apple silicon (M1 or newer) | One build script (installs everything it needs with Homebrew) | **[docs/INSTALL-MAC.md](docs/INSTALL-MAC.md)** |
| **Linux** (Debian 12+, Ubuntu 22.04+, Raspberry Pi OS 64-bit) | One install script; runs as a service, UI in the browser | **[docs/INSTALL-LINUX.md](docs/INSTALL-LINUX.md)** |

## What it does

- **Live:** every feed's picture at once (click one to show it alone, F11 for full screen, a channel picker on
  each tile).
- **Low latency mode** (Windows): one feed in its own window, each line drawn the moment it arrives instead of a
  whole picture at a time. Click **Low latency** on the Live page (it takes the feed you clicked, else the first);
  F11 or double-click in that window for full screen, which is the lowest latency. Optionally pause the other
  feeds while it is on. The Live page shows how old the newest line is.
- **Feeds:** up to 8, each a name and a channel (Raceband by default; Fatshark, Boscam A/B/E and Lowband can be
  turned on). A feed can also take its picture from another computer running Play RX as a feed node, and on
  Windows from a USB video receiver / capture card.
- **OBS:** a Browser Source URL per feed (`/pilot/N`, 4:3 at 1440 × 1080), raw MJPEG (`/feed/N.mjpg`) and
  snapshots, with copy buttons and previews.
- **Video out:** each feed to FPV Trackside as an RTMP stream (Windows and macOS), and each feed as a Windows
  camera ("Play RX Pilot 1" …) for Discord, Zoom, OBS, Trackside and so on (Windows).
- **Adapters & scan:** which adapter feeds which slot, names for adapters, and a scan of the band for transmitters.
- **Picture:** comb filter, adaptive comb (clean OSD text), smooth lines, sparkle repair, diversity (both
  antennas of an adapter combined), tuning beside the channel. None of them adds delay.
- The same UI works in any browser at `http://localhost:8090/`; turn on network access in Settings for tablets
  and other computers (on Linux it is always on).
- **DVR (Windows):** the ● button on a feed records it to an MP4 in Videos\Play RX DVR: the picture as shown, at
  its full size (720 × 484, PAL 720 × 576) and 60 pictures a second, HEVC or H.264 at a constant quality, encoded
  by the PC's own video encoder (Intel Quick Sync, NVIDIA, AMD) where it has one. Settings → Video out → DVR:
  the format (HEVC files are about half the size; H.264 plays anywhere, keeps all 484 NTSC lines and stays playable
  if the PC dies mid-recording) and the quality (like a CRF; Very high by default, a master to edit or compress later).

| | Windows | macOS | Linux |
|---|---|---|---|
| Live view, OBS sources, feed node | ✓ | ✓ | ✓ (in the browser) |
| Low latency mode | ✓ | – | – |
| FPV Trackside (RTMP) | ✓ | ✓ (new, little tested) | – |
| Webcams for other programs | ✓ | – | – |
| USB video receivers / capture cards as feeds | ✓ | – | – |
| DVR (recording a feed) | ✓ | – | – |

## Hardware

- **Adapters:** RTL8812BU dongles. Known to work: **TP-Link Archer T4U v3** (USB id `2357:0115`), **Cudy AC1300**,
  and Realtek's own id (`0bda:b812`). The RTL8812AU (T4U v1/v2, many AC1200 sticks), Wi-Fi 6/7 dongles and combo
  Wi-Fi/Bluetooth dongles do **not** work.
- **USB 3**, one port per adapter. At USB 2 an adapter cannot stream fast enough for video. Each needs about
  160 MB/s, so plan on at most about two adapters per USB 3 controller. On a Mac or with a hub, use a good
  USB 3 hub: a marginal one drops the adapter back to USB 2 (a black picture).
- Tested with Cudy AC1300 - UK Amazon (No affiliate link) https://www.amazon.co.uk/dp/B084DNWSXK

## Slower PCs (Intel N100, Celeron, older laptops)

Each feed's video is decoded live, and that takes a good share of a processor core. If the picture stutters, breaks
up or the log shows `decode` near 100%:

- **Settings → Receivers → Spread decoding over more cores:** each feed's work shared across more of the
  processor's cores instead of one doing most of it. The same picture.
- A laptop: keep it on its **charger**, and set Windows **Power mode** to **Best performance**.
- Turn off **Diversity** and **HD** if it still struggles (each takes processor time).
- **The processor's power limit.** Many small PCs and laptops let the processor boost for the first half minute
  or so, then hold it to a low long-term power limit: an Intel N100 mini PC, for example, drops from 15 W to 9 W
  and its cores to well under half speed. If the picture is fine at first and **breaks up after about 30 seconds**,
  this is the likely cause. Consider raising the long-term limit in the PC's **BIOS / UEFI setup** (look for
  *PL1*, *Power Limit 1* or *Long Duration Power Limit*), for example to the short-term limit (*PL2*). Only if the
  PC's cooling can take it: it runs warmer. Play RX doesn't change this itself. On Linux it can also be raised
  until the next restart without the BIOS: see [docs/INSTALL-LINUX.md](docs/INSTALL-LINUX.md#the-picture-breaks-up-after-about-30-seconds-a-small-intel-pc).

## Windows

Windows 10 or 11, 64-bit, with the Microsoft Edge WebView2 Runtime (part of Windows 11 and most Windows 10 PCs).

1. Download `PlayRX-Setup-<version>.exe` from [Releases](../../releases).
2. Run it. The installer isn't code-signed, so Windows SmartScreen may say *Windows protected your PC*: click
   **More info → Run anyway**.
3. Plug the adapters in **before** installing and leave **Set up the USB adapters now** ticked. Play RX drives
   the adapters itself through libusb, so they need Windows' generic **WinUSB** driver instead of their Wi-Fi
   driver. The installer sets that up for every RTL8812BU plugged in. A new adapter later: Start menu →
   **Play RX - Set up adapters**. (By hand instead: [Zadig](https://zadig.akeo.ie/) → Options → List All Devices,
   pick the adapter, WinUSB, Replace Driver.) An adapter set to WinUSB no longer works as a Wi-Fi card until its
   vendor driver is reinstalled in Device Manager.
4. Start Play RX, add a feed per transmitter on the **Feeds** page, and the pictures appear on **Live**.

Settings, feeds and adapter names are kept in `%APPDATA%\Play RX`. Uninstalling leaves them.

## Build from source (Windows)

macOS and Linux: the scripts in the guides above build from source for you.

The quick way: install [MSYS2](https://www.msys2.org) (in `C:\msys64`), clone this repository and double-click
`scripts\Build-PlayRX.bat`. It runs `scripts/build-windows.sh`, which does everything below (toolchain, kepyur and
its patches, the radio libraries from the last release's source package, libusb) and leaves a ready-to-run
`build\run\PlayRX.exe`. Or step by step, in an MSYS2 **UCRT64** shell:

```bash
git clone --recursive https://github.com/Uncle-Wade/PlayRX.git && cd PlayRX
scripts/setup-msys2.sh            # GCC, CMake, Ninja, libusb, webview, NSIS (once)
scripts/build-libusb.sh           # libusb with WinUSB RAW_IO, needed for 40 MS/s (once; optional at 20 MS/s)
# kepyur is used unchanged upstream plus the patches in patches/ (see patches/README.md):
(cd third_party/kepyur && git apply ../../patches/kepyur-00*.patch)
(cd third_party/kepyur/third_party/wifi-sdr && git fetch -q origin && git checkout -q 9433c1f && git apply ../../../../patches/wifi-sdr-000*.patch)
(cd third_party/kepyur/third_party/wifi-sdr/external/devourer && git apply ../../../../../../patches/devourer-0001-windows-usb.patch)
(cd third_party/kepyur/third_party/libusb && git apply ../../../../patches/libusb-0001-winusb-raw-io.patch)
cmake -S . -B build -G Ninja
cmake --build build
```

That gives `build/PlayRX.exe`, `build/PlayLeagueCam.dll` (the virtual cameras; the name is historical) and
`build/PlayRX_sim.exe`. Each release also has `playrx-source-<version>.tar.gz`: the same source with the
submodules and patches already in place, so it builds without git or `git apply` (this is also what the macOS
and Linux guides use).

**Quick rebuild:** after the first `scripts\Build-PlayRX.bat`, double-click `scripts\Rebuild-PlayRX.bat`: no MSYS2
update and no toolchain step, only what changed is compiled (`scripts/build-windows.sh --quick`). Either one also
builds `PlayRX_sim.exe` and `gen_testsignal.exe` into `build\run\` and runs Play RX's tests; a build whose tests
fail stops there.

### Developing and testing

- **Tests:** `ctest --test-dir build -L playrx` (`tests/`; the two-antenna combiner, and fpvDROID's tests of the
  DC filter undoing). `ctest --test-dir build`
  also runs kepyur's own tests (label `kp`).
- **The log:** `log.txt` in the data folder (Windows `%APPDATA%\Play RX`, macOS `~/Library/Application
  Support/Play RX`, Linux `~/.local/share/play-rx` or the service's), the previous run's in `log.prev.txt`; the
  simulator writes `log.sim.txt`. The Log page and `http://localhost:8090/api/log` show the same lines (the last
  500). Each status line has both antennas' levels: *moving* (signal and noise) and *standing* (the DC left over),
  dBFS. A dropout reads as: levels falling over seconds (range), noise at the receiver's floor (transmitter off:
  static on screen), or the moving level gone at once, flat (a deaf receiver: black, no noise).
- **The simulator's test modes** (environment variables for `PlayRX_sim`):
  - `PLAYRX_SIM_DEAF=S`: from S seconds in, both antennas go deaf (a standing level, almost nothing moving, as the
    8812BU did in flight) until the radio is reprogrammed; then again S seconds later. With
    `PLAYRX_SIM_DEAF_STUBBORN=1` only reopening the adapter ends it. The log shows how fast the picture comes back.
  - `PLAYRX_SIM_DCF=0`: without the adapter's DC filter (the simulator has it by default, 5.6 us, so the blind
    spot shows where the tuning sits near the carrier, and Blind spot repair can be seen to undo it).
  - `PLAYRX_SIM_20=fold|avg`: 20 MS/s folded (the adapter without its 20 MHz filter) or averaged (this simulator
    before); otherwise as the 20 MHz receive filter setting says.
  - `--sim-two-antennas` (a command-line option): path B a second video antenna with its own fading, for diversity;
    `--sim-snr DB` the signal-to-noise ratio.
- **Contributing a fix to the radio libraries** (wifi-sdr, devourer, libusb): they come from the last release's
  source package with Play RX's patches in place; a patch newer than that package goes in `patches/` and is put on
  by `scripts/prepare-source.sh` and `scripts/build-windows.sh` (see `wifi-sdr-0004` there: each such patch is
  marked by something it adds, so it goes on once).

### More

- **Without hardware:** `PlayRX_sim.exe` runs the whole app with simulated adapters and transmitters. Make test
  transmitters first, e.g. `mkdir rec && build/gen_testsignal.exe rec/sim_R1 --mhz 5658 --label R1` (and
  `rec/sim_R3 --mhz 5732 --label R3` …); the simulator uses every `rec/sim_*.cs16` (with its `.json`).
- **The installer:** `scripts/build-libwdi.sh` (the driver step, optional), then `scripts/package.sh` →
  `dist/PlayRX-Setup-<version>.exe`. `scripts/make-source.sh` → `dist/playrx-source-<version>.tar.gz`.
- **The adapter's on-chip programs** (small MIPS programs that run on the adapter's own CPU) come prebuilt in
  `fw/prebuilt-fw`. To assemble them from wifi-sdr's source instead: `scripts/setup-msys2.sh --mipsel`, then
  `cmake -S . -B build -G Ninja -DARX_ASSEMBLE_FW=ON -DMIPS_AS=/opt/mipsel/bin/mipsel-linux-gnu-as -DMIPS_LD=/opt/mipsel/bin/mipsel-linux-gnu-ld -DMIPS_OBJCOPY=/opt/mipsel/bin/mipsel-linux-gnu-objcopy`.

## Licence

Play RX is free software under the **GNU General Public License, version 2** ([LICENSE](LICENSE)), as required by
wifi-sdr and devourer, which it is built on. It comes with no warranty. Built with:

| Component | Licence |
|---|---|
| [kepyur](https://github.com/gilankpam/kepyur) (decoder, radio) | GPL-2.0 |
| [wifi-sdr](https://github.com/gilankpam/wifi-sdr) (raw samples from the adapter) | GPL-2.0-only |
| [devourer](https://github.com/OpenIPC/devourer) (userspace Realtek USB driver) | GPL-2.0 |
| [libusb](https://libusb.info) | LGPL-2.1 |
| [libwdi](https://github.com/pbatard/libwdi) (driver setup in the Windows installer) | LGPL-3.0 |
| [webview](https://github.com/webview/webview) (the window: Microsoft Edge WebView2 on Windows, WKWebView on macOS) | MIT |
| [libjpeg-turbo](https://libjpeg-turbo.org) (macOS, Linux) | IJG / BSD-style |
| winpthreads (MinGW-w64 runtime, Windows) | MIT-style |

devourer contains Realtek's firmware for the RTL8822B chip (as a C array), which ends up inside the Play RX
program. That firmware is Realtek's, not covered by the GPL; it is distributed as devourer distributes it. See
[NOTICE.txt](NOTICE.txt).
