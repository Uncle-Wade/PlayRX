// A stand-in for wsdr::Receiver (analogrx_sim only): several virtual 8812BU adapters, each hearing every
// virtual transmitter (a .cs16 recording, e.g. from gen_testsignal) that falls inside its tuned band.
// Based on kepyur's tools/sim_receiver.cpp (one adapter, one recording; GPL-2.0), made multi-instance.
//
// arx::sim::configure() first: how many adapters, which recordings. Each recording's .json gives its centre
// frequency (centre_hz); the transmitter in it stays there, so tuning elsewhere moves it in the band and a
// step far from it shows only noise. Bank pacing is real time.
#include <atomic>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <vector>

#include "adapters.h"
#include "receiver.h"
#include "sim.h"
#include "stream88xx.h"


// The 8812BU's 20 MHz receive filter at 20 MS/s, as fpvDROID models it (kp_replay --as20, #60; GPL-2.0): a 35-tap
// Blackman-windowed sinc, -6 dB at 10.85 MHz (within 0.3 dB of the chip as far as 10.75 MHz, 1.5 dB beyond), then
// every other sample.
class Adapter20 {
public:
  Adapter20() {
    double sum = 0;
    for (int i = 0; i < kTaps; i++) {
      const double k = i - (kTaps - 1) / 2.0, a = 2 * M_PI * i / (kTaps - 1);
      _h[i] = static_cast<float>((k == 0 ? 2 * kEdge : std::sin(2 * M_PI * kEdge * k) / (M_PI * k)) *
                                 (0.42 - 0.5 * std::cos(a) + 0.08 * std::cos(2 * a)));
      sum += _h[i];
    }
    for (float &h : _h) h = static_cast<float>(h / sum);
  }
  // x: the next 2n samples at 40 MS/s; out: n at 20 MS/s
  void run(const std::complex<float> *x, std::complex<float> *out, size_t n) {
    _w.insert(_w.end(), x, x + 2 * n);
    constexpr int kMid = kTaps / 2;
    for (size_t o = 0; o < n; o++) {
      const std::complex<float> *w = &_w[2 * o];
      std::complex<float> acc = w[kMid] * _h[kMid];
      for (int t = 0; t < kMid; t++) acc += (w[t] + w[kTaps - 1 - t]) * _h[t];
      out[o] = acc;
    }
    _w.erase(_w.begin(), _w.end() - (kTaps - 1));
  }

private:
  static constexpr int kTaps = 35;
  static constexpr double kEdge = 10.85e6 / 40e6;
  float _h[kTaps];
  std::vector<std::complex<float>> _w = std::vector<std::complex<float>>(kTaps - 1);
};

namespace arx::sim {
namespace {
struct Recording {
  std::string path;
  std::vector<int16_t> iq;  // I,Q (value << 4)
  double centre = 5770e6;
  double rms = 1;  // of the samples (value units, after >> 4)
};
struct State {
  std::mutex m;
  int adapters = 0;
  std::vector<std::shared_ptr<const Recording>> recs;
  std::set<int> busy;  // virtual adapter numbers in use
  std::map<const void *, int> owner;  // Receiver -> its adapter
  bool two_antennas = false;
  double snr_db = 12;
};
State &st() {
  static State s;
  return s;
}

double json_number(const std::string &txt, const char *key, double def) {
  const std::string k = std::string("\"") + key + "\"";
  size_t p = txt.find(k);
  if (p == std::string::npos) return def;
  p = txt.find(':', p);
  return p == std::string::npos ? def : std::strtod(txt.c_str() + p + 1, nullptr);
}
}  // namespace

constexpr int kSimBus = 100;  // virtual adapters live on "bus 100", ports 1..N

void configure(int adapters, const std::vector<std::string> &recordings) {
  std::vector<std::shared_ptr<const Recording>> recs;
  for (const auto &path : recordings) {
    auto r = std::make_shared<Recording>();
    r->path = path;
    FILE *fp = std::fopen(path.c_str(), "rb");
    if (!fp) throw std::runtime_error("cannot open " + path);
    std::fseek(fp, 0, SEEK_END);
    const long bytes = std::min<long>(std::ftell(fp), 40000000L * 4 * 2);  // up to 2 s
    std::fseek(fp, 0, SEEK_SET);
    r->iq.resize(bytes / 2);
    const size_t got = std::fread(r->iq.data(), 2, r->iq.size(), fp);
    std::fclose(fp);
    if (got != r->iq.size()) throw std::runtime_error("short read: " + path);
    std::string base = path;
    if (base.size() > 5 && base.compare(base.size() - 5, 5, ".cs16") == 0) base.resize(base.size() - 5);
    std::ifstream j(base + ".json");
    std::stringstream ss;
    ss << j.rdbuf();
    r->centre = json_number(ss.str(), "centre_hz", 5770e6);
    double p = 0;
    const size_t n = std::min<size_t>(r->iq.size(), 4000000);
    for (size_t i = 0; i < n; i++) p += (r->iq[i] / 16.0) * (r->iq[i] / 16.0);
    r->rms = n ? std::max(1.0, std::sqrt(2 * p / n)) : 1;
    recs.push_back(r);
  }
  std::lock_guard<std::mutex> l(st().m);
  st().adapters = adapters;
  st().recs = std::move(recs);
}

void set_two_antennas(bool on, double snr_db) {
  std::lock_guard<std::mutex> l(st().m);
  st().two_antennas = on;
  st().snr_db = snr_db;
}

std::vector<AdapterInfo> list_adapters() {
  std::lock_guard<std::mutex> l(st().m);
  std::vector<AdapterInfo> v;
  for (int i = 1; i <= st().adapters; i++) {
    AdapterInfo a;
    a.bus = kSimBus;
    a.port = std::to_string(i);
    a.vid = 0x0bda;
    a.pid = wsdr::kPid8812bu;
    a.superspeed = true;
    a.name = "Simulated adapter " + std::to_string(i);
    v.push_back(a);
  }
  return v;
}

}  // namespace arx::sim

namespace wsdr {

// USB 3 recovery: nothing to recover in the simulation; kept so the switch reads back
static std::atomic<bool> g_usb3_recovery{true};
void set_usb3_recovery(bool on) { g_usb3_recovery = on; }
bool usb3_recovery() { return g_usb3_recovery.load(); }

const char *rx_state_name(RxState s) {
  switch (s) {
  case RxState::Closed: return "closed";
  case RxState::Opening: return "opening";
  case RxState::Starting: return "starting";
  case RxState::Streaming: return "streaming";
  case RxState::Lost: return "lost";
  case RxState::Error: return "error";
  }
  return "?";
}

Receiver::Receiver(Logger_t log) : _log(std::move(log)) {}
Receiver::~Receiver() { close(); }

void Receiver::set_state(RxState s, const std::string &err, RxGaveUp) {
  std::lock_guard<std::mutex> l(_m);
  _st.state = s;
  _st.error = err;
}

namespace {
std::atomic<bool> g_sim_deaf_cured{false};  // a deaf spell ended (PLAYRX_SIM_DEAF)
}

void Receiver::open(uint16_t pid, const RxSettings &initial, int bus, const std::string &port, int) {
  g_sim_deaf_cured = true;  // (a deaf spell ends when the adapter is opened again)
  auto &S = arx::sim::st();
  {
    std::lock_guard<std::mutex> l(S.m);
    int n = -1;
    if (bus < 0) {
      for (int i = 1; i <= S.adapters && n < 0; i++)
        if (!S.busy.count(i)) n = i;
    } else if (bus == arx::sim::kSimBus) {
      n = std::atoi(port.c_str());
      if (n < 1 || n > S.adapters) n = -1;
    }
    if (n < 0) throw std::runtime_error("adapter not found");
    if (S.busy.count(n)) throw std::runtime_error("adapter busy");
    S.busy.insert(n);
    S.owner[this] = n;
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(300));  // a little of the real bring-up delay
  _set = initial;
  _caps = {};
  _caps.pid = pid;
  _caps.superspeed = true;
  _caps.chip = "SIM";
  _caps.min_rate_sel = 1;
  _open = true;
  set_state(RxState::Starting);
}

void Receiver::close() {
  stop();
  _open = false;
  auto &S = arx::sim::st();
  std::lock_guard<std::mutex> l(S.m);
  auto it = S.owner.find(this);
  if (it != S.owner.end()) {
    S.busy.erase(it->second);
    S.owner.erase(it);
  }
}

void Receiver::start(BankSink sink) {
  _sink = std::move(sink);
  _active = true;
  _worker = std::thread([this] { worker(); });
}

void Receiver::stop() {
  _active = false;
  if (_worker.joinable()) _worker.join();
}

void Receiver::set(const RxSettings &s) {
  std::lock_guard<std::mutex> l(_m);
  // a change of the fixed gain alone: the real 8812BU stream follows it while it runs (wifi-sdr's live gain)
  RxSettings a = _set, b = s;
  a.gain_db = b.gain_db = 0;
  const bool gain_only = !s.agc && !_set.agc && a.freq == b.freq && a.centre == b.centre &&
                         a.rate_sel == b.rate_sel && a.wide == b.wide && a.allow_gapped == b.allow_gapped;
  _set = s;
  if (!gain_only) _restart = true;
}

// Play RX (wifi-sdr-0001): the radio set up again. In the simulator it also ends a deaf spell (PLAYRX_SIM_DEAF),
// unless PLAYRX_SIM_DEAF_STUBBORN is set: then only opening the adapter again does.
void Receiver::reprogram() {
  if (!std::getenv("PLAYRX_SIM_DEAF_STUBBORN")) g_sim_deaf_cured = true;
  _restart = true;
}

RxSettings Receiver::settings() const {
  std::lock_guard<std::mutex> l(_m);
  return _set;
}

RxStatus Receiver::status() const {
  std::lock_guard<std::mutex> l(_m);
  RxStatus s = _st;
  s.running = _active;
  return s;
}

void Receiver::worker() {
  std::vector<std::shared_ptr<const arx::sim::Recording>> recs;
  int me = 0;
  bool two = false;
  double snr_db = 12;
  {
    auto &S = arx::sim::st();
    std::lock_guard<std::mutex> l(S.m);
    recs = S.recs;
    two = S.two_antennas;
    snr_db = S.snr_db;
    me = S.owner.count(this) ? S.owner[this] : 0;
  }
  // a little noise so empty steps have a floor: a precomputed Gaussian table walked from a random start
  // each bank (drawing 80 M normals a second would cost more than a core per adapter)
  std::mt19937 rng(7 + me);
  static const std::vector<float> noise = [] {
    std::mt19937 g(1);
    std::normal_distribution<float> nd(0, 3);
    std::vector<float> v(1 << 18);
    for (auto &x : v) x = nd(g);
    return v;
  }();
  const size_t N = Stream8822b::kBankSamples;
  std::vector<uint8_t> bank(N * 8);
  // each adapter starts the recordings at its own place, so two adapters on one channel are not identical
  std::vector<size_t> pos(recs.size());
  std::vector<double> ph(recs.size(), 0);
  for (size_t r = 0; r < recs.size(); r++) pos[r] = (static_cast<size_t>(me) * 977777 * 2) % recs[r]->iq.size();
  std::vector<std::complex<float>> acc(N);
  // 20 MS/s as the 8812BU makes it (wifi-sdr's dfir_for): every other sample of what its 20 MHz receive filter passes.
  // PLAYRX_SIM_20=fold: every other sample of the whole 40 MHz (the adapter before that patch: 10-20 MHz from the
  // centre folded in); =avg: the pairs averaged (this simulator before).
  const char *s20 = std::getenv("PLAYRX_SIM_20");
  const int mode20_env = s20 && std::string(s20) == "fold" ? 1 : s20 && std::string(s20) == "avg" ? 2 : s20 ? 0 : -1;
  int mode20 = 0;
  // The adapter's DC filter, as the chip has it ahead of its converter: one pole, 5.6 us (fpvDROID measured 4.6 to
  // 6 us). A carrier near the stream's centre loses to it: stripes from the left edge (the blind spot that Tune
  // beside the channel keeps the picture away from). PLAYRX_SIM_DCF=0: none (this simulator before).
  const bool dcf_on = !(std::getenv("PLAYRX_SIM_DCF") && std::string(std::getenv("PLAYRX_SIM_DCF")) == "0");
  std::complex<float> dcf_mean[2] = {};
  const auto dcf = [&](int path, std::complex<float> x, float g) {
    if (!dcf_on) return x;
    dcf_mean[path] += (x - dcf_mean[path]) * g;
    return x - dcf_mean[path];
  };
  std::vector<std::complex<float>> acc40(2 * N);
  Adapter20 adapter20;
  // two video antennas: each path a Rayleigh fading channel (Jakes: 8 rays, ~4 Hz Doppler, a quad at speed),
  // independent of the other; the signal at amplitude kAmp, noise set by snr_db
  struct Ray { double f, ph; };
  std::vector<Ray> rays_a, rays_b;
  {
    std::mt19937 g(1234 + 17 * me);
    std::uniform_real_distribution<double> u(0, 2 * M_PI);
    for (int r = 0; r < 8; r++) rays_a.push_back({4.0 * std::cos(u(g)), u(g)});
    for (int r = 0; r < 8; r++) rays_b.push_back({4.0 * std::cos(u(g)), u(g)});
  }
  auto fade = [](const std::vector<Ray> &rays, double t) {
    std::complex<double> h{};
    for (const auto &r : rays) h += std::polar(1.0, 2 * M_PI * r.f * t + r.ph);
    return std::complex<float>(h / std::sqrt(static_cast<double>(rays.size())));
  };
  constexpr float kAmp = 250;  // of 2048 full scale (away from the gate; ~3x at the gate, Rayleigh peaks ~2x)
  const float sig_scale = recs.empty() ? 1.f : static_cast<float>(kAmp / recs[0]->rms);
  const float noise_scale = static_cast<float>(kAmp / std::sqrt(2.0 * std::pow(10.0, snr_db / 10)) / 3.0);  // table sigma 3
  if (two) std::fprintf(stderr, "sim adapter %d: two video antennas, mean SNR %.0f dB\n", me, snr_db);
  uint64_t seq = 0;
  auto t_next = std::chrono::steady_clock::now();
  RxSettings s;
  BankMeta m;
  bool first = true;
  while (_active) {
    bool restart;
    {
      std::lock_guard<std::mutex> l(_m);
      restart = _restart || first;
      _restart = false;
      s = _set;
    }
    if (restart) {
      if (!first) std::this_thread::sleep_for(std::chrono::milliseconds(150));  // retune + stream restart
      first = false;
      m = {};
      m.gen = ++_gen;
      m.fs = s.rate_sel == 0 ? 40e6 : rate_of(s.rate_sel);  // 80 MS/s (gapped, timing only): the sim tops out at 40
      m.centre_hz = std::lround((s.centre > 0 ? s.centre : s.freq) / 5e6) * 5e6;
      m.shift_hz = s.freq - m.centre_hz;
      seq = 0;
      t_next = std::chrono::steady_clock::now();
      std::lock_guard<std::mutex> l(_m);
      _st.state = RxState::Streaming;
      _st.fs = m.fs;
      _st.centre_hz = m.centre_hz;
      _st.gen = m.gen;
    }
    // every recording at 40 MS/s, moved by (its centre - hw centre); decimated naively for lower rates
    const int dec = static_cast<int>(std::lround(40e6 / m.fs));
    // the 20 MHz filter as the setting has it (RxSettings::filter20), unless PLAYRX_SIM_20 says
    mode20 = mode20_env >= 0 ? mode20_env : s.filter20 ? 0 : 1;
    const bool at20 = dec == 2 && mode20 != 2;  // 20 MS/s through the filter's model, or folded (PLAYRX_SIM_20)
    const float dcf_g = static_cast<float>(1 / (5.6e-6 * m.fs));
    std::fill(acc.begin(), acc.end(), std::complex<float>{});
    if (at20) std::fill(acc40.begin(), acc40.end(), std::complex<float>{});
    for (size_t r = 0; r < recs.size(); r++) {
      const auto &rec = *recs[r];
      const double move = rec.centre - m.centre_hz;
      const size_t len = rec.iq.size();
      if (std::fabs(move) >= 30e6) {
        pos[r] = (pos[r] + 2 * N * dec) % len;  // keep time running while out of band
        continue;
      }
      const std::complex<float> rot(static_cast<float>(std::cos(2 * M_PI * move / 40e6)),
                                    static_cast<float>(std::sin(2 * M_PI * move / 40e6)));
      std::complex<float> lo(static_cast<float>(std::cos(ph[r])), static_cast<float>(std::sin(ph[r])));
      size_t p = pos[r];
      for (size_t i = 0; i < N; i++) {
        std::complex<float> sum{};
        for (int k = 0; k < dec; k++) {
          const std::complex<float> v = std::complex<float>(rec.iq[p] / 16.f, rec.iq[p + 1] / 16.f) * lo;
          if (at20) acc40[2 * i + k] += v;
          sum += v;
          p += 2;
          if (p >= len) p = 0;
          lo *= rot;
        }
        acc[i] += sum / static_cast<float>(dec);
      }
      lo /= std::abs(lo);
      ph[r] = std::arg(lo);
      pos[r] = p;
    }
    if (at20) {
      if (mode20 == 1)
        for (size_t i = 0; i < N; i++) acc[i] = acc40[2 * i];
      else
        adapter20.run(acc40.data(), acc.data(), N);
    }
    // path B is a gate antenna: the same signal ~26 dB down, rising to full strength for ~0.3 s as the quad
    // flies through the gate once a lap. Each virtual adapter's pilot laps at their own pace, +-1 s per lap.
    const double t_now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    const double lap = 14 + 2.3 * me, off = 1.7 * me;
    const double k = std::floor((t_now + off) / lap);
    const uint32_t h = static_cast<uint32_t>(k) * 2654435761u ^ static_cast<uint32_t>(me) * 40503u;
    const double jitter = ((h >> 8) % 2001) / 1000.0 - 1.0;
    double dt = std::fmod(t_now + off, lap) - (lap / 2 + jitter);
    // about one lap in four the pilot clips past the gate and comes back through 2.5 s later (a near miss the
    // gate counts, then the real pass inside the minimum lap time): the second pass is the nearer one
    if ((h >> 4) % 4 == 0 && std::abs(dt - 2.5) < std::abs(dt)) dt -= 2.5;
    const float gate = static_cast<float>(0.05 + 0.95 * std::exp(-(dt / 0.12) * (dt / 0.12)));
    const float gate_a = static_cast<float>(0.14 + 0.86 * std::exp(-(dt / 0.25) * (dt / 0.25)));
    size_t np = rng() & (noise.size() - 1) & ~size_t(1);
    // the fixed gain's effect on the stream: the levels above are at 30 dB, the signal and the receiver's own noise
    // grow or shrink with the gain together (the chip's AGC: as at 30 dB); and each bank stamped with the gain it was
    // taken at, as wifi-sdr does (BankMeta::gain_db). For the app's Auto gain (HDZero's, analog's).
    const float gscale = s.agc ? 1.f : static_cast<float>(std::pow(10.0, (s.gain_db - 30) / 20));
    m.gain_db = s.agc ? -1 : s.gain_db;
    auto q12 = [gscale](float v) {
      const int x = std::max(-2048, std::min(2047, static_cast<int>(std::lround(v * gscale))));
      return static_cast<uint64_t>(x & 0xFFF);
    };
    // PLAYRX_SIM_DEAF=S: from S seconds in, both paths deaf (a standing level, almost nothing moving, as the 8812BU
    // gave in flight) until Receiver::reprogram(); then again S seconds later
    // (by the clock: it lasts through stream restarts, as on the adapter)
    static const double deaf_at = std::getenv("PLAYRX_SIM_DEAF") ? std::atof(std::getenv("PLAYRX_SIM_DEAF")) : 0;
    static double deaf_from = -1;
    static bool deaf_now = false;
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    if (deaf_from < 0) deaf_from = wall + deaf_at;
    if (deaf_at > 0 && g_sim_deaf_cured.exchange(false) && deaf_now) deaf_now = false, deaf_from = wall + deaf_at;
    if (deaf_at > 0 && !deaf_now && wall >= deaf_from) deaf_now = true;
    const bool deaf = deaf_now;
    if (two) {
      const double tb = static_cast<double>(seq) * N / m.fs;
      // both video antennas rise ~10 dB as the quad passes the gate (so timing on Best of A/B still works)
      const float rise = static_cast<float>(1 + 2 * std::exp(-(dt / 0.25) * (dt / 0.25)));
      const std::complex<float> ha = fade(rays_a, tb) * rise * sig_scale, hb = fade(rays_b, tb) * rise * sig_scale;
      for (size_t i = 0; i < N; i++) {
        const float na = noise[np] * noise_scale, nb = noise[np + 1] * noise_scale;
        np = (np + 2) & (noise.size() - 1);
        const float nc = noise[np] * noise_scale, nd = noise[np + 1] * noise_scale;
        np = (np + 2) & (noise.size() - 1);  // B's noise its own, not A's of the next sample (a false lag of 1)
        const std::complex<float> xa = dcf(0, acc[i] * ha + std::complex<float>(na, nb), dcf_g),
                                  xb = dcf(1, acc[i] * hb + std::complex<float>(nc, nd), dcf_g);
        uint64_t w = q12(xa.real()) | (q12(xa.imag()) << 12) | (q12(xb.real()) << 24) | (q12(xb.imag()) << 36);
        if (deaf) w = q12(18.f + (i & 3)) | (q12(-7.f) << 12) | (q12(-14.f + (i & 1)) << 24) | (q12(9.f) << 36);  // DC, ~no noise
        std::memcpy(bank.data() + 8 * i, &w, 8);
      }
    } else
    for (size_t i = 0; i < N; i++) {
      const float na = noise[np], nb = noise[np + 1];
      np = (np + 2) & (noise.size() - 1);
      const float nc = noise[np], nd = noise[np + 1];
      np = (np + 2) & (noise.size() - 1);
      // path A (video antenna) also rises at the gate, less: ~-17 dB below its peak elsewhere on the lap
      const std::complex<float> ya = dcf(0, acc[i] * gate_a + std::complex<float>(na, nb), dcf_g),
                                yb = dcf(1, acc[i] * gate + std::complex<float>(nc, nd), dcf_g);
      uint64_t w = q12(ya.real()) | (q12(ya.imag()) << 12) | (q12(yb.real()) << 24) | (q12(yb.imag()) << 36);
      if (deaf) w = q12(18.f + (i & 3)) | (q12(-7.f) << 12) | (q12(-14.f + (i & 1)) << 24) | (q12(9.f) << 36);
      std::memcpy(bank.data() + 8 * i, &w, 8);
    }
    m.seq = seq++;
    _sink(bank.data(), bank.size(), m);
    {
      std::lock_guard<std::mutex> l(_m);
      _st.banks++;
    }
    t_next += std::chrono::nanoseconds(static_cast<int64_t>(N / m.fs * 1e9));
    std::this_thread::sleep_until(t_next);
  }
}

}  // namespace wsdr
