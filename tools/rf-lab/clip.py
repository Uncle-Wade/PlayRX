import sys; import os; sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import *
x0 = load(os.environ.get('RF_SIGNAL', 'clean6.cs16'), n=1_000_000)
t = np.arange(len(x0))/FS_IN
def clipiq(y, c): return (np.clip(y.real, -c, c) + 1j*np.clip(y.imag, -c, c)).astype(np.complex64)
print("overdrive  | carrier centred      | carrier 5 MHz beside (tune beside)")
for off in [None]:
    pass
res = {}
for shift in (0.0, 5e6):
    x = (x0*np.exp(2j*np.pi*shift*t)).astype(np.complex64)
    mix = np.exp(-2j*np.pi*shift*t).astype(np.complex64)
    ref = video(disc_plain(chan(front(x*mix))))
    for od in (0, 3, 6, 10, 15, 20):
        c = 10**(-od/20)
        y = add_noise(clipiq(x, c), 30, np.random.default_rng(1))
        res[(shift, od)] = score(video(disc_plain(chan(front(y*mix)))), ref)
for od in (0, 3, 6, 10, 15, 20):
    a = res[(0.0, od)]; b = res[(5e6, od)]
    print(f"{od:3d} dB     | {a[0]:5.1f} dB {a[1]:5d} clk   | {b[0]:5.1f} dB {b[1]:5d} clk")
