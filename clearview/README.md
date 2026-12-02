# ClearView-style fixes for Play RX

Work in progress on this branch: changes to Play RX's analog video decoder (kepyur) aimed at the things an Iftron
ClearView receiver does well, kept as patches in `../patches/` like Play RX's own.

| Patch | What | Status |
|---|---|---|
| `kepyur-0009-vertical-flywheel.patch` + `src/radio` | Vertical flywheel: steady field timing through fades and noisy vsyncs; frames dropped cleanly (no rolling, no split picture) when the PC falls behind | Done, bench tested; flight testing |
| `kepyur-0010-tight-lines-sticky-lock.patch` | Tight line tracking (Settings → Picture, off by default) | Done, bench tested |
| `kepyur-0010-tight-lines-sticky-lock.patch` | Sticky lock: line and field timing held up to 5 s through a lost picture (Settings → Picture, off by default) | Done, bench tested |
| `kepyur-0012-avx2-at-run-time.patch` | AVX2 / FMA for everyone whose PC supports it, picked at run time (Settings → Receivers, on) | Done, bench tested |
| `kepyur-0011-faster-decoding.patch` + build | Lighter decoding and live view: same picture, less CPU (higher frame rate, less latency, longer battery) | Done, bench tested |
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

## When the PC falls behind (sample drops)

When decoding can't keep up, Play RX drops blocks of samples to stay live. The decoder used to carry on counting
lines across the hole, so the picture rolled, and with the first version of the flywheel it could stay split at a
wrong height (the blanking bar mid-screen) because its "vsync seen off the grid" count was reset every field.

Now the radio marks every block that follows lost samples (a bank missing from the USB stream, or blocks dropped
from the decode queue) and calls `FrontEnd::gap()`. The decoder then drops the half-drawn field (the last whole
picture stays up), lets go of the vertical lock, and starts the next field afresh at the next vsync. Under load you
see a lower frame rate, not a rolling or split picture. Separately, the off-grid count is only reset by a vsync
that confirms the grid, so a grid that is wrong for any other reason moves back within three fields.

Bench: 6 s synthetic signal, 20 dB CNR, bursts of 1 to 6 blocks (about 1.6 ms each) lost at random; frames whose
picture sits at the wrong height (row-profile match against a clean decode):

| Drops | Stock Play RX | First flywheel (merged #1) | Now |
|---|---|---|---|
| 2 bursts/s | 8 of 352 | 313 of 352 (stuck) | 0 of 342 |
| 8 bursts/s | 22 of 330 | 329 of 337 (stuck) | 0 of 287 |

(`kp_replay --drops N --drop-gap`; without `--drop-gap` the off-grid fix alone gets the picture back within 3 to
6 frames of each burst.)

## Tight line tracking and sticky lock (0010, both switches in Settings → Picture)

**Tight line tracking.** The line grid normally takes any hsync within +-8 % of a line of where it is due and moves
the line start 60 % of the way to it, so a noise pulse or a ragged edge in a weak picture shifts that line sideways
(jaggies, torn lines). With the switch on, once 32 lines in a row have found their hsync close to the prediction,
an hsync is taken only within +-2 % of the prediction and at about the right width (3.6 to 5.9 us), its edge is
placed between samples, and it moves the line start 15 % of the way. Any break (8 lines in a row with no hsync,
a re-phase, a gap, a re-acquire) goes straight back to the normal tracking.

Bench, spread of the bar edges from row to row (robust sigma, px; 0.45 px on a clean signal):

| Signal | Normal | Tight |
|---|---|---|
| 12 dB CNR | 0.88 | 0.17 |
| 9 dB CNR | 1.09 | 0.44 |
| 7 dB CNR | 1.61 | 1.38 |
| 20 dB, 30 fades/s up to 3 ms | 0.47 | 0.08 |

**Sticky lock.** Losing the picture (fewer than 40 % of two fields' lines finding their hsync) normally starts a new
acquisition: 60 ms of samples, then a vsync, with nothing new on screen meanwhile. With the switch on, after a picture
that was properly held (80 % of lines locked), the line and field grids keep running for up to 5 s (picture time or
wall time, whichever ends first): snow on the grid, then the picture back in place the moment the signal returns.
No picture by then: a normal re-acquire.

Bench, 6 s, the signal gone for 300 ms every 2 s: normal 293 good frames, 3 re-acquires; sticky 304, none.

**When the PC falls behind.** Lines lost to dropped samples no longer count against the lock (for 32 lines after
each gap, switches on or off), so heavy drops can't make the decoder think the signal is gone and re-acquire; the
gap also drops tight tracking back to normal until the lines are found again, and the sticky hold's 5 s also ends on
wall time. Bench with both switches on, 30 bursts of drops per second: 0 frames at the wrong height, no loss, no
re-acquire.

## Lighter decoding (0011, and the Windows build)

Same picture, less work per second of video:

- **Filters in runs (0011).** The per-sample filters (sync, brightness, comb, adaptive comb) and the colour mixing now
  run over a run of samples with their state in locals; through members, every store to a picture ring might have
  changed that state, so each filter reloaded and stored it every sample. Within 1-2 levels of the old picture (the
  comb's line delay is now taken per 256 samples instead of per sample).
- **Smooth lines (0011).** Each field row's brightness is worked out once instead of five times for every pixel on the
  two lines around it, the motion of the three rows around a line once, and the middle of each line without edge
  checks. Bit-identical.
- **Sharp OSD (0011).** The brightest / darkest of each pixel's neighbours in a pass of fixed width the compiler
  vectorises. Bit-identical.
- **AVX2 / FMA at run time (0012).** The heavy loops (demodulator, filters, colour, line drawing, smooth lines, sharp
  OSD, denoise) are in the program twice: for any x86-64 CPU, and with AVX2 / FMA. At start-up the decoder checks
  CPUID for AVX, FMA and AVX2 and XGETBV for the operating system's AVX state; only if all of that is there, and the
  switch "Faster decoding on newer processors" (Settings → Receivers, on by default) allows it, the AVX2 / FMA loops run.
  Older CPUs and ARM run the portable loops, bit-identical to before. One installer for everyone. (`PLAYRX_NATIVE_CPU`
  still builds everything for the build machine's CPU, for whoever wants that.)
- **Live view JPEGs through libjpeg-turbo on Windows, in every build** (`scripts/setup-msys2.sh` and `build-playrx.sh`
  install `mingw-w64-ucrt-x86_64-libjpeg-turbo`; it is linked in statically, so the installer has nothing more to ship).
  Straight from the decoder's pixels, one compressor per thread, and libjpeg-turbo picks its SIMD code for the CPU it
  runs on (SSE2 to AVX2), so the same installer is fast on every PC. WIC built a new encoder and converted every
  picture to 24-bit first; it stays as the fallback (a build without the library, or libjpeg-turbo ever failing).

Bench, decoder CPU per second of video with Play RX's default picture (smooth lines, clean OSD edges, sharp OSD;
`kp_replay --app`, one core of the test machine):

| | Demod | Decode | Total |
|---|---|---|---|
| Before | 106 ms | 911 ms | 1017 ms |
| 0011 | 107 ms | 738 ms | 845 ms (-17 %) |
| 0011 + 0012, AVX2 / FMA picked at run time | 75 ms | 655 ms | 730 ms (-28 %) |

## Building on Windows

Install [MSYS2](https://www.msys2.org) (default `C:\msys64`), then double-click `Build-PlayRX.bat` in this folder.
It updates MSYS2, installs the toolchain, downloads Play RX's release source package (all libraries and Play RX's
own patches in place), puts this checkout's Play RX code (`src`, `web`) over it, applies the patches from
`../patches/kepyur-0009…`, builds, and puts a ready-to-run copy in
`run\PlayRX.exe`. The log goes to `build-log.txt`. (It uses the release package rather than a git checkout because
the wifi-sdr commit the main README pins, 9433c1f, isn't in the public wifi-sdr repository.) Close any other Play RX first: one program per adapter.

## Bench (Linux / macOS / MSYS2)

    # in third_party/kepyur, with patches 0001 … 0009 applied
    cmake -S native -B build -G Ninja -DKEPYUR_RADIO=OFF && cmake --build build
    g++ -O2 -std=c++20 ../../tools/gen_testsignal.cpp -o build/gen_testsignal
    build/gen_testsignal ts --frames 60 --cnr 30
    build/kp_replay ts.cs16 --cnr 9 --fades 60 --fade-ms 8
