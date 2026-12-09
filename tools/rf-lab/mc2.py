import sys; import os; sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
exec(open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'mc.py')).read().split("rng = np.random.default_rng(11)")[0])
from cma import fimrc
def fi(A, B, nb=24, span=6e6, forget=0.97, smooth=0.5):
    y = fimrc(A.astype(np.complex64), B.astype(np.complex64), nb, span, FS_IN, 1024, forget, smooth)
    return score2(video(disc_plain(chan(front(y)))))
rng = np.random.default_rng(11)
cfgs = {"FI-MRC 24 bins": lambda A,B: fi(A,B), "FI-MRC 16 bins": lambda A,B: fi(A,B,16), "FI-MRC fast": lambda A,B: fi(A,B,24,6e6,0.93)}
print(f"{'class (6 draws)':28s} | {'now':>14s} | " + " | ".join(f"{k:>24s}" for k in cfgs))
for name, gen in classes:
    acc = {k: [] for k in ['now'] + list(cfgs)}
    for draw in range(6):
        cnr, ta, tb = gen(rng)
        ta = [(int(d), g*np.exp(1j*rng.uniform(0,2*np.pi)), fd) for d, g, fd in ta]
        tb = [(int(d), g*np.exp(1j*rng.uniform(0,2*np.pi)), fd) for d, g, fd in tb]
        A = add_noise(path2(xs, ta, tt), cnr, rng); B = add_noise(path2(xs, tb, tt), cnr, rng)
        acc['now'].append(now2(A, B))
        for k, fn in cfgs.items(): acc[k].append(fn(A, B))
    nowv = np.array(acc['now'])
    line = f"{name:28s} | {nowv[:,0].mean():5.1f}dB {nowv[:,1].mean():5.0f}c | "
    for k in cfgs:
        v = np.array(acc[k]); d = v[:,0] - nowv[:,0]
        line += f"{v[:,0].mean():5.1f}dB {v[:,1].mean():5.0f}c w{d.min():+.1f} b{d.max():+.1f} | "
    print(line, flush=True)
