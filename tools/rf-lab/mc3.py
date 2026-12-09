import sys; import os; sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
exec(open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'mc.py')).read().split("rng = np.random.default_rng(11)")[0])
def run(A, B, on, wild, ron, rstay, tau=8.0):
    a2, b2 = mrc_pre40(A.astype(np.complex64), B.astype(np.complex64), 1024)
    yc = cma2s(a2, b2, 7, 2, 0.02, 2)
    ym = np.concatenate([np.zeros(6, np.complex64), (a2+b2)[:len(a2)-6]]).astype(np.complex64)
    ymd, ycd = front(ym).astype(np.complex64), front(yc).astype(np.complex64)
    yd, frac, rip = pick_ripple(ymd, ycd, 256, 16, 4e6, FS, 40.0, on, on-1.5, wild, tau, False, HP, ron, rstay)
    always = score2(video(disc_plain(chan(ycd))))
    return score2(video(disc_plain(chan(yd)))), frac, always
rng = np.random.default_rng(11)
cfgs = {"wild7.5 r1": (4.0, 7.5e6, 1.0, 1.3), "wild5 r1": (4.0, 5.0e6, 1.0, 1.3), "wild5 r.7": (4.0, 5.0e6, 0.7, 1.0), "wild4 r.7": (4.0, 4.0e6, 0.7, 1.0)}
print(f"{'class (6 draws)':26s} | {'now':>13s} | {'oracle':>6s} | " + " | ".join(f"{k:>23s}" for k in cfgs))
for name, gen in classes:
    nowv = []; orc = []; res = {k: [] for k in cfgs}
    for draw in range(6):
        cnr, ta, tb = gen(rng)
        ta = [(int(d), g*np.exp(1j*rng.uniform(0,2*np.pi)), fd) for d, g, fd in ta]
        tb = [(int(d), g*np.exp(1j*rng.uniform(0,2*np.pi)), fd) for d, g, fd in tb]
        A = add_noise(path2(xs, ta, tt), cnr, rng); B = add_noise(path2(xs, tb, tt), cnr, rng)
        n0 = now2(A, B); nowv.append(n0)
        alw = None
        for k, c in cfgs.items():
            r, fr, alw = run(A, B, *c); res[k].append((r[0], r[1], fr))
        orc.append(max(n0[0], alw[0]))
    nv = np.array(nowv)
    line = f"{name:26s} | {nv[:,0].mean():5.1f}dB {nv[:,1].mean():4.0f}c | {np.mean(orc):5.1f} | "
    for k in cfgs:
        v = np.array(res[k]); d = v[:,0] - nv[:,0]
        line += f"{v[:,0].mean():5.1f} {v[:,1].mean():5.0f}c w{d.min():+.1f} {v[:,2].mean()*100:2.0f}% | "
    print(line, flush=True)
