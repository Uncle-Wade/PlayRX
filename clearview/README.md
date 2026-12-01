# ClearView-style fixes for Play RX

Work in progress on this branch: changes to Play RX's analog video decoder (kepyur) aimed at the things an Iftron
ClearView receiver does well, kept as patches in `../patches/` like Play RX's own.

| Patch | What | Status |
|---|---|---|
| `kepyur-0009-vertical-flywheel.patch` | Vertical flywheel: steady field timing through fades and noisy vsyncs | Done, bench tested; flight testing |
| (next) | Tighter horizontal line tracking (fewer jaggies / torn lines in noise) | Planned |
| (next) | Sticky lock: hold timing for ~5 s through a dropout instead of re-acquiring | Planned |
| (next) | Steadier picture levels (brightness) through fades and noise | Planned |

## Vertical flywheel (0009)

Before: a field started only when a vsync was detected. A fade that hid the vsync dropped the field (stutter), and
noise could make the vsync show half a line late, so the field started on the wrong line with the wrong parity
(the picture jumps).

After: once three fields in a row have come at the standard length (and the two together make a frame, 525 / 625
lines), field timing runs on its own clock, the way a TV's vertical countdown does: fields alternate and start a
fixed number of lines apart. A detected vsync only confirms it. Three vsyncs in a row off the grid, one field apart,
mean the picture really moved, and the grid moves onto them.

Bench: Play RX's synthetic transmitter (`gen_testsignal`, 2 s NTSC), decoded with `kp_replay` with added noise
(`--cnr`) and deep fades (`--fades`, `--fade-ms`, 30 dB deep). Fields delivered (of ~116 possible after
acquisition) / fields that started on the wrong line:

| Signal | Before | After |
|---|---|---|
| Clean (20 dB CNR) | 116 / 0 | 116 / 0 |
| 9 dB CNR | 114 / 2 | 116 / 0 |
| 7 dB CNR | 114 / 2 | 116 / 0 |
| 6 dB CNR | 88 / 21 | 108 / 5 |
| 5 dB CNR | 37 / 23 | 80 / 13 |
| 20 dB, 20 fades/s up to 3 ms | 113 / 3 | 116 / 0 |
| 20 dB, 60 fades/s up to 3 ms | 109 / 6 | 114 / 1 |
| 20 dB, 30 fades/s up to 8 ms | 103 / 13 | 116 / 0 |
| 12 dB, 40 fades/s up to 5 ms | 106 / 7 | 115 / 1 |
| 9 dB, 60 fades/s up to 8 ms | 95 / 17 | 114 / 2 |

The ones left after are before the first lock, in the noisiest signals.

## Building on Windows

Install [MSYS2](https://www.msys2.org) (default `C:\msys64`), then double-click `Build-PlayRX.bat` in this folder.
It updates MSYS2, installs the toolchain, downloads Play RX's release source package (all libraries and Play RX's
own patches in place), applies the patches from `../patches/kepyur-0009…`, builds, and puts a ready-to-run copy in
`run\PlayRX.exe`. The log goes to `build-log.txt`. (It uses the release package rather than a git checkout because
the wifi-sdr commit the main README pins, 9433c1f, isn't in the public wifi-sdr repository.) Close any other Play RX first: one program per adapter.

## Bench (Linux / macOS / MSYS2)

    # in third_party/kepyur, with patches 0001 … 0009 applied
    cmake -S native -B build -G Ninja -DKEPYUR_RADIO=OFF && cmake --build build
    g++ -O2 -std=c++20 ../../tools/gen_testsignal.cpp -o build/gen_testsignal
    build/gen_testsignal ts --frames 60 --cnr 30
    build/kp_replay ts.cs16 --cnr 9 --fades 60 --fade-ms 8
