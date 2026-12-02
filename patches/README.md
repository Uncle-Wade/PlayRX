# Patches to the third-party code

`third_party/kepyur` is a git submodule (kepyur, with its own submodules wifi-sdr, devourer and libusb). Git
records only which upstream commit each one is at; this project's changes to them live here. Apply them to a
fresh checkout (after `git submodule update --init --recursive`):

| Patch | Apply in | What |
|---|---|---|
| `kepyur-0001-comb-luma.patch` … `kepyur-0008-two-core-decode.patch` (in order, then 0009 … below) | `third_party/kepyur` | video decoder: comb filter, sparkle repair, adaptive comb, smooth lines, low latency (line sink, pictures built on their own thread); log format checking on MinGW; HD / Sharp OSD picture per front end (PictureOpts: steady-picture denoise, channel filter, clean OSD colour, still weave); weave field order fixed; two-core decoding (the per-sample filters on one thread, the rest on a second) and denormals flushed to zero |
| `kepyur-0009-vertical-flywheel.patch` | `third_party/kepyur` | Vertical flywheel: once locked (three fields in a row at the standard length, the two making one frame), fields start a fixed 262/263 (312/313) lines apart with alternating parity, like a TV's vertical countdown, so a vsync lost in a fade no longer drops the field (stutter) and a noisy vsync, seen half a line late, no longer starts it on the wrong line (jump); three vsyncs in a row off the grid, one field apart, move the grid. `FrontEnd::gap()` (called by `src/radio` when samples were lost before a block: a PC falling behind) drops the half-drawn field and the vertical lock, so the picture drops frames instead of rolling. Bench: `kp_replay --fades N --fade-ms MS --fade-db DB --drops N --drop-gap`; field counters in `DecoderStats` |
| `kepyur-0010-tight-lines-sticky-lock.patch` | `third_party/kepyur` | Two switches (Settings → Picture, off by default). Tight line tracking (`set_tight_lines`): once 32 lines in a row have found their hsync near the prediction, an hsync is taken only within +-2 % of a line of it and at about the right width, its edge placed between samples, moving the line start 15 % of the way (normally +-8 %, 60 %); any break goes back to normal. Sticky lock (`set_sticky_lock`): on losing a properly held picture, the line and field grids keep running up to 5 s (picture or wall time) instead of re-acquiring. Lines just after a gap don't count against the lock (switches on or off). Bench: `kp_replay --tight --sticky --dropout-every S --dropout-ms MS` |
| `wifi-sdr-0001-windows.patch`, then `wifi-sdr-0002-fixed-gain-20mhz.patch` | `third_party/kepyur/third_party/wifi-sdr` | 0002: with fixed gain (CCA off) the 8812BU at 20 MS/s tunes a 20 MHz channel again (upstream 8ca1a9f's 40 MHz channel only with the chip AGC: it let twice the band and its noise in). 0001: Windows streaming, late banks behind a USB hub, centre hint, firmware table offload (fast bring-up), late banks dropped mid-run instead of a restart; from fpvDROID (Auburn/fpvDROID#7): USB 3 C2H wedge freed in place by the onboard program, freed packets put back together, late banks skipped, 10 ms restart pause; Play League: `set_usb3_recovery()` turns the in-place recovery on for every platform (default on). **Applies to wifi-sdr 9433c1f** (check it out first) |
| `devourer-0001-windows-usb.patch` | `third_party/kepyur/third_party/wifi-sdr/external/devourer` | synchronous EP0 writes, retries, circuit breaker |
| `libusb-0001-winusb-raw-io.patch` | `third_party/kepyur/third_party/libusb` | WinUSB RAW_IO (Windows only) |

    cd third_party/kepyur && git apply ../../patches/kepyur-000*.patch
    cd third_party/wifi-sdr && git fetch origin && git checkout 9433c1f && git apply ../../../../patches/wifi-sdr-000*.patch
    cd external/devourer && git apply ../../../../../../patches/devourer-0001-windows-usb.patch
    cd ../../../libusb && git apply ../../../../patches/libusb-0001-winusb-raw-io.patch

Regenerate one after changing that code: `git -C <submodule> diff --ignore-submodules > patches/<name>.patch`.
