// Tests of the two-antenna combiner (src/radio/combine.*): the paths' time offset measured, kept per rate, steady
// against a wandering measurement, pinned for the radio's fall-back; Best; a weak signal. Most of these are fpvDROID's
// (github.com/Auburn/fpvDROID, Jordan Peck, GPL-2.0: native/tests/radio_tests.cpp at #42's head), namespace arx;
// Play RX's are marked. Run: ctest --test-dir build -L playrx (or build/combine_tests); --time: the combiner's cost.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <iterator>
#include <random>
#include <vector>
#include "combine.h"
using namespace arx;
constexpr double kTestPi = 3.14159265358979323846;  // (M_PI is not in strict C++)
static int g_checks = 0, g_failed = 0;
#define CHECK(c) do { g_checks++; if (!(c)) { g_failed++; std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c);} } while (0)
// ---------------------------------------------------------------------------------------- Combiner

// Two antennas' worth of one transmitter, n samples at 40 MS/s. A carrier of constant envelope whose frequency
// wanders like FM video (rms 0.4 rad a sample, ~2.5 MHz, with a correlation time of ~10 samples), made on a grid
// kFine times finer than the samples so that path B can lead path A by a fraction of a sample: B = j A / 2, `lead`
// samples ahead (in steps of 1 / kFine; negative: behind). Each path has noise of its own (~27 dB SNR on A).
// flat: a bare carrier instead, which correlates the same at every lag (no lag can be told, as on a flat picture).
// amp_a, amp_b: each path's carrier size at sample i instead of 1000 and 500 (a fade); phase_a: A's phase at each
// sample, as sent.
struct TwoPaths {
  std::vector<cf> a, b;
};
using Amp = std::function<float(size_t)>;

static TwoPaths two_paths(size_t n, double lead, bool flat, unsigned seed, const Amp &amp_a = nullptr,
                          const Amp &amp_b = nullptr, std::vector<double> *phase_a = nullptr) {
  constexpr int kFine = 10, kPad = 16;  // fine steps a sample; samples generated either side for the lead
  const int lb = static_cast<int>(std::lround(lead * kFine));
  std::mt19937 rng(seed);
  std::normal_distribution<float> nd(0.f, 1.f);
  // the frequency, a sample at a time: white noise through a one-pole low-pass (alpha 0.1: rms out = in * 0.229)
  const size_t m = n + 2 * kPad;
  std::vector<double> w(m + 1);
  double u = 0;
  for (size_t i = 0; i <= m; i++) {
    u += (1.74 * nd(rng) - u) * 0.1;
    w[i] = flat ? 0.3 : u;
  }
  // the phase on the fine grid (the frequency straight between samples), kept where either path needs it
  std::vector<double> ph(m * kFine + 1);
  double p = 0;
  for (size_t i = 0; i < m; i++)
    for (int f = 0; f < kFine; f++) {
      ph[i * kFine + f] = p;
      p += (w[i] + (w[i + 1] - w[i]) * f / kFine) / kFine;
    }
  ph[m * kFine] = p;
  TwoPaths t;
  t.a.resize(n);
  t.b.resize(n);
  if (phase_a) phase_a->resize(n);
  for (size_t i = 0; i < n; i++) {
    const double pa = ph[(i + kPad) * kFine], pb = ph[(i + kPad) * kFine + lb];
    const double ga = amp_a ? amp_a(i) : 1000, gb = amp_b ? amp_b(i) : 500;
    t.a[i] = cf(static_cast<float>(ga * std::cos(pa)) + 30 * nd(rng), static_cast<float>(ga * std::sin(pa)) + 30 * nd(rng));
    t.b[i] = cf(static_cast<float>(-gb * std::sin(pb)) + 30 * nd(rng), static_cast<float>(gb * std::cos(pb)) + 30 * nd(rng));
    if (phase_a) (*phase_a)[i] = pa;
  }
  return t;
}

// The banks of t through the combiner, as the radio hands them over (8192 samples, ~205 us at 40 MS/s), and what
// came out. Each process() gives the measurement one slice, and 64 slices make a verdict: 64 banks are one
// measurement.
static constexpr size_t kBank = 8192, kVerdict = 64 * kBank;

static std::vector<cf> feed(Combiner &c, const TwoPaths &t, size_t from = 0, size_t to = SIZE_MAX) {
  std::vector<cf> out;
  std::vector<cf> a(kBank);
  for (size_t at = from; at + kBank <= std::min(to, t.a.size()); at += kBank) {
    std::copy(t.a.begin() + at, t.a.begin() + at + kBank, a.begin());
    c.process(a.data(), t.b.data() + at, kBank);
    out.insert(out.end(), a.begin(), a.end());
  }
  return out;
}


// Play RX: a new lag has to win two verdicts in a row, half a second apart. The rest of that half second fed from
// one bank of t over and over (the combiner only counts the samples), then a second verdict.
static void second_verdict(Combiner &c, const TwoPaths &t, double fs = 40e6) {
  std::vector<cf> a(kBank);
  for (size_t n = 0; n < static_cast<size_t>(0.5 * fs) + kBank; n += kBank) {
    std::copy(t.a.begin(), t.a.begin() + kBank, a.begin());
    c.process(a.data(), t.b.data(), kBank);
  }
  feed(c, t, 0, kVerdict);
}

static void combiner_starts_with_no_offset() {
  Combiner c(40e6);
  const Combiner::Stats s = c.take_stats();
  CHECK(s.lag == 0 && !s.lag_measured);
}

static void combiner_measures_the_offset() {
  for (const int lead : {6, 3, 0, -1}) {
    const TwoPaths t = two_paths(2 * kVerdict, lead, false, 11 + lead);
    Combiner c(40e6);
    feed(c, t, 0, kVerdict);
    if (lead != 0) second_verdict(c, t);
    Combiner::Stats s = c.take_stats();
    CHECK(s.lag == lead && s.lag_measured);
    // and with it undone, the two paths are the one signal (but for the noise)
    feed(c, t, kVerdict);
    s = c.take_stats();
    CHECK(s.coherence > 0.95f);
  }
}

// A flat picture lets no lag stand out: the combiner keeps what it has, a measured lag or the 0 it started from.
// (A verdict is followed by half a second without measuring; reset() starts a measurement at once.)
static void combiner_flat_picture_keeps_what_it_has() {
  Combiner c(40e6);
  feed(c, two_paths(kVerdict, 6, true, 3));
  Combiner::Stats s = c.take_stats();
  CHECK(s.lag == 0 && !s.lag_measured);
  c.reset(40e6);  // a new carrier with something in its picture
  { const TwoPaths t4 = two_paths(kVerdict, 6, false, 4); feed(c, t4); second_verdict(c, t4); }
  CHECK(c.take_stats().lag == 6);
  c.reset(40e6);  // and another, on which nothing can be measured
  feed(c, two_paths(kVerdict, 6, true, 5));
  s = c.take_stats();
  CHECK(s.lag == 6 && s.lag_measured);
}

// The offset belongs to the adapter: a new carrier or a fallback starts from the one measured at its rate.
static void combiner_keeps_a_measured_offset_per_rate() {
  Combiner c(40e6);
  { const TwoPaths t6 = two_paths(kVerdict, 6, false, 6); feed(c, t6); second_verdict(c, t6); }
  CHECK(c.take_stats().lag == 6);
  c.reset(40e6);
  Combiner::Stats s = c.take_stats();
  CHECK(s.lag == 6 && s.lag_measured);
  c.reset(20e6);  // nothing measured at 20 MS/s yet
  s = c.take_stats();
  CHECK(s.lag == 0 && !s.lag_measured);
  { const TwoPaths t7 = two_paths(kVerdict, 3, false, 7); feed(c, t7); second_verdict(c, t7, 20e6); }
  CHECK(c.take_stats().lag == 3);
  c.reset(40e6);
  CHECK(c.take_stats().lag == 6);
  c.reset(20e6);
  CHECK(c.take_stats().lag == 3);
}

// Play RX: half way between two samples, lag 0 and lag -1 are about as good, and the lag in use stays (it is within
// kLagKeep of the best). And a lag that wanders between verdicts, as one did in flight over a broad correlation
// peak, never moves the one in use: a new lag has to win twice in a row.
static void combiner_first_verdict_is_not_held_to_the_start() {
  const TwoPaths t = two_paths(kVerdict, -0.6, false, 8);
  Combiner c(40e6);
  feed(c, t);
  Combiner::Stats s = c.take_stats();
  CHECK(s.lag == 0 && s.lag_measured);
  // verdicts on 6, 3, 6, 3 ... in turn (each a different offset from the last): it stays at 0
  Combiner w(40e6);
  const TwoPaths t6 = two_paths(kVerdict, 6, false, 30), t3 = two_paths(kVerdict, 3, false, 31);
  feed(w, t6);
  for (int i = 0; i < 4; i++) second_verdict(w, i % 2 ? t6 : t3);
  CHECK(w.take_stats().lag == 0);
  // pinned (the radio's fall-back): held at 0, not measured, whatever the signal says
  Combiner p(40e6);
  p.pin_lag(0);
  feed(p, t6);
  second_verdict(p, t6);
  s = p.take_stats();
  CHECK(s.lag == 0 && !s.lag_measured);
}

// A weak signal on noise like the adapter's: a little heavier-tailed than Gaussian (each sample's noise power 1.274
// or 0.726 times its mean at random, M4 / M2^2 = 2.15; the adapter's read 2.02 to 2.2 on the antenna recordings),
// which M2M4 reads as less than no signal. The carrier (FM-like, as two_paths) is 8.2 dB under the noise, so neither
// path's estimate reads a signal, yet one path has the picture: first neither (banks 0-60), then B (60-260), then A
// (260-460). Combining used to fall back to A alone, losing B's picture; now the stream is the path with the carrier
// (combine.h): B, then A again. In each check, how much of the stream is each path: per block, |out . conj(path)|
// over sqrt(|out|^2 |path|^2), the mean over the blocks (the weights' angle may move between blocks).
static void combiner_on_a_weak_signal_uses_the_path_with_the_carrier() {
  constexpr size_t kBanks = 460, kB = 60, kA = 260;
  const size_t n = kBanks * kBank;
  std::mt19937 rng(31);
  std::normal_distribution<float> nd(0.f, 1.f);
  std::bernoulli_distribution coin(0.5);
  const float g = std::sqrt(0.15f * 200);  // carrier size: S / N = 0.15 on noise of power 200 (10 a part)
  TwoPaths t;
  t.a.resize(n);
  t.b.resize(n);
  double u = 0, p = 0;
  for (size_t i = 0; i < n; i++) {
    u += (1.74 * nd(rng) - u) * 0.1;
    p += u;
    const cf carrier(static_cast<float>(g * std::cos(p)), static_cast<float>(g * std::sin(p)));
    const auto noise = [&] {
      const float k = 10 * std::sqrt(coin(rng) ? 1.274f : 0.726f);
      return cf(k * nd(rng), k * nd(rng));
    };
    t.a[i] = noise() + (i >= kA * kBank ? carrier : cf{});
    t.b[i] = noise() + (i >= kB * kBank && i < kA * kBank ? carrier : cf{});
  }
  Combiner c(40e6);
  const auto part = [&](const std::vector<cf> &out, const std::vector<cf> &path, size_t from) {
    double sum = 0;
    size_t blocks = 0;
    for (size_t at = 0; at + Combiner::kBlock <= out.size(); at += Combiner::kBlock, blocks++) {
      std::complex<double> dot{};
      double po = 0, pp = 0;
      for (size_t i = at; i < at + Combiner::kBlock; i++) {
        dot += std::complex<double>(out[i]) * std::conj(std::complex<double>(path[from + i]));
        po += std::norm(out[i]);
        pp += std::norm(path[from + i]);
      }
      sum += std::abs(dot) / std::sqrt(po * pp);
    }
    return sum / blocks;
  };
  feed(c, t, 0, 200 * kBank);  // B's carrier from bank 60: the noise's kurtosis is found, then B's reading comes up
  c.take_stats();
  std::vector<cf> out = feed(c, t, 200 * kBank, kA * kBank);
  Combiner::Stats s = c.take_stats();
  CHECK(s.snr_a_db < -20 && s.snr_b_db < -20);  // neither path's estimate reads a signal ...
  CHECK(s.b_share > 0.95);                      // ... and the stream is B
  CHECK(part(out, t.b, 200 * kBank) > 0.6 && part(out, t.a, 200 * kBank) < 0.2);
  feed(c, t, kA * kBank, 400 * kBank);  // the carrier over to A
  c.take_stats();
  out = feed(c, t, 400 * kBank, n);
  s = c.take_stats();
  CHECK(s.snr_a_db < -20 && s.snr_b_db < -20 && s.b_share < 0.05);
  CHECK(part(out, t.a, 400 * kBank) > 0.6 && part(out, t.b, 400 * kBank) < 0.2);
}

// The reading that choice goes by (m2m4.h), on moments worked out instead of measured: a carrier of power S on
// noise of power N and kurtosis k has  M2 = S + N  and  M4 = S^2 + 4 S N + k N^2.  Noise like the adapter's (k =
// 2.15) with a carrier 8.2 dB under it: the estimate with the Gaussian 2 reads no carrier, with the noise's own
// kurtosis it reads it right. A WeakReading finds that kurtosis while the path has no carrier (blocks that are the
// edge of a burst left out), keeps it once there is one (a carrier only lowers the path's kurtosis), and so reads
// the carrier.
static void weak_reading_reads_a_carrier_under_heavy_tailed_noise() {
  constexpr double kN = 200, kKurt = 2.15, kSnr = 0.15, kFs = 20e6;
  constexpr size_t kTenth = 2000;  // blocks of 1024 samples in a tenth of a second
  const auto m4 = [](double s, double k) { return s * s + 4 * s * kN + k * kN * kN; };
  const double s = kSnr * kN, m2 = s + kN;
  CHECK(m2m4_signal(m2, m4(s, kKurt)) == 0);
  CHECK(std::abs(m2m4_signal(m2, m4(s, kKurt), kKurt) - s) < 1e-6);
  // on Gaussian noise the short form reads it, and the one for any kurtosis gives the same number
  CHECK(std::abs(m2m4_signal(m2, m4(s, 2)) - s) < 1e-6 && m2m4_signal(m2, m4(s, 2), 2) == m2m4_signal(m2, m4(s, 2)));
  CHECK(m2m4_signal(0, 0) == 0 && m2m4_signal(0, 0, kKurt) == 0);  // an empty path
  WeakReading r;
  for (size_t i = 0; i < kTenth; i++) r.block(kN, m4(0, kKurt), kN, m4(0, kKurt), Combiner::kBlock, kFs);
  for (size_t i = 0; i < 100; i++) r.block(kN, m4(0, 5), kN, m4(0, kKurt), Combiner::kBlock, kFs);  // bursts' edges
  CHECK(r.snr() < 1e-6);  // noise alone reads as none
  for (size_t i = 0; i < kTenth; i++) r.block(m2, m4(s, kKurt), m2, m4(s, kKurt), Combiner::kBlock, kFs);
  CHECK(std::abs(r.snr() - kSnr) < 0.01);
  WeakReading empty;
  for (size_t i = 0; i < kTenth; i++) empty.block(0, 0, 0, 0, Combiner::kBlock, kFs);
  CHECK(empty.snr() == 0);
}

// Best (select): the cleaner path alone.
// How far each phase step of the output (the discriminator's reading) is from the transmitter's own: e[i] for the
// step into sample i, wrapped to +-pi (e[0] = 0).
static std::vector<double> phase_errors(const std::vector<cf> &out, const std::vector<double> &ph, size_t from) {
  std::vector<double> e(out.size());
  for (size_t i = 1; i < out.size(); i++)
    e[i] = std::remainder(std::arg(out[i] * std::conj(out[i - 1])) - (ph[from + i] - ph[from + i - 1]), 2 * kTestPi);
  return e;
}

// A carrier size that goes from `from` to `to` (straight in dB) over banks [b0, b1), and stays there.
static Amp ramp(float from, float to, size_t b0, size_t b1, Amp before = nullptr) {
  return [=](size_t i) -> float {
    if (i < b0 * kBank) return before ? before(i) : from;
    const double f = std::min(1.0, static_cast<double>(i - b0 * kBank) / ((b1 - b0) * kBank));
    return static_cast<float>(from * std::pow(to / from, f));
  };
}

// Path A fades away (banks 24-32) and the stream goes over to B; A comes back (56-64), but with both clean nothing
// changes; then B fades (72-80) and it goes back to A. Each change keeps the carrier's phase running: B is A turned
// by 90 degrees (two_paths), so a change that did not turn with it would read 1.57 rad off at that sample.
static void combiner_select_takes_the_cleaner_path() {
  constexpr size_t kBanks = 96;
  const Amp a = ramp(3, 1000, 56, 64, ramp(1000, 3, 24, 32));
  const Amp b = ramp(500, 3, 72, 80);
  std::vector<double> ph;
  const TwoPaths t = two_paths(kBanks * kBank, 0, false, 21, a, b, &ph);
  Combiner c(40e6);
  c.reset(40e6, true);
  CHECK(c.select());
  std::vector<cf> out;
  const auto banks = [&](size_t b0, size_t b1) {  // banks [b0, b1) through, their output kept; the numbers
    const std::vector<cf> o = feed(c, t, b0 * kBank, b1 * kBank);
    out.insert(out.end(), o.begin(), o.end());
    return c.take_stats();
  };
  Combiner::Stats s = banks(0, 24);  // both clean: A, as it starts
  CHECK(s.active == 0 && s.switches == 0 && s.b_share == 0);
  // (27 and 21 dB as sent; the estimate reads low, as when combining: 24 and 20 there)
  CHECK(s.snr_a_db > 20 && s.snr_a_db < 30 && s.snr_b_db > 17 && s.snr_b_db < 24 && s.snr_c_db == s.snr_a_db);
  s = banks(24, 34);  // A fades: over to B
  CHECK(s.active == 1 && s.switches == 1);
  s = banks(34, 54);  // on B alone, A gone
  CHECK(s.active == 1 && s.switches == 0 && s.b_share == 1 && s.snr_c_db == s.snr_b_db && s.a_fade == 1 &&
        s.rescued == 1);
  s = banks(54, 70);  // A back, both clean: stays on B
  CHECK(s.active == 1 && s.switches == 0);
  s = banks(70, kBanks);  // B fades: back to A
  CHECK(s.active == 0 && s.switches == 1);
  // The phase through every change of path (they fall on the start of a block): no step there. And on B alone, the
  // picture is the transmitter's, B's noise and all.
  const std::vector<double> e = phase_errors(out, ph, 0);
  double worst = 0;
  for (size_t i = Combiner::kBlock; i < e.size(); i += Combiner::kBlock) worst = std::max(worst, std::abs(e[i]));
  CHECK(worst < 0.8);
  double sq = 0;
  for (size_t i = 36 * kBank; i < 54 * kBank; i++) sq += e[i] * e[i];
  CHECK(std::sqrt(sq / (18 * kBank)) < 0.15);
}

// Path B early by 6 samples: in select mode too the combiner measures that and delays B, so that on B the picture
// is where it is on A (B as it came would read the transmitter's phase 6 samples on).
static void combiner_select_lines_the_paths_up() {
  std::vector<double> ph;
  const TwoPaths t = two_paths(kVerdict + 24 * kBank, 6, false, 22, ramp(1000, 3, 64, 72), nullptr, &ph);
  Combiner c(40e6);
  c.reset(40e6, true);
  feed(c, t, 0, kVerdict);
  second_verdict(c, t);
  Combiner::Stats s = c.take_stats();
  CHECK(s.lag == 6 && s.lag_measured && s.active == 0);
  const std::vector<cf> out = feed(c, t, kVerdict, kVerdict + 24 * kBank);
  s = c.take_stats();
  CHECK(s.active == 1 && s.switches == 1);
  const std::vector<double> e = phase_errors(out, ph, kVerdict);
  double sq = 0;
  for (size_t i = 12 * kBank; i < out.size(); i++) sq += e[i] * e[i];
  CHECK(std::sqrt(sq / (out.size() - 12 * kBank)) < 0.15);
}

// Select is the combiner's own setting: a reset() that does not say keeps it, and one that does keeps the offsets
// measured as any reset() does.
static void combiner_select_is_kept_over_a_reset() {
  Combiner c(40e6);
  CHECK(!c.select());
  { const TwoPaths t6 = two_paths(kVerdict, 6, false, 6); feed(c, t6); second_verdict(c, t6); }
  CHECK(c.take_stats().lag == 6);
  c.reset(40e6, true);
  Combiner::Stats s = c.take_stats();
  CHECK(c.select() && s.lag == 6 && s.lag_measured && s.active == 0);
  c.reset(20e6);
  CHECK(c.select() && c.take_stats().lag == 0);
  c.reset(40e6);
  CHECK(c.select() && c.take_stats().lag == 6);
  c.reset(40e6, false);
  CHECK(!c.select() && c.take_stats().lag == 6);
}

// kp_radio_tests --time: what the combiner costs a sample, combining and in select mode.
static void time_combiner() {
  const TwoPaths t = two_paths(128 * kBank, 0, false, 23);
  for (const bool select : {false, true}) {
    Combiner c(40e6);
    c.reset(40e6, select);
    std::vector<cf> a(kBank);
    double best = 1e9;
    for (int round = 0; round < 5; round++) {
      const auto t0 = std::chrono::steady_clock::now();
      for (size_t at = 0; at + kBank <= t.a.size(); at += kBank) {
        std::copy(t.a.begin() + at, t.a.begin() + at + kBank, a.begin());
        c.process(a.data(), t.b.data() + at, kBank);
      }
      best = std::min(best, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    }
    std::printf("combiner %-8s %.2f ns a sample (copy included), %.1f %% of a core at 40 MS/s\n",
                select ? "select" : "combine", best / t.a.size() * 1e9, best / t.a.size() * 40e6 * 100);
  }
}
int main(int argc, char **argv) {
  if (argc > 1 && std::strcmp(argv[1], "--time") == 0) { time_combiner(); return 0; }
  combiner_starts_with_no_offset();
  combiner_measures_the_offset();
  combiner_flat_picture_keeps_what_it_has();
  combiner_keeps_a_measured_offset_per_rate();
  combiner_first_verdict_is_not_held_to_the_start();
  combiner_on_a_weak_signal_uses_the_path_with_the_carrier();
  weak_reading_reads_a_carrier_under_heavy_tailed_noise();
  combiner_select_takes_the_cleaner_path();
  combiner_select_lines_the_paths_up();
  combiner_select_is_kept_over_a_reset();
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed != 0;
}
