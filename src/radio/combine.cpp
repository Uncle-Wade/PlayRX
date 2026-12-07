// Two-antenna video (maximal-ratio combining of path A and path B): see combine.h.
#include "combine.h"

#include <algorithm>
#include <cmath>

namespace arx {

void Combiner::reset() {
  *this = Combiner{};
}

void Combiner::process(cf *a, const cf *b, size_t n, double fs) {
  while (n > 0) {
    const size_t m = std::min(n, kBlock);
    block(a, b, m, fs);
    a += m;
    b += m;
    n -= m;
  }
}

// The sums and the combining below go four floats at a time (two samples, re im re im), by the compilers' own vector
// type (GCC and Clang: SSE2, NEON alike): with each sum in its own lanes, nothing waits for the add before it, and
// none of it needs -ffast-math. A block's sums in float are exact to well within what the estimates need (the DC's
// are of 12-bit integers, exact).
namespace {
typedef float v4 __attribute__((vector_size(16)));
typedef int v4i __attribute__((vector_size(16)));
inline v4 ld(const float *p) {
  v4 v;
  __builtin_memcpy(&v, p, sizeof v);
  return v;
}
inline void st(float *p, v4 v) { __builtin_memcpy(p, &v, sizeof v); }
// re im re im -> im re im re
inline v4 swap_ri(v4 v) {
#if defined(__clang__)
  return __builtin_shufflevector(v, v, 1, 0, 3, 2);
#else
  return __builtin_shuffle(v, v4i{1, 0, 3, 2});
#endif
}
inline double sum_even(v4 v) { return static_cast<double>(v[0]) + v[2]; }
inline double sum_odd(v4 v) { return static_cast<double>(v[1]) + v[3]; }
inline double sum_all(v4 v) { return (static_cast<double>(v[0]) + v[1]) + (static_cast<double>(v[2]) + v[3]); }
}  // namespace

void Combiner::block(cf *a, const cf *b, size_t n, double fs) {
  if (n == 0) return;
  float *af = reinterpret_cast<float *>(a);
  const float *bf = reinterpret_cast<const float *>(b);
  const size_t nv = n & ~size_t{1};  // samples in whole vectors (two a vector)
  // DC (the adapter's DC line), smoothed across blocks like the demodulator does
  v4 sa0{}, sa1{}, sb0{}, sb1{};
  size_t i = 0;
  for (; i + 4 <= nv; i += 4) {
    sa0 += ld(af + 2 * i), sa1 += ld(af + 2 * i + 4);
    sb0 += ld(bf + 2 * i), sb1 += ld(bf + 2 * i + 4);
  }
  for (; i < nv; i += 2) sa0 += ld(af + 2 * i), sb0 += ld(bf + 2 * i);
  double ar = sum_even(sa0 + sa1), ai = sum_odd(sa0 + sa1), br = sum_even(sb0 + sb1), bi = sum_odd(sb0 + sb1);
  for (; i < n; i++) ar += a[i].real(), ai += a[i].imag(), br += b[i].real(), bi += b[i].imag();
  const cf ma(static_cast<float>(ar / n), static_cast<float>(ai / n)), mb(static_cast<float>(br / n), static_cast<float>(bi / n));
  if (!_init) _dca = ma, _dcb = mb;
  _dca += (ma - _dca) * 0.3f;
  _dcb += (mb - _dcb) * 0.3f;
  // moments and the cross-correlation: per lane, x = a - DC and y = b - DC (re im re im)
  //   m2: sum of x*x over all lanes; m4: of (|x|^2)^2, |x|^2 in both lanes of its sample (so half of it);
  //   cr: Re(x conj y) = sum of x*y over all lanes; ci: Im(x conj y) = xi yr - xr yi: x * swap(y), odd lanes less even
  const v4 dca{_dca.real(), _dca.imag(), _dca.real(), _dca.imag()}, dcb{_dcb.real(), _dcb.imag(), _dcb.real(), _dcb.imag()};
  struct Sums {
    v4 m2a{}, m4a{}, m2b{}, m4b{}, cr{}, ci{};
    inline void add(v4 x, v4 y) __attribute__((always_inline)) {
      const v4 xx = x * x, yy = y * y;
      const v4 pa = xx + swap_ri(xx), pb = yy + swap_ri(yy);
      m2a += xx;
      m4a += pa * pa;
      m2b += yy;
      m4b += pb * pb;
      cr += x * y;
      ci += x * swap_ri(y);
    }
  } s0, s1;  // (two sets: each add waits only for its own set's last one)
  // (from every other pair of samples: half the work, for estimates a little noisier, which are smoothed across
  // blocks anyway)
  size_t used = 0;
  for (i = 0; i + 8 <= nv; i += 8, used += 4) {
    s0.add(ld(af + 2 * i) - dca, ld(bf + 2 * i) - dcb);
    s1.add(ld(af + 2 * i + 8) - dca, ld(bf + 2 * i + 8) - dcb);
  }
  for (; i + 2 <= nv; i += 2, used += 2) s0.add(ld(af + 2 * i) - dca, ld(bf + 2 * i) - dcb);
  double m2a = sum_all(s0.m2a + s1.m2a), m4a = 0.5 * sum_all(s0.m4a + s1.m4a);
  double m2b = sum_all(s0.m2b + s1.m2b), m4b = 0.5 * sum_all(s0.m4b + s1.m4b);
  double cr = sum_all(s0.cr + s1.cr);
  const v4 civ = s0.ci + s1.ci;
  double ci = sum_odd(civ) - sum_even(civ);
  for (; i < n; i++, used++) {
    const float xr = a[i].real() - _dca.real(), xi = a[i].imag() - _dca.imag();
    const float yr = b[i].real() - _dcb.real(), yi = b[i].imag() - _dcb.imag();
    const float pa = xr * xr + xi * xi, pb = yr * yr + yi * yi;
    m2a += pa;
    m4a += static_cast<double>(pa) * pa;
    m2b += pb;
    m4b += static_cast<double>(pb) * pb;
    cr += xr * yr + xi * yi;  // a * conj(b)
    ci += xi * yr - xr * yi;
  }
  m2a /= used, m4a /= used, m2b /= used, m4b /= used, cr /= used, ci /= used;
  const double k = _init ? 0.3 : 1.0;  // ~3 blocks (~150 us at 20 MS/s): far quicker than a fade
  _m2a += (m2a - _m2a) * k;
  _m4a += (m4a - _m4a) * k;
  _m2b += (m2b - _m2b) * k;
  _m4b += (m4b - _m4b) * k;
  _c += (std::complex<double>(cr, ci) - _c) * k;
  // signal and noise of each path (M2M4); noise floored at the 12-bit quantisation and 40 dB SNR
  auto split = [](double m2, double m4, double &s, double &nz) {
    s = m2m4_signal(m2, m4);
    nz = std::max({m2 - s, 1e-4 * m2, 0.5});
  };
  double sa, na, sb, nb;
  split(_m2a, _m4a, sa, na);
  split(_m2b, _m4b, sb, nb);
  // the receiver noise hardly changes at a fixed gain, while each block's estimate of it is jumpy when the signal is
  // strong (a small difference of two big numbers): average it over ~5 ms; the signal itself is tracked fast
  const double kn = _init ? 0.01 : 1.0;
  _noise_a += (na - _noise_a) * kn;
  _noise_b += (nb - _noise_b) * kn;
  na = _noise_a;
  nb = _noise_b;
  _init = true;
  const double ca = std::abs(_c);
  const std::complex<double> rot = ca > 0 ? _c / ca : std::complex<double>(1, 0);  // turns B into step with A
  double wa = std::sqrt(sa) / na, wb = std::sqrt(sb) / nb;
  // Neither estimate reads a signal: one path alone, by the paths' weak readings (combine.h). The readings are kept
  // up on every block, and the path follows the weights while there are any.
  _weak[0].block(m2a, m4a, _m2a, _m4a, n, fs);
  _weak[1].block(m2b, m4b, _m2b, _m4b, n, fs);
  const bool read = wa + wb > 0;
  if (read) {
    _alone = wb > wa;
  } else {
    if (_weak[1 - _alone].snr() > kSwitch * _weak[_alone].snr()) _alone = 1 - _alone;
    wa = 1 - _alone, wb = _alone;
  }
  const double tot = wa + wb;
  const cf wa_new(static_cast<float>(wa / tot), 0.f);
  const cf wb_new(static_cast<float>(wb / tot * rot.real()), static_cast<float>(wb / tot * rot.imag()));
  // combine, the weights moving linearly from the last block's to this one's (sample i: the last block's + (i + 1)
  // steps). Per lane: w * v = wr v + wi J(v), J(v) = (-vi, vr) = swap(v) * (-1, 1)
  const cf dwa = (wa_new - _wa) / static_cast<float>(n), dwb = (wb_new - _wb) / static_cast<float>(n);
  {
    const v4 sgn{-1.f, 1.f, -1.f, 1.f}, step{1.f, 1.f, 2.f, 2.f};
    const v4 war = v4{} + _wa.real(), wai = v4{} + _wa.imag(), wbr = v4{} + _wb.real(), wbi = v4{} + _wb.imag();
    const v4 dar = v4{} + dwa.real(), dai = v4{} + dwa.imag(), dbr = v4{} + dwb.real(), dbi = v4{} + dwb.imag();
    for (i = 0; i < nv; i += 2) {
      const v4 k = step + static_cast<float>(i);
      const v4 x = ld(af + 2 * i) - dca, y = ld(bf + 2 * i) - dcb;
      const v4 jx = swap_ri(x) * sgn, jy = swap_ri(y) * sgn;
      st(af + 2 * i, (war + k * dar) * x + (wai + k * dai) * jx + (wbr + k * dbr) * y + (wbi + k * dbi) * jy);
    }
  }
  for (; i < n; i++) {
    const float k = static_cast<float>(i + 1);
    const cf ua = _wa + dwa * k, ub = _wb + dwb * k;
    const cf x = a[i] - _dca, y = b[i] - _dcb;
    a[i] = cf(ua.real() * x.real() - ua.imag() * x.imag() + ub.real() * y.real() - ub.imag() * y.imag(),
              ua.real() * x.imag() + ua.imag() * x.real() + ub.real() * y.imag() + ub.imag() * y.real());
  }
  _wa = wa_new;
  _wb = wb_new;
  // stats
  const double snra = sa / na, snrb = sb / nb, snrc = snra + snrb;
  _sa += snra;
  _sb += snrb;
  _sc += snrc;
  _share += read ? snrb / snrc : _alone;  // no signal read: the path used alone
  _coh += std::sqrt(_m2a * _m2b) > 0 ? ca / std::sqrt(_m2a * _m2b) : 0;
  const double thr = std::pow(10.0, kFadeDb / 10);
  if (snra < thr) {
    _fade++;
    if (snrc >= thr) _resc++;
  }
  _nb++;
}

Combiner::Stats Combiner::take_stats() {
  Stats s;
  if (_nb == 0) return s;
  auto db = [](double v) { return static_cast<float>(10 * std::log10(std::max(v, 1e-10))); };
  s.snr_a_db = db(_sa / _nb);
  s.snr_b_db = db(_sb / _nb);
  s.snr_c_db = db(_sc / _nb);
  s.b_share = static_cast<float>(_share / _nb);
  s.coherence = static_cast<float>(_coh / _nb);
  s.a_fade = static_cast<float>(static_cast<double>(_fade) / _nb);
  s.rescued = _fade ? static_cast<float>(static_cast<double>(_resc) / _fade) : 0.f;
  _sa = _sb = _sc = _share = _coh = 0;
  _nb = _fade = _resc = 0;
  return s;
}

}  // namespace arx
