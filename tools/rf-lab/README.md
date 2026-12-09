# RF lab: what was tried on the receive chain, and what it measured

Python prototypes (numpy, scipy, numba) of front-end ideas, measured before any of them went into Play RX. Each
models the chain as Play RX has it: halfband 40 → 20 MS/s, kepyur's channel filter (23 taps, 10 MHz), the
discriminator, a 4.5 MHz video low-pass. Each is scored against the same clean signal through the same chain:
video-band SNR, and "clicks" (error bursts over 2 MHz).

Signal: `gen_testsignal OUT --cnr 200 --dev 6` (75 % bars, NTSC, 6 MHz peak-to-peak, about a real VTX's swing).
Run any script with `RF_SIGNAL=OUT.cs16 python3 <script>.py`.

## Results (2026-12-09)

| Idea | Script | Result | Shipped |
|---|---|---|---|
| Amplitude-weighted discriminator (threshold extension: `arg(Σ y[n] y*[n-1])` over 2-4 samples) | `exp1.py` | Its gain is the smoothing, not the weighting: L=2 6.9 dB vs 6.3 dB for plain + the same smoothing at 3 dB CNR, equal above 5 dB. The smoothing costs colour (-1.5 dB at 3.58 MHz for L=2). kepyur's adaptive channel filter already takes the threshold gain FPV's low modulation index allows. | No |
| Blind CMA multipath equalizer, 2 antennas × 7 taps (±75 ns at 40 MS/s, taps every 2nd sample), behind the flat combiner | `cma.py`, `mc.py`, `mc3.py` | Big wins on some static echoes (one draw 8.0 → 16.6 dB, clicks 2157 → 1), but over random echo phases (6 draws per class) it averages +0.3 to +2 dB with worst draws -1 to -5.5 dB. Even an oracle picking the better of the two streams per draw averages only +0.3 to +3.4 dB: with two antennas the flat combiner already fills most notches. Every runtime judge tried has a bias: envelope flatness and above-band noise are what CMA itself minimises; click counts miss its error bursts on moving echoes. | No |
| Gate for the equalizer: the received envelope binned by instantaneous frequency (the FM carrier sweeps the band with the picture, so this is \|H(f)\|² of the channel, for free) | `cma.py` (`pick_ripple`) | An honest detector: 0.1-0.6 dB of ripple with no echo at any CNR, 4-15 dB with strong echoes; the equalizer stays out of echo-free channels exactly (same score to 0.1 dB). | Detector only in this lab |
| Frequency-indexed MRC (antenna weights per instantaneous-frequency bin) | `mc2.py` (`fimrc`) | Worse in every echo class, up to -18 dB: weights that change with the instantaneous frequency put a frequency-dependent phase on the carrier, which is what multipath distortion is. Only a filter with memory avoids that. | No |
| Auto gain / clip guard (fpvDROID #29) | `clip.py` | Clipping does hurt: 3 dB over full scale 34 → 22 dB centred, 32 dB with the carrier 5 MHz beside; 10 dB over 11.5 / 24.6 dB. But a real 8812BU at Play RX's 30 dB has headroom: captures at bench range peak at 34-37 % of full scale (−11.5 dBFS median); a VTX switched on next to it −5 dBFS (I/Q peaks ~60 %); noise floor −41 to −45 dBFS. | No (not needed at 30 dB) |

## From a real capture (8812BU, 20 MS/s, 5880 MHz tuned 5 MHz beside, both antennas, 2026-12-05)

- The carrier swung 3.0 to 7.5 MHz from the stream centre (p1-p99): about 4.5 MHz peak-to-peak. White's upper
  colour sideband sits near 11 MHz, past the 20 MS/s stream's edge (10 MHz). So at 20 MS/s with blind spot repair on,
  *Tune beside the channel* now follows fpvDROID's rule (the 5 MHz grid point nearest the channel: on the channel
  itself for grid channels) instead of 5 MHz beside. In the simulator 5 MHz beside had given yellow 82 % and cyan 92 %
  of their colour. Shipped (radio.cpp `offset_centre`).
- Channel response across the swing (envelope binned by instantaneous frequency): a smooth tilt, A +1.1 dB, B +4.2 dB,
  no notches. The tilt makes the combiner's M2M4 estimate read B at 14.6 dB against A's 24.9 (the envelope
  following the picture reads as noise); that only caps an antenna's apparent SNR near 15 dB, where both are clean.
