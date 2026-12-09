import sys; import os; sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import *
from cma import cma2
x = load(os.environ.get('RF_SIGNAL', 'clean6.cs16'), n=1_600_000)
N = len(x); t = np.arange(N)/FS_IN
def path(x, taps):
    y = np.zeros_like(x)
    for d, g, fd in taps:  # delay (40 MS/s samples), gain, Doppler Hz
        y[d:] += (g*np.exp(2j*np.pi*fd*t[d:])).astype(np.complex64) * x[:N-d]
    return y
def mrc_blocks(a, b, blk=1024):
    out = np.empty_like(a); pw = None
    for i in range(0, len(a), blk):
        A, B = a[i:i+blk], b[i:i+blk]; c = np.vdot(B, A)
        w = np.array([np.sqrt(np.mean(abs(A)**2)), np.sqrt(np.mean(abs(B)**2))*np.exp(1j*np.angle(c))])
        pw = w if pw is None else 0.7*pw + 0.3*w
        out[i:i+blk] = pw[0]*A + pw[1]*B
    return out
REFS = {}
def best_score(d20):
    best = None
    for k in range(0, 16):
        if k not in REFS:
            xs = np.concatenate([np.zeros(k, np.complex64), x[:N-k]]); REFS[k] = video(disc_plain(chan(front(xs))))
        sc = score(d20, REFS[k], slice(60000, -2000))
        if best is None or sc[0] > best[0]: best = sc
    return best
def now(A, B):  # today's chain: flat MRC at 40 MS/s, halfband, channel filter, discriminator
    return best_score(video(disc_plain(chan(front(mrc_blocks(A, B))))))
def new(A, B, n=7, mu=0.01, K=1):
    a, b = front(A).astype(np.complex64), front(B).astype(np.complex64)
    s = np.sqrt(np.mean(abs(a[:4096])**2) + np.mean(abs(b[:4096])**2))
    c = np.vdot(b[:4096], a[:4096]); wb0 = np.exp(1j*np.angle(c))
    y = cma2(a/s, b/s, n, mu, K, 1.0+0j, complex(wb0))
    return best_score(video(disc_plain(chan(y))))

from cma import mrc_weights20, apply_w
def newpre(A, B, n=7, mu=0.05, K=1, blk=512):
    a, b = front(A).astype(np.complex64), front(B).astype(np.complex64)
    wa, wb = mrc_weights20(a, b, blk)
    a2, b2 = apply_w(a, b, wa, wb, blk)   # flat MRC done first: each path co-phased, the pair at unit power
    y = cma2(a2, b2, n, mu, K, 1.0+0j, 1.0+0j)
    return best_score(video(disc_plain(chan(y))))
def mrc20(A, B, blk=512):
    a, b = front(A).astype(np.complex64), front(B).astype(np.complex64)
    wa, wb = mrc_weights20(a, b, blk); a2, b2 = apply_w(a, b, wa, wb, blk)
    return best_score(video(disc_plain(chan(a2+b2))))

