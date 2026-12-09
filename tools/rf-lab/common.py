import os
import numpy as np, scipy.signal as ss
FS_IN, FS = 40e6, 20e6
def load(path, n=1_600_000, off=400_000):
    a = np.fromfile(path, dtype=np.int16, count=2*(n+off))[2*off:].astype(np.float32)
    x = (a[0::2] + 1j*a[1::2]).astype(np.complex64)
    return x / np.sqrt(np.mean(np.abs(x)**2))
def add_noise(x, cnr_db, rng, bw=18e6):
    npow = 10**(-cnr_db/10) * FS_IN / bw  # noise over the whole 40 MHz, CNR counted in 18 MHz
    return x + np.sqrt(npow/2)*(rng.standard_normal(len(x)) + 1j*rng.standard_normal(len(x))).astype(np.complex64)
HB = ss.firwin(23, 0.5)  # halfband-ish /2
def front(x):  # 40 -> 20 MS/s
    return ss.lfilter(HB, 1, x)[::2]
def chan_taps(width_mhz, fs=FS, n=23):
    fc = 0.5e6*width_mhz/fs; k = np.arange(n)-(n-1)/2
    win = np.blackman(n); h = np.where(k==0, 2*fc, np.sin(2*np.pi*fc*k)/(np.pi*k+1e-30))*win
    return h/h.sum()
def chan(y, width=10.0):
    return ss.lfilter(chan_taps(width), 1, y)
K = FS/(2*np.pi)/1e6
def disc_plain(y):
    p = y[1:]*np.conj(y[:-1]); return np.angle(p)*K
def disc_w(y, L):
    p = y[1:]*np.conj(y[:-1]); s = np.convolve(p, np.ones(L), 'same'); return np.angle(s)*K
VLP = ss.firwin(41, 4.5e6, fs=FS)
def video(d): return ss.lfilter(VLP, 1, d)
def score(out, ref, sl=slice(2000, -2000)):
    e = out[sl]-ref[sl]
    snr = 10*np.log10(np.var(ref[sl])/np.var(e))
    clicks = int(np.sum(np.diff((np.abs(e) > 2.0).astype(int)) == 1))
    return snr, clicks
