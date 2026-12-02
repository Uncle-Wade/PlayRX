# One-click Windows build

For trying Play RX from this checkout without setting up the full build by hand.

1. Install [MSYS2](https://www.msys2.org) (default `C:\msys64`).
2. Double-click `Build-PlayRX.bat` in this folder.

It updates MSYS2, installs the toolchain, downloads Play RX's release source package (all libraries, with Play RX's
own patches in place), puts this checkout's Play RX code (`src`, `web`) over it, applies the decoder patches from
`../patches/kepyur-0009…`, builds, and puts a ready-to-run copy in `run\PlayRX.exe` (log: `build-log.txt`). Close any
other Play RX first: one program per adapter.

It uses the release package rather than a git checkout because the wifi-sdr commit the main README pins (9433c1f)
isn't in the public wifi-sdr repository.
