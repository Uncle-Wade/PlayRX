import sys; import os; sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from lib import *
from cma import cma2s, mrc_pre40, pick_ripple
HP = ss.firwin(15, [6e6, 9.5e6], pass_zero=False, fs=FS)
xs = x[:900_000]
def path2(xx, taps, tt):
    y = np.zeros_like(xx)
    for d, g, fd in taps:
        y[d:] += (g*np.exp(2j*np.pi*fd*tt[d:])).astype(np.complex64) * xx[:len(xx)-d]
    return y
REF2 = {}
def score2(d20):
    best = None
    for k in range(0, 16):
        if k not in REF2:
            s_ = np.concatenate([np.zeros(k, np.complex64), xs[:len(xs)-k]]); REF2[k] = video(disc_plain(chan(front(s_))))
        sc = score(d20, REF2[k], slice(60000, -2000))
        if best is None or sc[0] > best[0]: best = sc
    return best
def now2(A, B): return score2(video(disc_plain(chan(front(mrc_blocks(A, B))))))
def g40(A, B, on, off, mu=0.02):
    a2, b2 = mrc_pre40(A.astype(np.complex64), B.astype(np.complex64), 1024)
    yc = cma2s(a2, b2, 7, 2, mu, 2)
    ym = np.concatenate([np.zeros(6, np.complex64), (a2+b2)[:len(a2)-6]]).astype(np.complex64)
    ymd, ycd = front(ym).astype(np.complex64), front(yc).astype(np.complex64)
    yd, frac, rip = pick_ripple(ymd, ycd, 256, 16, 4e6, FS, 40.0, on, off, 7.5e6, 8.0, False, HP)
    return score2(video(disc_plain(chan(yd)))), frac
tt = np.arange(len(xs))/FS_IN
classes = [
 ("no echo 6-12 dB",        lambda r: (r.uniform(6,12), [(0,1,0)], [(0,1,0)])),
 ("flat fade 100-400 Hz",   lambda r: (r.uniform(8,14), [(0,.7,0),(0,.7,r.uniform(-400,400))], [(0,.7,0),(0,.7,r.uniform(-400,400))])),
 ("weak echo .2-.5, static",lambda r: (r.uniform(12,20), [(0,1,0),(r.integers(2,7),r.uniform(.2,.5),0)], [(0,1,0),(r.integers(2,7),r.uniform(.2,.5),0)])),
 ("strong echo .8-1.2 static",lambda r: (r.uniform(12,20), [(0,1,0),(d:=r.integers(2,7),r.uniform(.8,1.2),0)], [(0,1,0),(d,r.uniform(.8,1.2),0)])),
 ("strong echo slow 20-80Hz",lambda r: (r.uniform(12,20), [(0,1,0),(d:=r.integers(2,7),r.uniform(.8,1.2),r.uniform(20,80))], [(0,1,0),(d,r.uniform(.8,1.2),-r.uniform(20,80))])),
 ("strong echo 100-300 Hz", lambda r: (r.uniform(9,16), [(0,1,0),(d:=r.integers(2,7),r.uniform(.8,1.2),r.uniform(100,300))], [(0,1,0),(d,r.uniform(.8,1.2),-r.uniform(100,300))])),
 ("strong echo 300-800 Hz", lambda r: (r.uniform(9,16), [(0,1,0),(d:=r.integers(2,7),r.uniform(.8,1.2),r.uniform(300,800))], [(0,1,0),(d,r.uniform(.8,1.2),-r.uniform(300,800))])),
 ("two echoes static",      lambda r: (r.uniform(12,20), [(0,1,0),(r.integers(1,4),r.uniform(.4,.8),0),(r.integers(5,10),r.uniform(.4,.8),0)], [(0,1,0),(r.integers(1,4),r.uniform(.4,.8),0),(r.integers(5,10),r.uniform(.4,.8),0)])),
]
rng = np.random.default_rng(11)
cfgs = [(4.0, 2.5), (6.0, 4.0)]
print(f"{'class (6 draws)':28s} | {'now':>16s} | " + " | ".join(f"{'gate on>'+str(o)+'dB':>22s}" for o,_ in cfgs))
tot = {k: [0,0] for k in ['now'] + [str(c) for c in cfgs]}
for name, gen in classes:
    acc = {k: [] for k in tot}
    for draw in range(6):
        cnr, ta, tb = gen(rng)
        ta = [(int(d), g*np.exp(1j*rng.uniform(0,2*np.pi)), fd) for d, g, fd in ta]
        tb = [(int(d), g*np.exp(1j*rng.uniform(0,2*np.pi)), fd) for d, g, fd in tb]
        A = add_noise(path2(xs, ta, tt), cnr, rng); B = add_noise(path2(xs, tb, tt), cnr, rng)
        acc['now'].append(now2(A, B) + (0,))
        for c in cfgs:
            (s, k), fr = g40(A, B, *c); acc[str(c)].append((s, k, fr))
    line = f"{name:28s} | "
    for key in acc:
        v = np.array(acc[key], dtype=float)
        line += f"{v[:,0].mean():5.1f}dB {v[:,1].mean():6.0f}c" + (f" {v[:,2].mean()*100:3.0f}%" if key != 'now' else '') + " | "
        worst = (np.array(acc[key])[:,0] - np.array(acc['now'])[:,0]).min()
        if key != 'now': line = line[:-3] + f" w{worst:+.1f} | "
    print(line, flush=True)
