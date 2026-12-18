# Play RX

Analog 5.8 GHz FPV video on a PC or Mac, received with cheap **RTL8812BU USB Wi-Fi adapters** used as
software-defined radios. Each adapter receives one transmitter; Play RX decodes the picture and shows it in its
window, as OBS sources, as streams for FPV Trackside and (on Windows) as webcams for other programs.

Built on [kepyur](https://github.com/gilankpam/kepyur), which does the radio and the video decoding through
[wifi-sdr](https://github.com/gilankpam/wifi-sdr) and [devourer](https://github.com/OpenIPC/devourer). The
decoder is [fpvDROID](https://github.com/Auburn/fpvDROID)'s analog decoder, as kepyur carries it.

This is a fork of [scerstt/PlayRX](https://github.com/scerstt/PlayRX). What's different here.

New in 0.9.6.2:

- **HDZero, fpvDROID's fixes** ([fpvDROID](https://github.com/Auburn/fpvDROID) v1.0.1): its HDZero watch in place of
  Play RX's own, which brings
  - **both antennas**, as Settings > Diversity says: *Combine* puts both through the decoder, *Best* takes the better one;
  - **the OSD**: the flight controller's characters drawn on the picture as the HDZero goggles lay them out, in their font;
  - **lost USB data no longer costs the frame**: stand-ins keep the symbols after it in place, and the blocks it hid keep
    the picture before (fpvDROID [#119](https://github.com/Auburn/fpvDROID/pull/119), from apoorv1in's fork), and a
    misjudged symbol count put right;
  - **540p60** (the narrow band), found by itself;
  - **the gain** read only from data the adapter took at the gain in use, so a change is never answered twice;
  - **the picture's shape**: Picture: Auto shows 16:9 when the VTX says its camera is 16:9, as the goggles do;
  - decoding on more threads, and the VTX's mode named when it is one the decoder does not take.
  Tested with a synthetic transmitter and the simulator only, not with HDZero gear yet.
- **Auto gain for analog** (Settings > Receivers, off by default): the gain follows the signal (fpvDROID's Auto gain):
  30 dB for a new channel, up at once when the signal falls, down after a second at the receiver's limit.

New in 0.9.6:

- **The adapter gets out of a USB 3 stall by itself.** An RTL8812BU on USB 3 can stop sending until its receive DMA is
  pulsed. The program on the adapter's own chip can do that, and skip blocks it is too late for, but Play RX up to 0.9.5.3
  shipped an older copy of that program, so neither ever ran. Now it is the current one, and a build stops if it is not.
- **No USB 3 link sleep** (wifi-sdr [#59](https://github.com/snokvist/wifi-sdr/pull/59)): the adapter no longer lets
  the USB link doze off between packets, which could reset the port.
- **Better colour on a weak signal:** it is averaged over lines as the signal gets noisy, instead of coming and going
  line by line. At middling range it is a little paler for it.
- **Lighter decoding:** about a quarter less processor time for a feed's decoder, the same picture (fpvDROID
  [#85](https://github.com/Auburn/fpvDROID/pull/85)).
- **HDZero:** 1080p30 and 540p90 beside 720p60, blocks received badly keep the picture before for a frame or two instead
  of flashing, and the bottom right corner is picture. Tested with a synthetic transmitter only, not with HDZero gear yet.
- **Faster reconnects** on Windows after the PC wakes or the adapter is replugged: 2-3 s to open it where it could take
  8-11.
- **Built on kepyur v0.0.3 and wifi-sdr's own main:** most of this fork's changes to the radio code are upstream now (18
  patches became 4), and the radio libraries come from their own repositories when you build.

Since 0.9.5 and before:

- **The decoder is kepyur's** (fpvDROID's decoder), with Play RX's picture work carried over onto it
  (smooth lines, sparkle repair, HD / Sharp OSD, low latency lines) and **steady lines**: a line timing loop that
  settles in on a good signal, for edges that don't shimmer (always on: it costs nothing and adds no delay).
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
- **The 20 MHz filter has a switch** in Settings > Receivers (on by default).
- **Fewer 40 MS/s restarts on a PC that pauses** (fpvDROID [#58](https://github.com/Auburn/fpvDROID/pull/58),
  [#59](https://github.com/Auburn/fpvDROID/pull/59)): a watch at 40 MS/s on USB 3 keeps 768 USB transfers waiting
  instead of 256 (31.5 ms of samples against 10.5), so a Windows pause of 10 to 30 ms no longer runs the adapter dry
  and restarts the stream. On Linux and macOS the adapter also sends each bank 4 µs after the ADC is done with it instead
  of 20, so a slow USB link no longer hands over samples from two banks before (on Windows that cut banks short, so it
  stays at 20 there). The log's status line counts those as `stale`.
- **Blind spot repair** (fpvDROID's: the adapter's DC filter undone, and at 20 MS/s tuning on the channel) was tried
  and taken out again: on the air it did not help, and tuning on the channel with it looked worse than tuning beside
  the channel. It is kept on the `blind-spot-repair` branch. `tools/rf-lab/` has the measurements behind it and the
  other ideas that were tried and not shipped (a multipath equalizer, a threshold-extension discriminator, auto gain).
- **The low latency window has the feed to itself:** the main window stops drawing that feed meanwhile (no CPU spent
  on the same picture twice).
- **A log file:** `%APPDATA%\Play RX\log.txt` (the last run's in `log.prev.txt`), every line timed, with both
  antennas' levels each second, to look into a dropout after the flight.
- **Busy laptops:** USB data the PC fell behind on is bridged instead of breaking the picture, *Keep up on a busy
  PC* draws 30 pictures a second while the PC can't keep up with 60, or skips just the late pictures (and goes back by itself), a battery saver,
  the PC kept awake while you watch, and a replugged adapter locks again.
- Fix: on Windows, a web request that timed out while the app was busy could crash it.

The kepyur changes are in [patches/](patches/README.md).

> **Status: experimental.** It works on the hardware it was developed with (TP-Link Archer T4U v3 and Cudy
> AC1300 adapters on USB 3); other PCs and adapters may behave differently.

> **Not affiliated.** Play RX is an independent open source project. It is not affiliated with, sponsored by or endorsed by
> HDZero, Divimath, Realtek, TP-Link, Cudy, Apple, OBS or FPV Trackside. Product names are trademarks of their owners and
> are used only to say what Play RX works with.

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

## HDZero

A feed can be HDZero instead of analog: **Feeds → System**. Raceband channels, 40 MS/s, both antennas as Settings >
Diversity says, the gain picked from the signal. The decoder is [fpvDROID](https://github.com/Auburn/fpvDROID)'s, as
[kepyur](https://github.com/gilankpam/kepyur) carries it, with fpvDROID's newer fixes (patches/); the watch around it is
fpvDROID's too. The OSD is drawn with the HDZero goggles' Betaflight font (`web/BTFL_000.bmp`, from the
[HDZero Goggle](https://github.com/hd-zero/hdzero-goggle) project, MIT); a `BTFL_000.bmp` of your own in the data folder
(below) is used instead.

- **Unofficial.** It is not made, checked or supported by HDZero or Divimath, so please bring problems with it here, not to
  them. For the full HDZero experience, use their goggles and receivers.
- **Unencrypted video only.** Play RX has no support for encrypted video links.
- **Your own video, or with the pilot's OK.** Follow the radio and privacy rules where you are.

## Hardware

**Adapters:** RTL8812BU USB dongles (the store links are not affiliate links).

| Adapter | USB id | Status | Where to buy |
|---|---|---|---|
| **TP-Link Archer T4U v3** | `2357:0115` | Works (Play RX was developed with it) | |
| **TP-Link Archer T4U Plus** | `2357:0115` | Should work: the same chip and USB id as the T4U v3. Two 5 dBi antennas (fixed) on a stand, with a 1 m USB 3 cable | [Amazon US](https://www.amazon.com/dp/B08KHV7H1S) |
| **Cudy AC1300** (WU1300S) | `0bda:b812` | Works | [Amazon US](https://www.amazon.com/dp/B084FS7BWF), [Amazon UK](https://www.amazon.co.uk/dp/B084DNWSXK) |
| **TP-Link Archer T3U Plus** | `2357:0138` | Works in kepyur (where Play RX's receiver code comes from); not yet tried in Play RX | [Amazon US](https://www.amazon.com/dp/B08D72GSMS) |
| **TP-Link Archer T3U** | `2357:012d` | Works in kepyur; not yet tried in Play RX. Internal antennas | |
| Other RTL8812BU dongles with Realtek's own id | `0bda:b812` | Should work | |

- **Not these:** the TP-Link Archer T3U Nano (an RTL8812BU, but USB 2 only), the RTL8812AU (Archer T4U v1, v2
  and v5, many AC1200 sticks), Wi-Fi 6/7 dongles and combo Wi-Fi/Bluetooth dongles. TP-Link reuses a model name
  across hardware versions with different chips: check the version on the box, or the USB id once it is plugged in
  (Windows: Device Manager → the adapter → Properties → Details → Hardware Ids, e.g. `VID_2357&PID_0115`).
- **USB 3**, one port per adapter. At USB 2 an adapter cannot stream fast enough for video. Each needs about
  160 MB/s, so plan on at most about two adapters per USB 3 controller. On a Mac or with a hub, use a good
  USB 3 hub: a marginal one drops the adapter back to USB 2 (a black picture).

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
3. Plug the adapters in **before** installing and leave **Set up the USB adapters** ticked. Play RX drives
   the adapters itself through libusb, so they need Windows' generic **WinUSB** driver instead of their Wi-Fi
   driver. The installer puts every RTL8812BU on WinUSB and takes the adapters' Wi-Fi driver out of Windows'
   driver store (backed up), so they stay on WinUSB in any USB port. Windows makes a new device for each port an
   adapter is plugged into, and for the switch to USB 3, and would otherwise give each one the Wi-Fi driver again.
   If Play RX stops listing an adapter that is plugged in (Windows Update can bring the Wi-Fi driver back): Start
   menu → **Play RX - Set up adapters**. To use the adapters as Wi-Fi cards again: Start menu → **Play RX - Use
   adapters as Wi-Fi again** (uninstalling offers it too). By hand instead: [Zadig](https://zadig.akeo.ie/) →
   Options → List All Devices, pick the adapter, WinUSB, Replace Driver, again for each USB port.
4. Start Play RX, add a feed per transmitter on the **Feeds** page, and the pictures appear on **Live**.

Settings, feeds and adapter names are kept in `%APPDATA%\Play RX`. Uninstalling leaves them.

## Build from source

Everything that builds, installs, updates and tests Play RX is in [`scripts/`](scripts) (an index:
[scripts/README.md](scripts/README.md)) and works from a clone of this repository. What the scripts make stays out of
git (`.gitignore`): `build/` (the build, its downloads and logs), `run/` (Windows: the ready-to-run Play RX),
`dist/` (installers), `diag/` and `rec/` (diagnostics and test transmitters). Clone with git, not GitHub's
*Download ZIP*: the scripts fetch kepyur (a git submodule) and update from GitHub with git.

### Windows

1. Install [MSYS2](https://www.msys2.org) in `C:\msys64` (the default; elsewhere: set `MSYS2` to its folder).
2. Clone this repository into a folder whose path has no spaces, e.g. in an **MSYS2 UCRT64** window (or with
   [Git for Windows](https://git-scm.com/download/win) or GitHub Desktop):
   ```bash
   pacman -S --needed git
   cd /c/Users/$USER/Documents && git clone https://github.com/Uncle-Wade/PlayRX.git
   ```
3. Double-click **`scripts\Build-PlayRX.bat`**: MSYS2 is updated, then the toolchain, the source (kepyur and the radio
   libraries at their recorded commits, with `patches/`), libusb
   with WinUSB RAW_IO, the build, Play RX's tests, and **`run\PlayRX.exe`** with everything it needs beside it
   (`PlayRX_sim.exe`, `gen_testsignal.exe`, the web UI, the DLLs). Start Play RX from there. 10-20 minutes the first
   time.

Then, all in `scripts\` (each closes a Play RX running from `run\` first; log: `build\build-log.txt`):

| Double-click | What it does |
|---|---|
| `Rebuild-PlayRX.bat` | After you changed the code: only what changed is compiled, the tests run, `run\` updated (about a minute) |
| `Update-PlayRX.bat` | The latest from GitHub (`git pull`), then as Rebuild. If Play RX is installed on the PC too, it offers to update that one as well. Your own changes are kept; if they clash with the update it stops before changing anything |
| `Build-Installer.bat` | `dist\PlayRX-Setup-<version>.exe` and the source package that goes with it (`dist\playrx-source-<version>.tar.gz`), then offers to install it (Windows asks for permission). The installer sets up the adapters' WinUSB driver; the tool for that ([libwdi](https://github.com/pbatard/libwdi)'s wdi-simple, with Microsoft's WDK 8 redistributable) is fetched and built the first time |
| `Build-PlayRX.bat` | Now and then: updates MSYS2 and its packages, then builds as the first time |

The adapters need the WinUSB driver for `run\PlayRX.exe` too: install Play RX once (Build-Installer.bat, or a
release), or use [Zadig](https://zadig.akeo.ie/) (see [Windows](#windows)). Settings are shared with an installed
Play RX (`%APPDATA%\Play RX`).

In an MSYS2 UCRT64 shell the same is `scripts/build-windows.sh` (`--quick`, `--installer`).

### Linux and macOS

`bash scripts/install-linux.sh` ([docs/INSTALL-LINUX.md](docs/INSTALL-LINUX.md)) and `bash scripts/build-mac.sh`
([docs/INSTALL-MAC.md](docs/INSTALL-MAC.md)) install what they need, build and install. To update: `git pull`, then
run it again. Their builds are in `build/linux` and `build/mac.noindex`.

### By hand, any system

```bash
scripts/prepare-source.sh          # kepyur at the commit this repository records, with patches/; the radio libraries
cmake -S . -B build -G Ninja       # (Windows: after scripts/setup-msys2.sh and scripts/build-libusb.sh)
cmake --build build
```

`-DPLAYRX_HDZERO=OFF` on the first `cmake` line makes an analog-only Play RX.

`scripts/prepare-source.sh` is safe to run again (after a `git pull` it moves kepyur to the new commit and puts the
patches on again). Each release also has `playrx-source-<version>.tar.gz` (`scripts/make-source.sh`): the same
source with all of it in place, which builds without git (the libraries' own apps, test captures and notes, which Play RX
is not built from, are left out).

### Testing

All in [`scripts/test/`](scripts/test); none needs an adapter or a transmitter except where it says so.

| Windows (double-click) | Linux, macOS | What it does |
|---|---|---|
| `Run-Tests.bat` | `scripts/test/run-tests.sh` | Builds and runs every automated test (below). `--all`: kepyur's own tests too |
| `Run-Simulator.bat` | `scripts/test/run-simulator.sh` | Play RX with simulated adapters and transmitters (it makes three test transmitters in `rec/` the first time). Its test modes are listed at the top of the script |
| `Test-Watchdog.bat` | | The real Play RX (`run\`) crashes, freezes or throws on purpose 30 s after it starts; it must come back by itself, in front, where its windows were |
| `Run-PlayRX-With.bat` | | `run\PlayRX.exe` with radio settings that are not in the app (`WSDR_URB_DEPTH=256` ...), for trying things out; the list is in the script. Needs an adapter |
| `Collect-Diagnostics.bat` | `scripts/test/collect-diagnostics.sh` | One zip for a bug report in `diag/`: the logs and settings (passwords, keys and addresses taken out), the adapters' driver and USB speed, Play RX's crashes in Windows' event log, the PC and its load |

The automated tests (`tests/`, CMake target `playrx_tests`, `ctest -L playrx`; the build scripts run all but the slow
one on every build):

| Test | What it checks |
|---|---|
| `playrx_combine` | The two-antenna combiner |
| `playrx_stderr_log` | `radio-log.txt`: the radio libraries' lines, stamped. On Windows for real (every way they write, and a burst of 2000 lines); elsewhere the line splitting |
| `playrx_stream_bench` | The 8812BU stream's bank loop (wifi-sdr with Play RX's patches) against a fake chip: late, lost, short and overwritten banks, the chip's skips, the USB 3 stall and packets the chip freed from it, refused and timed-out gain transfers, at 20 and 40 MS/s |
| `playrx_watchdog` | Windows, about 20 s ("slow"): copies of a test program crash, freeze and throw, and each must be started again with the right reason and arguments; one running fine must be left alone, and one past the restart budget must not come back |

### Developing

- **The logs:** `log.txt` in the data folder (Windows `%APPDATA%\Play RX`, macOS `~/Library/Application
  Support/Play RX`, Linux `~/.local/share/play-rx` or the service's), the previous run's in `log.prev.txt`; the
  simulator writes `log.sim.txt`. The Log page and `http://localhost:8090/api/log` show the same lines (the last
  500). Each status line has both antennas' levels: *moving* (signal and noise) and *standing* (the DC left over),
  dBFS. A dropout reads as: levels falling over seconds (range), noise at the receiver's floor (transmitter off:
  static on screen), or the moving level gone at once, flat (a deaf receiver: black, no noise). On Windows the radio
  libraries' own messages (wifi-sdr, devourer, libusb) are in `radio-log.txt` beside it, each line with its time.
- **The simulator's test modes** (environment variables for `PlayRX_sim`; `Run-Simulator.bat` / `run-simulator.sh`):
  - `PLAYRX_SIM_DEAF=S`: from S seconds in, both antennas go deaf (a standing level, almost nothing moving, as the
    8812BU did in flight) until the radio is reprogrammed; then again S seconds later. With
    `PLAYRX_SIM_DEAF_STUBBORN=1` only reopening the adapter ends it. The log shows how fast the picture comes back.
  - `PLAYRX_SIM_DCF=0`: without the adapter's DC filter (the simulator has it by default, 5.6 us, so the blind
    spot shows where the tuning sits near the carrier: Tune beside the channel off, for one).
  - `PLAYRX_SIM_20=fold|avg`: 20 MS/s folded (the adapter without its 20 MHz filter) or averaged (this simulator
    before); otherwise as the 20 MHz receive filter setting says.
  - `--sim-two-antennas` (a command-line option): path B a second video antenna with its own fading, for diversity;
    `--sim-snr DB` the signal-to-noise ratio.
- **Contributing a fix to the radio libraries** (wifi-sdr, devourer, libusb): they are upstream's at
  the commits kepyur records, with the patches in `patches/` put on by `scripts/prepare-source.sh`
  ([patches/README.md](patches/README.md)). Add a case to `tests/stream_bench` when it changes the stream.
- **Contributing to HDZero support:** your own work, from your own recordings or from public documentation. Nothing
  confidential, no one else's firmware, no support for encrypted video. Code has to be under a licence that fits GPL-2.0;
  GPL-3.0-only code (hdzero-vtx, for one) does not.
- **The adapter's on-chip programs** (small MIPS programs that run on the adapter's own CPU) come prebuilt in
  `fw/prebuilt-fw`; a build stops if they are not of wifi-sdr's source as it is, and `scripts/build-fw.sh` makes them
  again. To assemble them in the build instead: `scripts/setup-msys2.sh --mipsel`, then
  `cmake -S . -B build -G Ninja -DARX_ASSEMBLE_FW=ON -DMIPS_AS=/opt/mipsel/bin/mipsel-linux-gnu-as -DMIPS_LD=/opt/mipsel/bin/mipsel-linux-gnu-ld -DMIPS_OBJCOPY=/opt/mipsel/bin/mipsel-linux-gnu-objcopy`.
- **A release:** bump `VERSION` and commit; `scripts\Build-Installer.bat` (Windows: the installer and the source package),
  `scripts/build-mac.sh` (macOS) and `scripts/make-source.sh` (the source package alone) put their files in `dist/`.

## Licence

Play RX is free software under the **GNU General Public License, version 2** ([LICENSE](LICENSE)), as required by
wifi-sdr and devourer, which it is built on. It comes with no warranty. Built with:

| Component | Licence |
|---|---|
| [kepyur](https://github.com/gilankpam/kepyur) (decoder, radio) | GPL-2.0 |
| [fpvDROID](https://github.com/Auburn/fpvDROID) (the analog and HDZero decoders, as kepyur carries them) | GPL-2.0 |
| [HDZero Goggle project](https://github.com/hd-zero/hdzero-goggle) (the layout of the on-screen text rows) | MIT |
| [wifi-sdr](https://github.com/gilankpam/wifi-sdr) (raw samples from the adapter) | GPL-2.0-only |
| [devourer](https://github.com/OpenIPC/devourer) (userspace Realtek USB driver) | GPL-2.0 |
| [libusb](https://libusb.info) | LGPL-2.1 |
| [libwdi](https://github.com/pbatard/libwdi) (driver setup in the Windows installer) | LGPL-3.0 |
| [webview](https://github.com/webview/webview) (the window: Microsoft Edge WebView2 on Windows, WKWebView on macOS) | MIT |
| [libjpeg-turbo](https://libjpeg-turbo.org) (macOS, Linux) | IJG / BSD-style |
| winpthreads (MinGW-w64 runtime, Windows) | MIT-style |

devourer contains Realtek's firmware for its Wi-Fi chips (as C arrays). Three end up inside the Play RX program: RTL8822B
(the one the adapters here use), RTL8822C and RTL8822E. That firmware is Realtek's, not covered by Play RX's licence; it
is distributed as devourer distributes it, unchanged. See
[NOTICE.txt](NOTICE.txt).
