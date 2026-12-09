import numpy as np, numba
@numba.njit(cache=True)
def cma2(a, b, ntaps, mu, K, w0a, w0b):
    """2-branch CMA equalizer, n taps each, weights updated every K samples. a, b: complex64 at 20 MS/s, power ~1."""
    n = len(a); out = np.zeros(n, np.complex64)
    wa = np.zeros(ntaps, np.complex64); wb = np.zeros(ntaps, np.complex64)
    c = ntaps//2; wa[c] = w0a; wb[c] = w0b
    pa = 1.0  # smoothed input power, for the normalised step
    for i in range(ntaps-1, n):
        y = 0j
        for t in range(ntaps):
            y += wa[t]*a[i-t] + wb[t]*b[i-t]
        out[i] = y
        if i % K == 0:
            p = y.real*y.real + y.imag*y.imag
            e = y*(p - 1.0)
            nx = 0.0
            for t in range(ntaps):
                nx += abs(a[i-t])**2 + abs(b[i-t])**2
            g = mu*e/(nx + 1e-6)
            for t in range(ntaps):
                wa[t] -= g*np.conj(a[i-t]); wb[t] -= g*np.conj(b[i-t])
    return out

@numba.njit(cache=True)
def mrc_weights20(a, b, blk):
    """per-block flat MRC weights (A, B), as the combiner does (B co-phased to A, amplitude weights), smoothed"""
    nb = len(a)//blk + 1
    wa = np.zeros(nb, np.complex64); wb = np.zeros(nb, np.complex64)
    pa_, pb_ = 1.0, 1.0; pc = 0j; first = True
    for k in range(nb):
        s = k*blk; e = min(len(a), s+blk)
        if e <= s: wa[k] = wa[k-1]; wb[k] = wb[k-1]; continue
        A = a[s:e]; B = b[s:e]
        PA = np.mean(np.abs(A)**2); PB = np.mean(np.abs(B)**2); C = np.sum(A*np.conj(B))/ (e-s)
        if first: pa_, pb_, pc, first = PA, PB, C, False
        else: pa_ = 0.7*pa_+0.3*PA; pb_ = 0.7*pb_+0.3*PB; pc = 0.7*pc+0.3*C
        ph = pc/ (abs(pc)+1e-12)
        g = 1.0/np.sqrt(pa_+pb_+1e-12)
        wa[k] = np.sqrt(pa_)*g/np.sqrt(pa_+pb_+1e-12)**0 ; wb[k] = np.sqrt(pb_)*ph*g
        wa[k] = np.sqrt(pa_)/(pa_+pb_+1e-12); wb[k] = np.sqrt(pb_)*ph/(pa_+pb_+1e-12)
    return wa, wb

@numba.njit(cache=True)
def apply_w(a, b, wa, wb, blk):
    n = len(a); oa = np.empty(n, np.complex64); ob = np.empty(n, np.complex64)
    for i in range(n):
        k = i//blk
        oa[i] = wa[k]*a[i]; ob[i] = wb[k]*b[i]
    return oa, ob

@numba.njit(cache=True)
def pick(ym, yc, blk, on_ratio, off_ratio, alpha):
    """per block: the CMA stream where its envelope is flatter than the flat-MRC one's (dispersion
    var|y|^2 / mean^2), with hysteresis; the carrier phase carried through each change"""
    n = len(ym); out = np.empty(n, np.complex64)
    dm = 1.0; dc = 1.0; use_c = False; rot = 1+0j; used = 0
    for s in range(0, n, blk):
        e = min(n, s+blk)
        # dispersion of each stream over this block
        m1 = 0.0; m2 = 0.0; c1 = 0.0; c2 = 0.0
        for i in range(s, e):
            p = ym[i].real**2 + ym[i].imag**2; m1 += p; m2 += p*p
            q = yc[i].real**2 + yc[i].imag**2; c1 += q; c2 += q*q
        k = e - s
        Dm = (m2/k)/((m1/k)**2 + 1e-20) - 1; Dc = (c2/k)/((c1/k)**2 + 1e-20) - 1
        dm += alpha*(Dm - dm); dc += alpha*(Dc - dc)
        want = dc < on_ratio*dm if not use_c else dc < off_ratio*dm
        if want != use_c:
            # turn the new stream so its carrier carries on where the old one's is
            acc = 0j
            for i in range(s, e):
                if want: acc += ym[i]*np.conj(yc[i])
                else: acc += yc[i]*np.conj(ym[i])
            r = acc/(abs(acc)+1e-20)
            rot = rot*r
            use_c = want
        src = yc if use_c else ym
        for i in range(s, e):
            out[i] = rot*src[i]
        if use_c: used += k
    return out, used/n

@numba.njit(cache=True)
def pick_oob(ym, yc, hp, blk, on_ratio, off_ratio, alpha):
    """per block: the stream whose discriminator output has less power above the video band (hp: a high-pass FIR on
    the discriminator output), with hysteresis; the carrier phase carried through each change"""
    n = len(ym); out = np.empty(n, np.complex64)
    L = len(hp)
    dm = np.zeros(n, np.float32); dc = np.zeros(n, np.float32)
    for i in range(1, n):
        p = ym[i]*np.conj(ym[i-1]); dm[i] = np.arctan2(p.imag, p.real)
        q = yc[i]*np.conj(yc[i-1]); dc[i] = np.arctan2(q.imag, q.real)
    nm = 1.0; nc = 1.0; use_c = False; rot = 1+0j; used = 0; first = True
    for s in range(0, n, blk):
        e = min(n, s+blk)
        am = 0.0; ac = 0.0
        for i in range(max(s, L), e):
            fm = 0.0; fc = 0.0
            for t in range(L):
                fm += hp[t]*dm[i-t]; fc += hp[t]*dc[i-t]
            am += fm*fm; ac += fc*fc
        if first: nm, nc, first = am, ac, False
        else: nm += alpha*(am - nm); nc += alpha*(ac - nc)
        want = (nc < on_ratio*nm) if not use_c else (nc < off_ratio*nm)
        if want != use_c:
            acc = 0j
            for i in range(s, e):
                if want: acc += ym[i]*np.conj(yc[i])
                else: acc += yc[i]*np.conj(ym[i])
            rot = rot*acc/(abs(acc)+1e-20)
            use_c = want
        src = yc if use_c else ym
        for i in range(s, e):
            out[i] = rot*src[i]
        if use_c: used += e - s
    return out, used/n

@numba.njit(cache=True)
def _ripple(pw, ct, nbins):
    lo = 1e30; hi = 0.0; tot = 0.0
    for b in range(nbins): tot += ct[b]
    for b in range(nbins):
        if ct[b] > 0.08*tot/nbins and ct[b] > 20:
            m = pw[b]/ct[b]; lo = min(lo, m); hi = max(hi, m)
    return 10*np.log10(hi/lo) if hi > 0 and lo < 1e30 else 0.0

@numba.njit(cache=True)
def pick_ripple(ym, yc, blk, nbins, span_hz, fs, tau_blocks, on_db, off_db, wild_hz, click_tau, judge_oob, hp, r_on=1.0, r_stay=1.3):
    """the CMA stream while (1) the flat stream's channel has ripple (its envelope binned by instantaneous
    frequency: |H(f)|^2 as received) and (2) the CMA stream has no more clicks (instantaneous frequency beyond
    wild_hz from its mean: a 2 pi slip) than the flat one; hysteresis; the carrier phase carried through each change"""
    n = len(ym); out = np.empty(n, np.complex64)
    pm = np.zeros(nbins); cm = np.zeros(nbins)
    a = 1.0/tau_blocks; ac = 1.0/click_tau
    use_c = False; rot = 1+0j; used = 0
    k2hz = fs/(2*np.pi)
    km = 0.0; kc = 0.0; fmm = 0.0; fmc = 0.0; om = 0.0; oc = 0.0
    L = len(hp); hm = np.zeros(L); hc = np.zeros(L)
    rips = np.zeros(n//blk + 1, np.float32); bi = 0
    for s in range(0, n, blk):
        e = min(n, s+blk)
        for b in range(nbins):
            pm[b] *= (1-a); cm[b] *= (1-a)
        nkm = 0; nkc = 0; sm = 0.0; sc = 0.0
        for i in range(max(s, 1), e):
            p = ym[i]*np.conj(ym[i-1]); f = np.arctan2(p.imag, p.real)*k2hz
            q = yc[i]*np.conj(yc[i-1]); g = np.arctan2(q.imag, q.real)*k2hz
            sm += f; sc += g
            for t in range(L-1, 0, -1):
                hm[t] = hm[t-1]; hc[t] = hc[t-1]
            hm[0] = f; hc[0] = g
            xm = 0.0; xc = 0.0
            for t in range(L):
                xm += hp[t]*hm[t]; xc += hp[t]*hc[t]
            om += 1e-3*(xm*xm - om); oc += 1e-3*(xc*xc - oc)
            if abs(f - fmm) > wild_hz: nkm += 1
            if abs(g - fmc) > wild_hz: nkc += 1
            b = int((f - fmm + span_hz)/(2*span_hz)*nbins)
            if 0 <= b < nbins:
                pm[b] += ym[i].real**2 + ym[i].imag**2; cm[b] += 1
        k = max(1, e - max(s, 1))
        fmm += 0.05*(sm/k - fmm); fmc += 0.05*(sc/k - fmc)
        km += ac*(nkm - km); kc += ac*(nkc - kc)
        rm = _ripple(pm, cm, nbins)
        rips[bi] = rm; bi += 1
        if not use_c: want = rm > on_db and kc <= r_on*km
        else: want = rm > off_db and kc <= r_stay*km + 0.05
        if judge_oob:
            if not use_c: want = rm > on_db and oc <= om
            else: want = rm > off_db and oc <= 1.2*om
        if want != use_c:
            acc = 0j
            for i in range(s, e):
                if want: acc += ym[i]*np.conj(yc[i])
                else: acc += yc[i]*np.conj(ym[i])
            rot = rot*acc/(abs(acc)+1e-20)
            use_c = want
        src = yc if use_c else ym
        for i in range(s, e):
            out[i] = rot*src[i]
        if use_c: used += e - s
    return out, used/n, rips[:bi]

@numba.njit(cache=True)
def cma2s(a, b, ntaps, stride, mu, K):
    """2-branch CMA at the stream's own rate, taps `stride` samples apart, weights updated every K samples"""
    n = len(a); out = np.zeros(n, np.complex64)
    wa = np.zeros(ntaps, np.complex64); wb = np.zeros(ntaps, np.complex64)
    c = ntaps//2; wa[c] = 1; wb[c] = 1
    span = (ntaps-1)*stride
    for i in range(span, n):
        y = 0j; nx = 0.0
        for t in range(ntaps):
            j = i - t*stride
            y += wa[t]*a[j] + wb[t]*b[j]
        out[i] = y
        if i % K == 0:
            for t in range(ntaps):
                j = i - t*stride; nx += abs(a[j])**2 + abs(b[j])**2
            p = y.real*y.real + y.imag*y.imag
            g = mu*y*(p - 1.0)/(nx + 1e-6)
            for t in range(ntaps):
                j = i - t*stride
                wa[t] -= g*np.conj(a[j]); wb[t] -= g*np.conj(b[j])
    return out

@numba.njit(cache=True)
def mrc_pre40(a, b, blk):
    n = len(a); oa = np.empty(n, np.complex64); ob = np.empty(n, np.complex64)
    pa_ = 0.0; pb_ = 0.0; pc = 0j; first = True
    for s in range(0, n, blk):
        e = min(n, s+blk)
        PA = np.mean(np.abs(a[s:e])**2); PB = np.mean(np.abs(b[s:e])**2); C = np.sum(a[s:e]*np.conj(b[s:e]))/(e-s)
        if first: pa_, pb_, pc, first = PA, PB, C, False
        else: pa_ = 0.7*pa_+0.3*PA; pb_ = 0.7*pb_+0.3*PB; pc = 0.7*pc+0.3*C
        ph = pc/(abs(pc)+1e-12); d = pa_+pb_+1e-12
        wa = np.sqrt(pa_)/d; wb = np.sqrt(pb_)*ph/d
        for i in range(s, e):
            oa[i] = wa*a[i]; ob[i] = wb*b[i]
    return oa, ob

@numba.njit(cache=True)
def fimrc(a, b, nbins, span_hz, fs, blk, forget, smooth):
    """frequency-indexed MRC: per instantaneous-frequency bin, MRC weights from binned |a|^2, |b|^2, a b*; the
    output phase a blend of the two antennas' (by their share of the signal there), unwrapped across bins.
    The bin of each sample comes from the flat (one weight) combination's instantaneous frequency."""
    n = len(a); out = np.empty(n, np.complex64)
    Paa = np.full(nbins, 1e-3); Pbb = np.full(nbins, 1e-3); Pab = np.zeros(nbins, np.complex64); Cnt = np.zeros(nbins)
    wa = np.ones(nbins, np.complex64); wb = np.ones(nbins, np.complex64)
    k2hz = fs/(2*np.pi)
    # flat weights (block MRC) for the frequency index
    fa = 1.0+0j; fb = 1.0+0j; gaa = 0.0; gbb = 0.0; gab = 0j; first = True
    prev = 0j; fsm = 0.0
    for s in range(0, n, blk):
        e = min(n, s+blk)
        # flat weights from this block (as today's combiner)
        pa = 0.0; pb = 0.0; pc = 0j
        for i in range(s, e):
            pa += abs(a[i])**2; pb += abs(b[i])**2; pc += a[i]*np.conj(b[i])
        if first: gaa, gbb, gab, first = pa, pb, pc, False
        else: gaa = 0.7*gaa+0.3*pa; gbb = 0.7*gbb+0.3*pb; gab = 0.7*gab+0.3*pc
        fa = np.sqrt(gaa); fb = np.sqrt(gbb)*gab/(abs(gab)+1e-20)
        for i in range(s, e):
            yf = fa*a[i] + fb*b[i]
            p = yf*np.conj(prev); prev = yf
            f = np.arctan2(p.imag, p.real)*k2hz
            fsm += smooth*(f - fsm)
            x = (fsm + span_hz)/(2*span_hz)*nbins - 0.5
            if x < 0: x = 0.0
            if x > nbins - 1: x = nbins - 1.0
            j = int(x); u = x - j
            j2 = min(j+1, nbins-1)
            w1 = (1-u)*wa[j] + u*wa[j2]; w2 = (1-u)*wb[j] + u*wb[j2]
            out[i] = w1*a[i] + w2*b[i]
            jb = int(x + 0.5)
            Paa[jb] += abs(a[i])**2; Pbb[jb] += abs(b[i])**2; Pab[jb] += a[i]*np.conj(b[i]); Cnt[jb] += 1
        # new weights from the binned statistics
        nsum = 0.0; nn = 0
        for k in range(nbins):
            if Cnt[k] > 50:
                A = Paa[k]/Cnt[k]; B = Pbb[k]/Cnt[k]; C = abs(Pab[k])/Cnt[k]
                N = 0.5*((A+B) - np.sqrt((A-B)**2 + 4*C*C))
                nsum += N; nn += 1
        N = nsum/nn if nn > 0 else 0.0
        ang_prev = 0.0; have = False
        for k in range(nbins):
            if Cnt[k] > 50:
                A = max(Paa[k]/Cnt[k] - N, 1e-9); B = max(Pbb[k]/Cnt[k] - N, 1e-9)
                d = np.angle(Pab[k])  # angle(hA) - angle(hB)
                if have:
                    while d - ang_prev > np.pi: d -= 2*np.pi
                    while d - ang_prev < -np.pi: d += 2*np.pi
                ang_prev = d; have = True
                al = B/(A+B)
                wa[k] = np.sqrt(A)*np.exp(-1j*al*d); wb[k] = np.sqrt(B)*np.exp(1j*(1-al)*d)
        # bins never visited: the nearest visited bin's weights
        for k in range(nbins):
            if Cnt[k] <= 50:
                best = -1; bd = 1e9
                for q in range(nbins):
                    if Cnt[q] > 50 and abs(q-k) < bd: bd = abs(q-k); best = q
                if best >= 0: wa[k] = wa[best]; wb[k] = wb[best]
                else: wa[k] = fa; wb[k] = fb
        for k in range(nbins):
            Paa[k] *= forget; Pbb[k] *= forget; Pab[k] *= forget; Cnt[k] *= forget
    return out
