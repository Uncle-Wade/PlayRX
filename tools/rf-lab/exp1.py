import sys; import os; sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import *
x = load(os.environ.get('RF_SIGNAL', 'clean6.cs16'))
rng = np.random.default_rng(1)
y0 = chan(front(x))
methods = {
 'plain': disc_plain,
 'plain+box2': lambda y: np.convolve(disc_plain(y), np.ones(2)/2, 'same'),
 'weighted L2': lambda y: disc_w(y, 2),
 'weighted L3': lambda y: disc_w(y, 3),
 'weighted L4': lambda y: disc_w(y, 4),
}
refs = {m: video(f(y0)) for m, f in methods.items()}
print("CNR(dB) " + " ".join(f"{m:>18}" for m in methods))
for cnr in [3, 5, 7, 9, 11, 13, 16]:
    y = chan(front(add_noise(x, cnr, rng)))
    row = []
    for m, f in methods.items():
        s, c = score(video(f(y)), refs[m]); row.append(f"{s:6.1f}dB {c:6d}clk")
    print(f"{cnr:5d}   " + " ".join(f"{r:>18}" for r in row))
# detail cost: response at 3.58 MHz of each smoothing
for L in (2,3,4):
    h = np.ones(L)/L; w,H = ss.freqz(h, worN=[3.58e6], fs=FS); print(f"box{L} at 3.58 MHz: {20*np.log10(abs(H[0])):.2f} dB")
