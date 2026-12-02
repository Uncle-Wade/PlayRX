# Patches to the third-party code

`third_party/kepyur` is a git submodule (kepyur, with its own submodules wifi-sdr, devourer and libusb). Git
records only which upstream commit each one is at; this project's changes to them live here. Apply them to a
fresh checkout (after `git submodule update --init --recursive`):

| Patch | Apply in | What |
|---|---|---|
| `kepyur-0001-comb-luma.patch` … `kepyur-0008-two-core-decode.patch` (in order) | `third_party/kepyur` | video decoder: comb filter, sparkle repair, adaptive comb, smooth lines, low latency (line sink, pictures built on their own thread); log format checking on MinGW; HD / Sharp OSD picture per front end (PictureOpts: steady-picture denoise, channel filter, clean OSD colour, still weave); weave field order fixed; two-core decoding (the per-sample filters on one thread, the rest on a second) and denormals flushed to zero |
| `kepyur-0009-vertical-flywheel.patch` (after 0001 … 0008) | `third_party/kepyur` | ClearView-style vertical flywheel: once locked, fields start on a fixed 262/263 (312/313) line count with alternating parity, so a vsync lost in a fade no longer drops the field and a noisy or false vsync no longer moves it; three consistent off-grid vsyncs re-phase the grid. Bench: `kp_replay --fades N --fade-ms MS --fade-db DB --drops N --drop-gap`, and field-start counters in DecoderStats (`field_bad`, `vfree`, `vconfirm`, `vrephases`). See `clearview/README.md` |
| `kepyur-0010-tight-lines-sticky-lock.patch` (after 0009) | `third_party/kepyur` | Tight line tracking (`set_tight_lines`): once the line timing is steady, hsyncs taken only within +-2 % of the prediction and of about the right width, edge between samples, 15 % correction. Sticky lock (`set_sticky_lock`): on losing a properly held picture, line and field grids keep running up to 5 s instead of re-acquiring. Lines just after a gap don't count against the lock. Bench: `kp_replay --tight --sticky --dropout-every S --dropout-ms MS`. See `clearview/README.md` |
| `kepyur-0011-faster-decoding.patch` (after 0010) | `third_party/kepyur` | Same picture, less CPU: the per-sample filters and colour mixing over runs of samples with their state in locals (`filter_block`, `colour_block`, `decode_block`); smooth lines with each row's brightness worked out once; sharp OSD's neighbour min / max vectorised. Bench: `kp_replay --app` (Play RX's default picture). See `clearview/README.md` |
| `kepyur-0012-avx2-at-run-time.patch` (after 0011) | `third_party/kepyur` | The heavy loops compiled twice (portable and `target("avx2,fma")`), picked at run time by `simd_on()`: CPUID AVX, FMA, AVX2 and the OS's AVX state (XGETBV), and `set_simd()` (Play RX setting, on by default). Portable path bit-identical to 0011; non-x86 builds only have it. `kp_replay --no-simd` |
| `wifi-sdr-0001-windows.patch`, then `wifi-sdr-0002-fixed-gain-20mhz.patch` | `third_party/kepyur/third_party/wifi-sdr` | 0002: with fixed gain (CCA off) the 8812BU at 20 MS/s tunes a 20 MHz channel again (upstream 8ca1a9f's 40 MHz channel only with the chip AGC: it let twice the band and its noise in). 0001: Windows streaming, late banks behind a USB hub, centre hint, firmware table offload (fast bring-up), late banks dropped mid-run instead of a restart; from fpvDROID (Auburn/fpvDROID#7): USB 3 C2H wedge freed in place by the onboard program, freed packets put back together, late banks skipped, 10 ms restart pause; Play League: `set_usb3_recovery()` turns the in-place recovery on for every platform (default on). **Applies to wifi-sdr 9433c1f** (check it out first) |
| `devourer-0001-windows-usb.patch` | `third_party/kepyur/third_party/wifi-sdr/external/devourer` | synchronous EP0 writes, retries, circuit breaker |
| `libusb-0001-winusb-raw-io.patch` | `third_party/kepyur/third_party/libusb` | WinUSB RAW_IO (Windows only) |

    cd third_party/kepyur && git apply ../../patches/kepyur-000*.patch
    cd third_party/wifi-sdr && git fetch origin && git checkout 9433c1f && git apply ../../../../patches/wifi-sdr-000*.patch
    cd external/devourer && git apply ../../../../../../patches/devourer-0001-windows-usb.patch
    cd ../../../libusb && git apply ../../../../patches/libusb-0001-winusb-raw-io.patch

Regenerate one after changing that code: `git -C <submodule> diff --ignore-submodules > patches/<name>.patch`.
