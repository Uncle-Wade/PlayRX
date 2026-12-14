#include "radio.h"
#include "keep_awake.h"
#include "mmcss.h"
#include "perf.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <type_traits>

#include "log.h"
#include "receiver.h"
#include "spectrum.h"
#include "stream88xx.h"

#include <sys/resource.h>
#include <unistd.h>
#ifdef __APPLE__
#include <pthread.h>
#include <pthread/qos.h>
#endif

namespace kp {

int64_t now_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

namespace {
constexpr double kFs = 40e6;
constexpr double kEdge = 16.5e6;     // usable +- span at 40 MS/s (BW40 DFIR is flat to ~17 MHz)
constexpr double kStep = 20e6;
// The bulk-IN transfers a watch at 40 MS/s on USB 3 keeps posted, where wifi-sdr posts 256 (fpvDROID #59). The stream
// thread is kept from the processor now and then, for milliseconds at a time, and meanwhile the adapter fills what is
// posted: 256 transfers hold 10.5 ms of a 40 MS/s stream, 768 hold 31.5. With nothing left to fill, the chip's packet
// engine wedges or the bank is late, and banks are lost (fpvDROID, a Pixel 8 Pro: 18 a minute with 768 against 183;
// Play RX's own help says many Windows PCs drop out about once a second at 40 MS/s). What it costs: a bank that
// waited comes that much later, where before it did not come at all; and every start of the stream posts them all
// (29 ms against 10), so a scan's steps, each a new start, keep wifi-sdr's number, as does 20 MS/s (256 hold 21 ms).
// WSDR_URB_DEPTH still sets the number instead, for every stream.
constexpr int kWatchDepth40 = 768;       // a hump up to ~13 MHz wide is fully inside some step's span
constexpr double kCapture = 0.09;    // s of IQ per scan step (60 ms acquisition + ~300 lines)
constexpr double kPsdSpan = 0.012;   // s of it for the spectrum
constexpr int kSettleBanks = 40;     // ~8 ms after a retune (chip AGC)

// Raise this thread's priority (the USB stream thread must never miss a chip deadline; the DSP thread
// must keep up). Best effort: logs what the OS allowed.
void boost_thread(const char *what) {
#ifdef __APPLE__
  // macOS has no per-thread nice: the highest quality-of-service class instead (Apple silicon also keeps such a
  // thread on the performance cores)
  const int rc = pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
  KP_LOGI("radio: %s thread QoS user-interactive: %s", what, rc == 0 ? "ok" : "refused");
#else
  const int tid = static_cast<int>(gettid());
  const int rc = setpriority(PRIO_PROCESS, tid, -10);
  KP_LOGI("radio: %s thread %d nice -10: %s", what, tid, rc == 0 ? "ok" : "refused");
  arx::power::high_qos_thread();  // Windows: never power throttled (keep_awake.h)
#endif
}

// The decoder's own thread, at its start: named after its radio ("slot 2 pictures") for the CPU readout.
void decoder_thread(const char *what) {
  const char *tag = thread_tag();
  arx::perf::name_thread(std::string(tag ? tag : "radio") + " " + what);
}

std::vector<double> scan_plan() {
  std::vector<double> p;
  // the common analog bands first (A, B, E, F, R: 5645..5945), then the low band (L: 5362..5621)
  for (double c = 5652e6; c <= 5940e6; c += kStep) p.push_back(c);
  for (double c = 5370e6; c <= 5630e6; c += kStep) p.push_back(c);
  return p;
}
}  // namespace

Radio::Radio(FrameSink frames, LineSink lines) : _frames(std::move(frames)), _lines(std::move(lines)) {}

Radio::~Radio() { close(); }

bool Radio::is_idle() {
  std::lock_guard<std::mutex> l(_m);
  return _mode == Mode::Idle;
}

void Radio::lowlat_thread() {
  thread_local int was = 0;
  const int on = _lowlat.load(std::memory_order_relaxed) ? 1 : 0;
  if (on == was) return;
  was = on;
  arx::mmcss_thread(on);
}

bool Radio::is_open() const {
  std::lock_guard<std::mutex> l(_m);
  return _open;
}

bool Radio::superspeed() const {
  std::lock_guard<std::mutex> l(_m);
  return _superspeed;
}

void Radio::open(int bus, const std::string &port) {
  close();
  auto log = std::make_shared<Logger>();
  auto rx = std::make_unique<wsdr::Receiver>(log);
  wsdr::RxSettings s;
  s.freq = 5769e6;
  s.rate_sel = 1;  // 40 MS/s
  s.wide = true;
  s.agc = true;
  KP_LOGI("radio: opening adapter %s", bus < 0 ? "(first found)" : (std::to_string(bus) + "-" + port).c_str());
  rx->open(wsdr::kPid8812bu, s, bus, port, -1);
  const auto caps = rx->caps();
  KP_LOGI("radio: %s, USB %s, fastest continuous rate %.1f MS/s", caps.chip.c_str(), caps.superspeed ? "3" : "2",
          wsdr::Receiver::rate_of(caps.min_rate_sel) / 1e6);
  if (!caps.superspeed) {
    // 40 MS/s does not stream on USB 2; open at a rate it can, so the stream still comes up for diagnostics
    s.rate_sel = caps.min_rate_sel;
    rx->set(s);
  }
  {
    std::lock_guard<std::mutex> l(_m);
    _superspeed = caps.superspeed;
    _chip = caps.chip;
    _open = true;
    _mode = Mode::Idle;
    _mode_epoch++;
    _req_hz = s.freq;
    _req_rate = s.rate_sel;
  }
  _banks = 0;
  _bytes = 0;
  _dropped = 0;
  _stop = false;
  _rx = std::move(rx);
  _ddropped = 0;
  _dsp = std::thread([this] { dsp_loop(); });
  kp::set_thread_hook(decoder_thread);  // the decoder's own thread (pictures): named
  _decoder = std::thread([this] { decode_loop(); });
  _rx->start([this](const uint8_t *b, size_t n, const wsdr::BankMeta &m) {
    on_bank(b, n, m.seq, m.gen, m.fs, m.centre_hz, m.shift_hz);
  });
}

namespace {
std::atomic<bool> g_more_cores{false};
}
// Battery saver (max): how many banks make ~5 ms of stream (bytes: one bank's; 8 bytes a sample)
size_t Radio::batch_banks(double fs, size_t bytes) {
  const double per = bytes >= 8 && fs > 0 ? static_cast<double>(bytes / 8) / fs : 0;
  return per > 0 ? std::max<size_t>(1, static_cast<size_t>(0.005 / per)) : 1;
}
void Radio::set_more_cores(bool on) { g_more_cores = on; }
namespace {
std::atomic<int> g_auto_fps{Radio::kAutoFpsSteps};
}
void Radio::set_auto_fps(int mode) { g_auto_fps = mode >= kAutoFpsOff && mode <= kAutoFpsSkip ? mode : kAutoFpsSteps; }
bool Radio::more_cores() { return g_more_cores.load(std::memory_order_relaxed); }

void Radio::close() {
  _stop = true;
  _qcv.notify_all();
  if (_rx) _rx->stop();
  if (_dsp.joinable()) _dsp.join();
  _dqcv.notify_all();
  if (_decoder.joinable()) _decoder.join();
  {
    std::lock_guard<std::mutex> l(_dqm);
    _dq.clear();
  }
  stop_hdz();
  _fe.reset();
  if (_rx) {
    _rx->close();
    _rx.reset();
    KP_LOGI("radio: closed");
  }
  std::lock_guard<std::mutex> l(_m);
  _open = false;
  _mode = Mode::Idle;
  std::lock_guard<std::mutex> q(_qm);
  _q.clear();
}

// Receiver stream thread: copy only.
void Radio::on_bank(const uint8_t *b, size_t n, uint64_t seq, uint32_t gen, double fs, double centre, double shift) {
  thread_local bool boosted = false;
  if (!boosted) {
    boosted = true;
    boost_thread("usb stream");
#ifdef ANALOGRX_SIM
    arx::perf::name_thread(_tag + " sim signal");  // the simulator makes the radio signal on this thread
#else
    arx::perf::name_thread(_tag + " usb");
#endif
  }
  lowlat_thread();
  std::vector<uint8_t> v;
  {
    std::lock_guard<std::mutex> l(_qm);
    if (!_pool.empty()) {
      v = std::move(_pool.back());
      _pool.pop_back();
    }
  }
  v.assign(b, b + n);
  bool wake = true;
  {
    std::lock_guard<std::mutex> l(_qm);
    const double t_s = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    // full (100 ms); low latency: also banks over 8 ms old (a backlog: dropped, not shown late; a burst is kept)
    while (!_q.empty() && (_q.size() >= _qcap || (_lowlat && t_s - _q.front().t_s > 0.008))) {
      _pool.push_back(std::move(_q.front().data));
      _q.pop_front();
      _dropped++;
    }
    _q.push_back(Bank{std::move(v), seq, gen, fs, centre, shift, t_s});
    // battery saver (max): the DSP thread woken once ~5 ms of banks are in, not for each one
    if (batching() && _q.size() < batch_banks(fs, n)) wake = false;
  }
  _banks++;
  _bytes += n;
  if (wake) _qcv.notify_one();
}

// Watching: the hardware centre on the 5 MHz grid whose offset from the pilot is nearest kAim (either side), so
// the video's swing (about +-2.5 MHz around the carrier) stays clear of the chip's DC point and inside the band.
// At 20 MS/s the stream is the adapter's 20 MHz filter's (wifi-sdr-0005): a carrier 5 MHz off the centre (a channel
// on the 5 MHz grid: the only other choice is the centre, the DC point) has its brightest colours trimmed slightly
// (75 % bars in the simulator through fpvDROID's model of the filter: yellow 82 % of its colour, cyan 92 %, the rest
// 96-100 %), against ~2 dB less noise than the folded stream before it (fpvDROID #60, on air). On an 8812BU's own
// capture at 20 MS/s (Play RX, 2026-12-05, 5880 MHz tuned 5 MHz beside) the carrier swung 3.0 to 7.5 MHz from the
// centre: white's upper colour sideband (+3.58 MHz) at ~11 MHz, past the stream's edge.
static double offset_centre(double hz, double fs) {
  const double aim = fs >= 40e6 ? 6e6 : 4e6;
  const double c0 = std::round(hz / 5e6) * 5e6;
  double best = c0, err = 1e18;
  for (int k = -3; k <= 3; k++) {
    const double c = c0 + k * 5e6, e = std::fabs(std::fabs(hz - c) - aim);
    if (e < err) err = e, best = c;
  }
  return best;
}

void Radio::set_filter20(bool on) {
  if (_filter20.exchange(on) == on || !_rx) return;
  wsdr::RxSettings s = _rx->settings();
  s.filter20 = on;
  _rx->set(s);  // (a hardware change: the stream restarts with it)
  KP_LOGI("radio: 20 MHz receive filter at 20 MS/s %s", on ? "on" : "off (devourer's: 10-20 MHz folds in)");
}

bool Radio::set_offset_tuning(bool on) {
  std::lock_guard<std::mutex> l(_m);
  if (_offset == on) return false;
  _offset = on;
  return true;
}

void Radio::tune(double hz, int rate_sel, bool watching, bool hdz) {
  wsdr::RxSettings s = _rx->settings();
  s.freq = hz;
  {
    std::lock_guard<std::mutex> l(_m);
    // HDZero fills 23.4 MHz of the 40: it stays in the middle (its decoder takes the chip's small DC offset)
    s.centre = watching && _offset && !hdz ? offset_centre(hz, wsdr::Receiver::rate_of(rate_sel)) : 0;
  }
  if (s.centre > 0)
    KP_LOGI("radio: hardware centre %.0f MHz (pilot %+.1f MHz beside it, off the DC point)", s.centre / 1e6, (hz - s.centre) / 1e6);
  s.rate_sel = rate_sel;
  s.wide = true;
  s.allow_gapped = rate_sel == 0;  // 80 MS/s only gapped (timing only: a wide view of several channels)
  s.filter20 = _filter20.load();   // (wifi-sdr-0007: the 20 MHz receive filter at 20 MS/s)
  s.depth = watching && rate_sel == 1 && _superspeed ? kWatchDepth40 : 0;  // (wifi-sdr-0008: 0 is wifi-sdr's own)
  {
    std::lock_guard<std::mutex> l(_m);
    // fixed; or Auto: the app's pick for an analog watch (gain_control.h), the gate's scale for timing, kScan for a
    // scan. Never the chip's AGC (its frame detector steps the gain about once a line on FM video: black streaks)
    s.agc = false;
    s.gain_db = _gain_db >= 0 ? _gain_db
                : _gain_use == GainUse::Watch ? _ag_db
                : _gain_use == GainUse::Timing ? GainControl::kTop
                : GainControl::kScan;
    if (hdz) s.gain_db = _hgain;  // HDZero: its own gain (radio_hdz.cpp)
  }
  _rx->set(s);
  std::lock_guard<std::mutex> l(_m);
  _req_hz = hz;
  _req_rate = rate_sel;
}

void Radio::scan() {
  std::lock_guard<std::mutex> l(_m);
  _resume_hz = _mode == Mode::Watch ? _watch_hz : 0;
  _mode = Mode::Scan;
  _mode_epoch++;
}

void Radio::time_channels(const std::vector<double> &hz) {
  std::lock_guard<std::mutex> l(_m);
  _time_req_hz.assign(hz.begin(), hz.begin() + std::min<size_t>(hz.size(), kMaxTimed));
  _mode = Mode::Timing;
  _mode_epoch++;
}

void Radio::watch(double hz, Kind kind) {
  std::lock_guard<std::mutex> l(_m);
  _watch_hz = hz;
  _watch_kind = kind;
  _mode = Mode::Watch;
  _mode_epoch++;
}

Kind Radio::watch_kind() const {
  std::lock_guard<std::mutex> l(_m);
  return _watch_kind;
}

void Radio::idle() {
  std::lock_guard<std::mutex> l(_m);
  _mode = Mode::Idle;
  _mode_epoch++;
}

void Radio::set_watch_rate(int rate_sel) {
  std::lock_guard<std::mutex> l(_m);
  _watch_rate = rate_sel;
}

void Radio::set_gain(double db) {
  std::lock_guard<std::mutex> l(_m);
  _gain_db = db;
  _gc.set_by_hand(db);
}

void Radio::set_diversity(int mode) { _diversity = mode; }


std::vector<Pilot> Radio::pilots() {
  std::lock_guard<std::mutex> l(_m);
  return _pilots;
}

void Radio::unpack(const Bank &b, std::vector<cf> &out) {
  const size_t ns = b.data.size() / 8;
  out.resize(ns);
  const uint8_t *p = b.data.data();
  for (size_t i = 0; i < ns; i++) {
    uint64_t w;
    std::memcpy(&w, p + 8 * i, 8);
    out[i] = cf(static_cast<float>(wsdr::la_i(w)), static_cast<float>(wsdr::la_q(w)));
  }
}

void Radio::unpack_b(const Bank &b, std::vector<cf> &out) {
  const size_t ns = b.data.size() / 8;
  out.resize(ns);
  const uint8_t *p = b.data.data();
  for (size_t i = 0; i < ns; i++) {
    uint64_t w;
    std::memcpy(&w, p + 8 * i, 8);
    // path B: I [35:24], Q [47:36] (kDmaBothPaths8822b), sign-extended like la_i / la_q
    out[i] = cf(static_cast<float>(static_cast<int64_t>(w << 28) >> 52), static_cast<float>(static_cast<int64_t>(w << 16) >> 52));
  }
}

// One pass over the bank's words for both paths and their power: 32-bit halves (no 64-bit arithmetic shift, which
// SSE2 lacks) and integer sums, so the compiler vectorises it. Path A: I [11:0], Q [23:12]; path B (kDmaBothPaths8822b):
// I [35:24], Q [47:36]; each a 12-bit signed value.
void Radio::unpack_ab(const Bank &b, bool want_b, double &pa, double &pb) {
  const size_t ns = b.data.size() / 8;
  _iq.resize(ns);
  if (want_b) _iqb.resize(ns);
  const uint8_t *p = b.data.data();
  float *af = reinterpret_cast<float *>(_iq.data()), *bf = want_b ? reinterpret_cast<float *>(_iqb.data()) : nullptr;
  int64_t sa = 0, sb = 0;
  const auto run = [&](auto with_b) {
    for (size_t i = 0; i < ns; i++) {
      uint32_t lo, hi;
      std::memcpy(&lo, p + 8 * i, 4);
      std::memcpy(&hi, p + 8 * i + 4, 4);
      const uint32_t m = (lo >> 24) | (hi << 8);  // bits 24..55 of the word
      const int32_t ai = static_cast<int32_t>(lo << 20) >> 20, aq = static_cast<int32_t>(lo << 8) >> 20;
      const int32_t bi = static_cast<int32_t>(m << 20) >> 20, bq = static_cast<int32_t>(m << 8) >> 20;
      af[2 * i] = static_cast<float>(ai);
      af[2 * i + 1] = static_cast<float>(aq);
      if constexpr (decltype(with_b)::value) {
        bf[2 * i] = static_cast<float>(bi);
        bf[2 * i + 1] = static_cast<float>(bq);
      }
      sa += ai * ai + aq * aq;
      sb += bi * bi + bq * bq;
    }
  };
  if (want_b) run(std::true_type{});
  else run(std::false_type{});
  pa = static_cast<double>(sa);
  pb = static_cast<double>(sb);
}

void Radio::dsp_loop() {
  boost_thread("dsp");
  arx::perf::name_thread(_tag + " demod");
  Bank b;
  _load_t0_ms = now_ms();
  while (!_stop) {
    {
      std::unique_lock<std::mutex> l(_qm);
      _qcv.wait_for(l, std::chrono::milliseconds(batching() ? 20 : 200), [&] { return !_q.empty() || _stop; });
      if (_q.empty()) {
        if (_rx && !_rx->status().running) {
          KP_LOGE("radio: receiver stopped: %s", _rx->status().error.c_str());
          break;
        }
        continue;
      }
      b = std::move(_q.front());
      _q.pop_front();
    }
    const auto t0 = std::chrono::steady_clock::now();
    Mode mode;
    uint64_t epoch;
    {
      std::lock_guard<std::mutex> l(_m);
      mode = _mode;
      epoch = _mode_epoch;
    }
    const bool fresh = epoch != _epoch_seen;
    _epoch_seen = epoch;
    // Play RX: the adapter's own light on while this feed's picture is locked (wifi-sdr-0018: the 8812BU's LED; the
    // stream applies it a few banks later). Scanning, a spare, no picture: off.
    _rx->set_led(mode == Mode::Watch && _video_ok.load(std::memory_order_relaxed));
    if (fresh) {
      // a mode change: set the radio up for it (a new watch builds a new decoder)
      _fe.reset();
      _fe_gen = ~0u;
      _auto_rate = 0;  // (decoding behind: judged afresh)
      _auto_rate_now = 0;
      _auto_q_since_ms = 0;
      _auto_hold_ms = kAutoHoldMs;
      _auto_up_ms = INT64_MIN / 2;
      _skipping = false;
      _skip_seen_ms = INT64_MIN / 2;
      reset_hdz();
      _live_kind = Kind::Analog;
      _lv_comp_db = _lv_comp_next = 0;
      _lv_comp_delay = 0;
      _gain_use = GainUse::Scan;
      _ag_status = -1;
      {
        std::lock_guard<std::mutex> l(_m);
        if (mode == Mode::Watch) _live_kind = _watch_kind;
        _vstats = DecoderStats{};  // (the decoder before: its picture numbers are not this watch's)
        _fps = 0;
      }
      if (mode == Mode::Watch && _live_kind == Kind::Hdz) {
        double hz;
        {
          std::lock_guard<std::mutex> l(_m);
          hz = _watch_hz;
        }
        begin_watch_hdz();
        KP_LOGI("radio: watch %.3f MHz as HDZero at 40 MS/s, gain %.0f dB", hz / 1e6, _hgain);
        tune(hz, 1, true, true);
      } else if (mode == Mode::Watch) {
        double hz;
        {
          std::lock_guard<std::mutex> l(_m);
          hz = _watch_hz;
        }
        // Watch at 40 MS/s with the chip's AGC. At 20 MS/s (20 MHz channel) the X200 Pro's adapter streams
        // runs of 120 frozen samples (~3900/s with AGC: grey streaks with a coloured tail); fixed gain avoids
        // them only below saturation. 40 MS/s: none, and 60 s with colour decoding: 0 bank-deadline restarts.
        KP_LOGI("radio: watch %.3f MHz", hz / 1e6);
        int rate;
        bool autog;
        {
          std::lock_guard<std::mutex> l(_m);
          rate = _watch_rate;
          autog = _gain_db < 0;
        }
        // Auto gain: kTop for a new carrier, the rung it had for the same one; the levels for lap timing stay on
        // kTop's scale (measure)
        _gc.watch_started(hz);
        _gain_use = GainUse::Watch;
        _ag_db = _gc.picked_db();
        _ag_settle = GainControl::kSettleBanks;
        if (autog) {
          _lv_comp_db = _lv_comp_next = static_cast<float>(GainControl::kTop - _ag_db);
          _ag_status = _ag_db;
          KP_LOGI("radio: auto gain, %.0f dB to start", _ag_db);
        }
        tune(hz, rate, true);
      } else if (mode == Mode::Scan) {
        _plan = scan_plan();
        _step = 0;
        _cap.clear();
        _settle = -1;
        KP_LOGI("radio: scan, %zu steps", _plan.size());
        tune(_plan[0], 1);
      } else if (mode == Mode::Timing) {
        {
          std::lock_guard<std::mutex> l(_m);
          _time_hz = _time_req_hz;
          _vstats = DecoderStats{};  // no video in this mode: no stale picture numbers in the status
          _fps = 0;
        }
        _gain_use = GainUse::Timing;
        if (!_time_hz.empty()) {
          const auto [lo, hi] = std::minmax_element(_time_hz.begin(), _time_hz.end());
          const double span = *hi - *lo;
          _time_centre = (*lo + *hi) / 2;
          _time_rate = _time_hz.size() == 1 ? 2 : span <= 20e6 ? 1 : 0;  // 20 MS/s, 40 MS/s, 80 MS/s gapped
          _time_settle = -1;
          _tl_n = 0;
          _tl_last = 0;
          std::string list;
          for (double h : _time_hz) list += (list.empty() ? "" : ", ") + std::to_string(static_cast<int>(h / 1e6));
          KP_LOGI("radio: timing only, %s MHz at %s", list.c_str(),
                  _time_rate == 2 ? "20 MS/s" : _time_rate == 1 ? "40 MS/s" : "80 MS/s gapped");
          // one channel: beside it (off the DC point) like watch; several: the middle (between the carriers)
          tune(_time_hz.size() == 1 ? _time_hz[0] : _time_centre, _time_rate, _time_hz.size() == 1);
        }
      }
    }
    switch (mode) {
    case Mode::Watch:
      if (_live_kind == Kind::Hdz) handle_watch_hdz(b);
      else handle_watch(b);
      break;
    case Mode::Scan: handle_scan(b); break;
    case Mode::Timing: handle_timing(b); break;
    case Mode::Idle: break;
    }
    {
      std::lock_guard<std::mutex> l(_qm);
      if (_pool.size() < _qcap) _pool.push_back(std::move(b.data));
    }
    _busy_s += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    const int64_t t = now_ms();
    if (t - _load_t0_ms >= 1000) {
      std::lock_guard<std::mutex> l(_m);
      _load = _busy_s / ((t - _load_t0_ms) / 1000.0);
      _busy_s = 0;
      _load_t0_ms = t;
      if (++_status_ticks % 5 == 0 && _mode == Mode::Watch && _watch_kind == Kind::Hdz)
        KP_LOGI("status: watch %.1f MHz HDZero, cpu dsp %.0f%% front end %.0f%% equalize+decode %.0f%%, dropped usb %llu "
                "front end %llu equalize %llu, restarts %llu, %s carrier %.0f Hz clock %.1f ppm evm %.1f dB, fps %.0f, "
                "gain %.0f dB level %.0f", _watch_hz / 1e6, _load * 100, _hfload * 100, _heload * 100,
                (unsigned long long)_dropped.load(), (unsigned long long)_hfdropped.load(),
                (unsigned long long)_hedropped.load(), (unsigned long long)(_rx ? _rx->status().restarts : 0),
                _hstat.locked ? "locked" : "searching", _hstat.carrier_hz, _hstat.clock_ppm, _hstat.evm_db, _hfps,
                _hgain_status, _hlevel_rms);
      else if (_status_ticks % 5 == 0 && _mode == Mode::Watch)
        KP_LOGI("status: watch %.1f MHz, cpu demod %.0f%% decode %.0f%%, dropped usb %llu decode %llu, restarts %llu, "
                "stale %llu, %s %s lock %.2f fps %.0f, acq %llu lost %llu rephase %llu, gaps bridged %llu dropped %llu, "
                "upside down %llu, level A %.1f B %.1f dBFS (moving A %.1f B %.1f, standing A %.1f B %.1f)%s", _watch_hz / 1e6, _load * 100, _dload * 100,
                (unsigned long long)_dropped.load(), (unsigned long long)_ddropped.load(),
                (unsigned long long)(_rx ? _rx->status().restarts : 0),
                (unsigned long long)(_rx ? _rx->status().stale : 0),  // (banks with samples the ADC never wrote: wifi-sdr-0008)
                _vstats.std_name,
                _vstats.colour ? "colour" : "grey", _vstats.lock_recent, _fps,
                (unsigned long long)_vstats.acquisitions, (unsigned long long)_vstats.losses,
                (unsigned long long)_vstats.rephases, (unsigned long long)_vstats.gaps_filled,
                (unsigned long long)_vstats.vgaps, (unsigned long long)_vstats.upside_down,
                _lvl_a_db.load(std::memory_order_relaxed), _lvl_b_db.load(std::memory_order_relaxed),
                _ac_a_db.load(std::memory_order_relaxed), _ac_b_db.load(std::memory_order_relaxed),
                _dc_a_db.load(std::memory_order_relaxed), _dc_b_db.load(std::memory_order_relaxed),
                _auto_rate_now.load() == 1 ? ", behind: 30 fps" : _auto_rate_now.load() == 2 ? ", behind: 1 field in 4" :
                _auto_rate_now.load() == 3 ? ", behind: skipping late pictures" : "");
    }
  }
}

// IQ capture, for testing the decoder on a real signal (kp_replay, or the decoder's bench tools). Started by a file
// named capture-iq.txt in the current folder (the app's folder when started from there), which holds how many
// seconds to take (default 8, at most 60): the first radio that is watching analog video takes them into
// iq\cap-<date>-<time>-<MHz>.cs16 (path A) and -b.cs16 (path B), int16 I, Q (the 12-bit values x 16, as wsdr_probe
// writes them), with a .json beside them (sample rate, centre, carrier, banks lost). capture-iq.status says how it
// is going. The samples are written on a thread of their own; a disk that falls 512 MB behind loses banks (counted
// in the .json), never the stream.
namespace {
struct IqCapture {
  std::mutex m;
  std::condition_variable cv;
  std::deque<std::vector<int16_t>> qa, qb;
  size_t queued = 0;
  std::atomic<bool> on{false};
  bool stop = false;
  std::thread th;
  FILE *fa = nullptr, *fb = nullptr;
  std::string base;
  uint64_t want = 0, took = 0, lost_banks = 0, last_seq = 0;
  double fs = 0, centre = 0, shift = 0;
  std::atomic<int64_t> last_poll_ms{0};
};
IqCapture g_cap;

void cap_status(const std::string &text) {
  std::ofstream f("capture-iq.status", std::ios::trunc);
  f << text << "\n";
}

void cap_writer() {
  for (;;) {
    std::vector<int16_t> a, b;
    {
      std::unique_lock<std::mutex> l(g_cap.m);
      g_cap.cv.wait(l, [] { return !g_cap.qa.empty() || g_cap.stop; });
      if (g_cap.qa.empty() && g_cap.stop) break;
      a = std::move(g_cap.qa.front());
      b = std::move(g_cap.qb.front());
      g_cap.qa.pop_front();
      g_cap.qb.pop_front();
      g_cap.queued -= (a.size() + b.size()) * 2;
    }
    std::fwrite(a.data(), 2, a.size(), g_cap.fa);
    std::fwrite(b.data(), 2, b.size(), g_cap.fb);
  }
  std::fclose(g_cap.fa);
  std::fclose(g_cap.fb);
  std::ofstream j(g_cap.base + ".json", std::ios::trunc);
  char buf[512];
  std::snprintf(buf, sizeof buf,
                "{\"sample_rate\": %.0f, \"centre_hz\": %.0f, \"vtx_hz\": %.0f, \"samples\": %llu, \"banks_lost\": %llu, "
                "\"source\": \"Play RX IQ capture, path A (path B: -b.cs16)\"}\n",
                g_cap.fs, g_cap.centre, g_cap.centre + g_cap.shift, (unsigned long long)g_cap.took,
                (unsigned long long)g_cap.lost_banks);
  j << buf;
  cap_status("done " + g_cap.base + ".cs16 (" + std::to_string(g_cap.took / g_cap.fs) + " s, banks lost " +
             std::to_string(g_cap.lost_banks) + ")");
  KP_LOGI("IQ capture: done, %s.cs16, %.1f s, %llu banks lost", g_cap.base.c_str(), g_cap.took / g_cap.fs,
          (unsigned long long)g_cap.lost_banks);
}

// A bank of the stream being watched (the DSP thread of whichever radio has the capture).
void cap_bank(const void *owner, const std::vector<uint8_t> &data, uint64_t seq, double fs, double centre, double shift) {
  static const void *s_owner = nullptr;
  const int64_t t = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
  if (!g_cap.on) {
    if (t - g_cap.last_poll_ms < 500) return;
    g_cap.last_poll_ms = t;
    static std::mutex start_m;
    std::lock_guard<std::mutex> sl(start_m);
    if (g_cap.on || !std::filesystem::exists("capture-iq.txt")) return;
    if (g_cap.th.joinable()) g_cap.th.join();  // (the last one's writer has finished: on is cleared when it is told to stop)
    double secs = 8;
    {
      std::ifstream f("capture-iq.txt");
      f >> secs;
      if (!(secs > 0)) secs = 8;
      secs = std::min(secs, 60.0);
    }
    std::error_code ec;
    std::filesystem::remove("capture-iq.txt", ec);
    std::filesystem::create_directories("iq", ec);
    char name[96];
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &now);
#else
    localtime_r(&now, &tm);
#endif
    std::snprintf(name, sizeof name, "iq/cap-%04d%02d%02d-%02d%02d%02d-%.0f", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                  tm.tm_hour, tm.tm_min, tm.tm_sec, (centre + shift) / 1e6);
    g_cap.base = name;
    g_cap.fa = std::fopen((g_cap.base + ".cs16").c_str(), "wb");
    g_cap.fb = std::fopen((g_cap.base + "-b.cs16").c_str(), "wb");
    if (!g_cap.fa || !g_cap.fb) {
      if (g_cap.fa) std::fclose(g_cap.fa);
      if (g_cap.fb) std::fclose(g_cap.fb);
      cap_status("error: could not open " + g_cap.base + ".cs16");
      return;
    }
    g_cap.want = static_cast<uint64_t>(secs * fs);
    g_cap.took = g_cap.lost_banks = 0;
    g_cap.last_seq = seq - 1;
    g_cap.fs = fs, g_cap.centre = centre, g_cap.shift = shift;
    g_cap.stop = false;
    g_cap.queued = 0;
    g_cap.th = std::thread(cap_writer);
    s_owner = owner;
    g_cap.on = true;
    cap_status("capturing " + g_cap.base + ".cs16, " + std::to_string(secs) + " s");
    KP_LOGI("IQ capture: %.0f s of %.1f MHz (%.0f MS/s) into %s.cs16", secs, (centre + shift) / 1e6, fs / 1e6, g_cap.base.c_str());
  }
  if (owner != s_owner) return;
  if (fs != g_cap.fs || centre != g_cap.centre) {  // retuned: the capture ends there
    g_cap.want = g_cap.took;
  }
  if (g_cap.took < g_cap.want) {
    if (seq != g_cap.last_seq + 1) g_cap.lost_banks += seq - g_cap.last_seq - 1;
    g_cap.last_seq = seq;
    const size_t ns = data.size() / 8;
    std::vector<int16_t> a(2 * ns), bb(2 * ns);
    const uint8_t *p = data.data();
    for (size_t i = 0; i < ns; i++) {
      uint64_t w;
      std::memcpy(&w, p + 8 * i, 8);
      a[2 * i] = static_cast<int16_t>(wsdr::la_i(w) * 16);
      a[2 * i + 1] = static_cast<int16_t>(wsdr::la_q(w) * 16);
      bb[2 * i] = static_cast<int16_t>((static_cast<int64_t>(w << 28) >> 52) * 16);  // path B: I [35:24], Q [47:36]
      bb[2 * i + 1] = static_cast<int16_t>((static_cast<int64_t>(w << 16) >> 52) * 16);
    }
    std::lock_guard<std::mutex> l(g_cap.m);
    if (g_cap.queued > (512u << 20)) {
      g_cap.lost_banks++;
    } else {
      g_cap.queued += (a.size() + bb.size()) * 2;
      g_cap.qa.push_back(std::move(a));
      g_cap.qb.push_back(std::move(bb));
      g_cap.took += ns;
    }
    g_cap.cv.notify_one();
    return;
  }
  {
    std::lock_guard<std::mutex> l(g_cap.m);
    g_cap.stop = true;
  }
  g_cap.cv.notify_one();
  g_cap.on = false;  // (the writer finishes the queue; the next start joins it)
}
}  // namespace

void Radio::handle_watch(Bank &b) {
  lowlat_thread();  // the DSP thread
  double req;
  {
    std::lock_guard<std::mutex> l(_m);
    req = _req_hz;
  }
  // ignore banks from before the retune
  if (std::fabs(b.centre_hz + b.shift_hz - req) > 1e3) return;
  // (after a reprogram, a fresh decoder for the restarted stream: the old one's lock was taken on the flat input, and
  // would be held for seconds; acquiring afresh takes ~0.1 s)
  const bool renew = _fe_renew && b.gen != _fe_gen;
  if (renew) {
    _fe_renew = false;
    KP_LOGI("radio: a fresh decoder after reprogramming");
  }
  const bool nf = _nf.load(std::memory_order_relaxed);
  if (_fe && nf != _fe_nf) KP_LOGI("radio: noise filter %s: a fresh decoder", nf ? "on" : "off");
  if (!_fe || renew || b.fs != _fe_fs || b.shift_hz != _fe_shift || nf != _fe_nf) {
    DecoderOpts o;
    o.channel_filter = _fe_nf = nf;  // (off: HD's "filter always in" has nothing to put in either)
    _fe = std::make_shared<FrontEnd>(b.fs, b.shift_hz, _frames, o);
    if (_lines) _fe->set_lines([this](const Line &l) {  // AnalogRX low latency: every line to _lines,
      Line c = l;                                      // stamped with when its samples came in from USB
      c.t_s = _dec_t;
      _lines(c);
    });
    _fe_fs = b.fs;
    _fe_shift = b.shift_hz;
    // no weights or noise estimates from the last carrier; the paths' time offset from the one known at this rate
    _comb.reset(b.fs);
    _fb_stage = 0, _fb_bad_since = _fb_good_since = _fb_back_t = 0;
  } else if (b.gen != _fe_gen) {
    // same settings: keep the decoder; it re-phases onto the restarted stream within a few lines
    std::string why;
    if (_rx) why = _rx->status().last_fault;
    KP_LOGW("radio: stream restarted (gen %u, %s), decoder keeps going", b.gen, why.c_str());
  }
  const bool same_stream = b.gen == _fe_gen;
  _fe_gen = b.gen;
  // a bank missing before this one (dropped from the full USB queue when the PC fell behind, a late
  // bank, a restart): the decoder must not draw on across the hole as if the samples were continuous. Within one
  // stream the banks are numbered and all the same size, so how many samples are missing is known: the decoder
  // bridges a short hole (FrontEnd::gap) instead of losing the field
  bool gap = b.seq != _dsp_last_seq + 1;
  uint64_t lost = 0;
  if (gap && same_stream && b.seq > _dsp_last_seq && b.fs > 0)
    lost = (b.seq - _dsp_last_seq - 1) * static_cast<uint64_t>(static_cast<double>(b.data.size() / 8) * _fe->fs_demod() / b.fs + 0.5);
  _dsp_last_seq = b.seq;
  cap_bank(this, b.data, b.seq, b.fs, b.centre_hz, b.shift_hz);  // IQ capture (capture-iq.txt), when asked for
  {  // HD (steady picture, channel filter) and Sharp OSD (clean colour at sharp edges, still weave); battery saver
    const int bat = _battery.load(std::memory_order_relaxed);
    PictureOpts po;
    po.denoise = po.channel_filter = _hd.load() && bat == 0;
    po.edge_colour = po.still_weave = _osd.load() && bat == 0;
    po.rate = _lowlat.load(std::memory_order_relaxed) ? 0 : bat == 2 ? 1 : bat >= 3 ? 2 : 0;
    po.rate = std::max<unsigned>(po.rate, static_cast<unsigned>(_auto_rate));  // decoding behind (auto_rate_tick)
    if (_skipping) po.rate = 3;  // Skip late pictures: none drawn while decoding is behind (auto_rate_tick)
    _fe->set_picture(po);
  }
  const int div = _diversity.load();
  const bool comb = div != kDivOff;
  double pa, pb;
  unpack_ab(b, comb, pa, pb);
  if (_gain_use == GainUse::Watch && _gc.automatic()) auto_gain(b, comb);
  measure(b, pa, pb);
  if (!_iq.empty()) {  // each antenna's level, for the status line (a fade, or the transmitter gone at once)
    const auto dbfs = [&](double p) { return static_cast<float>(10 * std::log10(std::max(p / _iq.size(), 1e-3) / (2048.0 * 2048.0))); };
    _lvl_a_db.store(dbfs(pa), std::memory_order_relaxed);
    _lvl_b_db.store(dbfs(pb), std::memory_order_relaxed);
    {  // the moving and the standing part of each path, every bank (a pass over it: the deaf-receiver watch)
      const auto split = [&](const std::vector<cf> &x, double p, std::atomic<float> &ac, std::atomic<float> &dc) {
        std::complex<double> m{};
        for (const cf &v : x) m += std::complex<double>(v);
        m /= static_cast<double>(x.size());
        const double d = std::norm(m), a = std::max(p / x.size() - d, 0.0);
        ac.store(static_cast<float>(10 * std::log10(std::max(a, 1e-3) / (2048.0 * 2048.0))), std::memory_order_relaxed);
        dc.store(static_cast<float>(10 * std::log10(std::max(d, 1e-3) / (2048.0 * 2048.0))), std::memory_order_relaxed);
      };
      split(_iq, pa, _ac_a_db, _dc_a_db);
      if (comb && _iqb.size() == _iq.size()) split(_iqb, pb, _ac_b_db, _dc_b_db);
    }
  }
  deaf_watch(now_ms(), comb);
  if (div != _diversity_was) {
    _comb.reset(b.fs, div == kDivBest);
    _diversity_was = div;
    _fb_stage = 0, _fb_bad_since = _fb_good_since = 0, _fb_hold_ms = 0;
    KP_LOGI("radio: video antennas %s", div == kDivCombine ? "A + B combined" : div == kDivBest ? "the cleaner of A and B" : "A only");
  }
  const int64_t tnow = now_ms();
  // the picture lost with both antennas in use: other ways tried until one locks (diversity_fallback)
  const int way = comb ? diversity_fallback(div, b.fs, tnow, pa, pb, _iq.size()) : 0;
  // a hole before this bank: the combiner must not delay a path with samples from before it
  if (gap) _comb.cut();
  if (way == 2) {
    // A alone: as with Diversity off
  } else if (way == 3) {
    _iq.swap(_iqb);  // B alone
  } else if (comb) {
    _comb.process(_iq.data(), _iqb.data(), std::min(_iq.size(), _iqb.size()));
  }
  if (tnow - _comb_t0_ms >= 1000) {
    _comb_t0_ms = tnow;
    ComboStatus cs;
    cs.mode = div;
    cs.fallback = comb ? _fb_stage : 0;
    if (comb) cs.s = _comb.take_stats();
    bool news;
    {
      std::lock_guard<std::mutex> l(_m);
      news = comb && (_comb_status.mode == kDivOff || cs.s.lag != _comb_status.s.lag || cs.s.lag_measured != _comb_status.s.lag_measured);
      _comb_status = cs;
    }
    if (news)
      KP_LOGI("radio: antenna B taken as %d samples (%.0f ns) ahead of A, %s", cs.s.lag, cs.s.lag / b.fs * 1e9,
              cs.s.lag_measured ? "measured" : "none until measured");
  }
  std::vector<float> d;
  {
    std::lock_guard<std::mutex> l(_dqm);
    if (!_dpool.empty()) {
      d = std::move(_dpool.back());
      _dpool.pop_back();
    }
  }
  std::vector<uint8_t> bad;
  _fe->demod(_iq.data(), _iq.size(), d, &bad);
  {
    std::lock_guard<std::mutex> l(_dqm);
    // ~26 ms behind (low latency: over 8 ms since the oldest arrived): drop the oldest (the decoder re-phases)
    const double tq = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    bool dropped = false;
    while (!_dq.empty() && (_dq.size() >= 128 || (_lowlat && tq - _dq.front().t_s > 0.008))) {
      DBlock &x = _dq.front();
      // the block after the dropped ones carries the gap: theirs, and the samples of these
      const bool known = (!_dgap || _dlost > 0) && (!x.gap || x.lost > 0) && x.fe == _fe;
      _dlost = known ? _dlost + x.lost + x.d.size() : 0;
      _dpool.push_back(std::move(x.d));
      _dq.pop_front();
      _ddropped++;
      _dgap = dropped = true;
    }
    if (_dgap && !_dq.empty()) {
      DBlock &x = _dq.front();
      x.lost = (!x.gap || x.lost > 0) && _dlost > 0 ? x.lost + _dlost : 0;
      x.gap = true;
      _dgap = false;
      _dlost = 0;
    }
    uint64_t lost_all = lost;
    if (_dgap) lost_all = (!gap || lost > 0) && _dlost > 0 ? lost + _dlost : 0;
    _dq.push_back(DBlock{_fe, std::move(d), std::move(bad), b.t_s, gap || _dgap, lost_all});
    _dgap = false;
    _dlost = 0;
    auto_rate_tick(_dq.size(), b.fs > 0 ? static_cast<double>(b.data.size() / 8) / b.fs : 0, dropped);
    // battery saver (max): the decoding thread woken once ~5 ms of blocks are in
    if (batching() && _dq.size() < batch_banks(b.fs, b.data.size())) return;
  }
  _dqcv.notify_one();
}

// AnalogRX: the power on each antenna path (~1 ms points) and an averaged spectrum of path A (~10/s).
// Total power of the stream, i.e. of the ~35 MHz the chip passes around the pilot's channel; the next
// raceband channel (37 MHz away) is mostly outside it.
void Radio::measure(const Bank &b) {
  const size_t ns = b.data.size() / 8;
  const uint8_t *p = b.data.data();
  double pa = 0, pb = 0;
  for (size_t i = 0; i < ns; i++) {
    uint64_t w;
    std::memcpy(&w, p + 8 * i, 8);
    const int ai = wsdr::la_i(w), aq = wsdr::la_q(w);
    // path B: I [35:24], Q [47:36] (kDmaBothPaths8822b), sign-extended like la_i / la_q
    const int bi = static_cast<int>(static_cast<int64_t>(w << 28) >> 52);
    const int bq = static_cast<int>(static_cast<int64_t>(w << 16) >> 52);
    pa += ai * ai + aq * aq;
    pb += bi * bi + bq * bq;
  }
  measure(b, pa, pb);
}

void Radio::measure(const Bank &b, double pa, double pb) {
  const size_t ns = b.data.size() / 8;
  // HDZero: the gain moves with the signal; the levels stay on the gate gain's scale (a change lands ~6 banks on)
  if (_lv_comp_delay > 0 && --_lv_comp_delay == 0) _lv_comp_db = _lv_comp_next;
  if (_lv_n == 0) _lv_t = b.t_s;
  _lv_acc_a += pa;
  _lv_acc_b += pb;
  _lv_n += ns;
  if (++_lv_banks >= 5) {  // 5 banks of 8192 at 40 MS/s ~ 1 ms
    constexpr double fs2 = 2048.0 * 2048.0;  // 12-bit full scale
    auto db = [](double pw) { return static_cast<float>(10 * std::log10(pw / fs2 + 1e-12)); };
    const Level lv{_lv_t, db(_lv_acc_a / _lv_n) + _lv_comp_db, db(_lv_acc_b / _lv_n) + _lv_comp_db};
    std::lock_guard<std::mutex> l(_lm);
    _levels.push_back(lv);
    while (_levels.size() > 30000) _levels.pop_front();
    _lv_acc_a = _lv_acc_b = 0;
    _lv_n = 0;
    _lv_banks = 0;
  }
  // spectrum: a Hann-windowed 1024-point FFT of the start of every 4th bank, averaged, published every ~100 ms
  constexpr int kN = 1024;
  if ((_psd_banks++ & 3) == 0 && _iq.size() >= static_cast<size_t>(kN)) {
    if (_sp_win.empty()) {
      _sp_win.resize(kN);
      _sp_acc.assign(kN, 0.0);
      for (int i = 0; i < kN; i++) _sp_win[i] = static_cast<float>(0.5 - 0.5 * std::cos(2 * M_PI * i / kN));
    }
    _sp_tmp.resize(kN);
    for (int i = 0; i < kN; i++) _sp_tmp[i] = _iq[i] * _sp_win[i];
    fft_inplace(_sp_tmp.data(), kN);
    for (int i = 0; i < kN; i++) _sp_acc[i] += std::norm(_sp_tmp[i]);
    _sp_frames++;
  }
  const int64_t t = now_ms();
  if (t - _psd_t0_ms >= 100 && _sp_frames > 0) {
    // dBFS: a full-scale carrier (amplitude 2048) in one bin reads 0 dB (Hann coherent gain: sum = N/2)
    const double ref = std::pow(2048.0 * kN / 2, 2) * _sp_frames;
    std::vector<float> db(kN);
    for (int k = 0; k < kN; k++)
      db[k] = static_cast<float>(10 * std::log10(_sp_acc[(k + kN / 2) % kN] / ref + 1e-15));  // fftshift
    std::fill(_sp_acc.begin(), _sp_acc.end(), 0.0);
    _sp_frames = 0;
    _psd_t0_ms = t;
    std::lock_guard<std::mutex> l(_lm);
    _spectrum.centre_hz = b.centre_hz;
    _spectrum.fs = b.fs;
    _spectrum.db = std::move(db);
    _spectrum.seq++;
  }
}

std::vector<Radio::Level> Radio::levels_since(double after_s) {
  std::lock_guard<std::mutex> l(_lm);
  std::vector<Level> out;
  auto it = std::upper_bound(_levels.begin(), _levels.end(), after_s,
                             [](double t, const Level &lv) { return t < lv.t_s; });
  out.assign(it, _levels.end());
  return out;
}

std::vector<Radio::Level> Radio::levels_since(double after_s, int ch) {
  std::lock_guard<std::mutex> l(_lm);
  std::vector<Level> out;
  if (ch < 0 || ch >= kMaxTimed) return out;
  const auto &q = _tlevels[ch];
  auto it = std::upper_bound(q.begin(), q.end(), after_s, [](double t, const Level &lv) { return t < lv.t_s; });
  out.assign(it, q.end());
  return out;
}

// Timing only: each channel's power on both antenna paths, about one point per millisecond (gapped: one per
// capture, ~1.6 ms apart). One channel: the whole band (no FFT); several: an FFT of part of each bank, the power
// within +-kHalf of each carrier. dBFS like measure(): the mean power per sample in that band.
void Radio::handle_timing(Bank &b) {
  if (_time_hz.empty()) return;
  const double req = _time_hz.size() == 1 ? _time_hz[0] : _time_centre;
  if (std::fabs(b.centre_hz + b.shift_hz - req) > 1e3) return;  // still the previous tuning
  if (_time_settle < 0) _time_settle = 20;  // the tuner and filters settle
  if (_time_settle > 0) {
    _time_settle--;
    return;
  }
  const size_t ns = b.data.size() / 8;
  const uint8_t *p = b.data.data();
  const size_t nch = _time_hz.size();
  auto sx = [](uint64_t w, int sh) { return static_cast<int>(static_cast<int64_t>(w << sh) >> 52); };
  if (nch == 1) {
    double pa = 0, pb = 0;
    for (size_t i = 0; i < ns; i++) {
      uint64_t w;
      std::memcpy(&w, p + 8 * i, 8);
      const int ai = wsdr::la_i(w), aq = wsdr::la_q(w), bi = sx(w, 28), bq = sx(w, 16);
      pa += ai * ai + aq * aq;
      pb += bi * bi + bq * bq;
    }
    if (_tl_n == 0) _tl_t = b.t_s;
    _tl_acc_a[0] += pa / std::max<size_t>(ns, 1);
    _tl_acc_b[0] += pb / std::max<size_t>(ns, 1);
  } else {
    // one FFT look per ~1 ms is plenty for timing: a continuous 40 MS/s stream (~5000 banks a second) is thinned
    // to that, so the load stays small (gapped banks are ~1.6 ms apart: all of them)
    if (b.t_s - _tl_last < 0.0009) return;
    _tl_last = b.t_s;
    constexpr int kN = 1024;
    if (_tl_win.empty()) {
      _tl_win.resize(kN);
      for (int i = 0; i < kN; i++) _tl_win[i] = static_cast<float>(0.5 - 0.5 * std::cos(2 * M_PI * i / kN));
    }
    _tl_fa.resize(kN);
    _tl_fb.resize(kN);
    double win2 = 0;
    for (float v : _tl_win) win2 += static_cast<double>(v) * v;
    const double fs = b.fs, bin_hz = fs / kN;
    // each carrier's band: +-9 MHz holds most of an analog FM video signal, so its power hardly depends on the
    // picture; narrower when channels sit closer (never past halfway to the neighbour)
    double kHalf = 9e6;
    for (size_t c1 = 0; c1 < nch; c1++)
      for (size_t c2 = c1 + 1; c2 < nch; c2++) kHalf = std::min(kHalf, 0.45 * std::fabs(_time_hz[c1] - _time_hz[c2]));
    const int segs = static_cast<int>(std::max<size_t>(1, ns / kN));  // the whole bank: a short capture is noisy
    double ea[kMaxTimed] = {}, eb[kMaxTimed] = {};
    int done = 0;
    for (int sgi = 0; sgi < segs && static_cast<size_t>(sgi + 1) * kN <= ns; sgi++, done++) {
      const size_t off = static_cast<size_t>(sgi) * kN;
      for (int i = 0; i < kN && off + i < ns; i++) {
        uint64_t w;
        std::memcpy(&w, p + 8 * (off + i), 8);
        _tl_fa[i] = cf(static_cast<float>(wsdr::la_i(w)), static_cast<float>(wsdr::la_q(w))) * _tl_win[i];
        _tl_fb[i] = cf(static_cast<float>(sx(w, 28)), static_cast<float>(sx(w, 16))) * _tl_win[i];
      }
      fft_inplace(_tl_fa.data(), kN);
      fft_inplace(_tl_fb.data(), kN);
      for (size_t c = 0; c < nch; c++) {
        const double off_hz = _time_hz[c] - b.centre_hz;
        const int k0 = static_cast<int>(std::floor((off_hz - kHalf) / bin_hz)), k1 = static_cast<int>(std::ceil((off_hz + kHalf) / bin_hz));
        for (int k = k0; k <= k1; k++) {
          if (k <= -kN / 2 || k >= kN / 2) continue;  // outside the capture
          const int bin = (k + kN) % kN;
          ea[c] += std::norm(_tl_fa[bin]);
          eb[c] += std::norm(_tl_fb[bin]);
        }
      }
    }
    if (done == 0) return;
    if (_tl_n == 0) _tl_t = b.t_s;
    // Parseval with the window: band energy / (N * sum w^2) = the band's mean power per sample
    for (size_t c = 0; c < nch; c++) {
      _tl_acc_a[c] += ea[c] / (kN * win2 * done);
      _tl_acc_b[c] += eb[c] / (kN * win2 * done);
    }
  }
  _tl_n++;
  // a point per ~1 ms of arrivals (gapped banks are further apart: one each)
  // one point per ~5 ms (several captures averaged: an analog picture's power wanders line by line); one
  // channel (the whole band, every sample): per ~1 ms like watch
  if (b.t_s - _tl_t < (nch == 1 ? 0.001 : 0.005)) return;
  constexpr double fs2 = 2048.0 * 2048.0;  // 12-bit full scale
  auto db = [](double pw) { return static_cast<float>(10 * std::log10(pw / fs2 + 1e-12)); };
  {
    std::lock_guard<std::mutex> l(_lm);
    for (size_t c = 0; c < nch; c++) {
      _tlevels[c].push_back({_tl_t, db(_tl_acc_a[c] / _tl_n), db(_tl_acc_b[c] / _tl_n)});
      while (_tlevels[c].size() > 30000) _tlevels[c].pop_front();
    }
  }
  for (size_t c = 0; c < nch; c++) _tl_acc_a[c] = _tl_acc_b[c] = 0;
  _tl_n = 0;
}

Radio::Spectrum Radio::spectrum() {
  std::lock_guard<std::mutex> l(_lm);
  return _spectrum;
}

// Auto gain (gain_control.h): what this bank's paths read (as the chip gave them, before the combiner), and a step
// written to the chip while the stream runs (wifi-sdr-0003 live gain: the gain alone, no restart) when the pick moves.
// The banks of the next kSettleBanks are not read (wifi-sdr here stamps no bank with its gain): the stream applies a
// write about 6 banks on. The levels for lap timing follow the step at the same bank, so the gate keeps one scale.
void Radio::auto_gain(const Bank &b, bool both) {
  GainControl::Looked a, lb;
  GainControl::look(_iq.data(), _iq.size(), a);
  const bool with_b = both && _iqb.size() == _iq.size();
  if (with_b) GainControl::look(_iqb.data(), _iqb.size(), lb);
  _gc.stream_is(b.fs, b.shift_hz);
  double at = -1;
  if (_ag_settle > 0) _ag_settle--;
  else at = _ag_db;
  if (!_gc.watch(a, with_b ? &lb : nullptr, at, now_ms())) return;
  const double g = _gc.picked_db();
  if (g == _ag_db) return;
  KP_LOGI("radio: auto gain %.0f -> %.0f dB (the stream %.0f counts rms: %s)", _ag_db, g, _gc.size(),
          _gc.held() ? "held at the top, off-centre at 40 MS/s" : g < _ag_db ? "at the receiver's ceiling" : "room for more");
  _ag_db = g;
  _ag_settle = GainControl::kSettleBanks;
  _lv_comp_next = static_cast<float>(GainControl::kTop - g);
  _lv_comp_delay = GainControl::kSettleBanks;
  _ag_status = g;
  wsdr::RxSettings s = _rx->settings();
  s.agc = false;
  s.gain_db = g;  // the gain alone: the running stream follows it (wifi-sdr-0003 live gain), no restart
  _rx->set(s);
}

double Radio::gain_db() {
  std::lock_guard<std::mutex> l(_m);
  return _gain_db;
}


void Radio::decode_loop() {
  boost_thread("decode");
  set_thread_tag(_tag.c_str());  // the decoder's own threads (decode 2, pictures) carry it
  arx::perf::name_thread(_tag + " decode");
  std::shared_ptr<FrontEnd> cur;
  double busy = 0;
  int64_t t0 = now_ms();
  while (!_stop) {
    DBlock blk;
    {
      std::unique_lock<std::mutex> l(_dqm);
      _dqcv.wait_for(l, std::chrono::milliseconds(batching() ? 20 : 200), [&] { return !_dq.empty() || _stop; });
      if (_dq.empty()) continue;
      blk = std::move(_dq.front());
      _dq.pop_front();
    }
    lowlat_thread();
    const auto ta = std::chrono::steady_clock::now();
    if (blk.fe != cur) {
      cur = blk.fe;
      _frames_at_last = 0;
      _fps_t0_ms = now_ms();
      // a new decoder (a new watch, a warm spare handed to a feed): nothing acquired until it says so (the last
      // decoder's numbers would keep the computer awake for a channel nobody is on)
      std::lock_guard<std::mutex> l(_m);
      _vstats = DecoderStats{};
      _fps = 0;
      _video_ok = false;
    }
    // whole pictures built on a thread of their own: low latency, and two-core decoding (a third core for them)
    cur->set_async_frames(_lowlat.load(std::memory_order_relaxed) || more_cores());
    _dec_t = blk.t_s;
    if (blk.gap) cur->gap(blk.lost);  // samples lost before this block: bridged, or the half-drawn field dropped
    cur->decode(blk.d.data(), blk.d.size(), blk.bad.size() == blk.d.size() ? blk.bad.data() : nullptr);
    busy += std::chrono::duration<double>(std::chrono::steady_clock::now() - ta).count();
    {
      std::lock_guard<std::mutex> l(_dqm);
      if (_dpool.size() < 256) _dpool.push_back(std::move(blk.d));
    }
    const int64_t t = now_ms();
    if (t - _ok_t_ms >= 50) {  // the picture locked or not, for the diversity fall-back and the deaf watch
      _ok_t_ms = t;
      const auto s = cur->stats();
      _video_ok.store(!s.acquiring && s.lock_recent > 0.5f, std::memory_order_relaxed);
    }
    if (t - _fps_t0_ms >= 1000) {
      const auto s = cur->stats();
      std::lock_guard<std::mutex> l(_m);
      _vstats = s;
      _fps = static_cast<float>((s.frames - _frames_at_last) * 1000.0 / (t - _fps_t0_ms));
      _frames_at_last = s.frames;
      _fps_t0_ms = t;
    }
    if (t - t0 >= 1000) {
      std::lock_guard<std::mutex> l(_m);
      _dload = busy / ((t - t0) / 1000.0);
      _dload_now.store(static_cast<float>(_dload), std::memory_order_relaxed);
      busy = 0;
      t0 = t;
    }
  }
}

// Decoding behind: the blocks waiting for the decoding thread (queued: each a bank, ~0.4 ms at 20 MS/s), its busy
// share over the last second (_dload_now) and blocks dropped from its queue. Behind is over ~10 ms of blocks waiting
// for 0.3 s on end (a burst while the decoder acquires, or at a stream's start, is over far sooner), 90 % busy, or
// blocks dropped (128 waiting). Never with low latency, nor with Settings -> Keep up on a busy PC off. Then a step
// to fewer fields drawn (every field -> 30/25 a second -> one in four), at most one step a second; and back a step
// once it has been under 45 % busy, with no backlog, for the hold (at the step below that is under ~70-90 %): 2 s,
// so a short spike (another program starting, a window dragged) costs a few seconds, not 10. A PC that can't keep
// the step above up falls behind again soon after: each time that is within 15 s of stepping up, the hold doubles
// (4, 8, 16, at most 30 s) so it doesn't swing up and down; after 60 s kept up it is 2 s again.
// Skip late pictures instead (kAutoFpsSkip): no steps. While over ~10 ms of blocks are waiting (bank_s of signal
// each; more in the battery saver's batches, which wait ~5 ms on purpose), or blocks were dropped, the fields that
// begin are left out (they cost only their tracking, so the queue drains), and drawn again once it is down to ~3 ms:
// a short spike costs the pictures it overlapped, no more, and a PC a little short of 60 shows 45, 52 ...
// Diversity fall-back: with both antennas in use, a picture lost for kFbLostMs has other ways tried, kFbTryMs each
// the first time round (kFbTrySlowMs after that, so that a weak signal, slower to acquire, isn't switched away from
// before it can), in turn until one locks: the setting's own way started afresh with the paths' offset held at 0 (no weights,
// estimates or offset from before), then antenna A alone, then B alone, and round again. One that locks is kept
// for _fb_hold_ms, then the setting's own way is used again; if that loses the picture again within kFbRelapseMs,
// the next hold is twice as long (up to kFbHoldMaxMs), back to kFbHoldMs once it has held for a minute. So nothing
// in the combining can keep the picture away for more than a few seconds while one antenna alone would show it.
// While lost, each antenna's level is logged (is there a signal at all?). Returns the way in use (_fb_stage).
// Play RX 0.9.4: the picture lost in flight with both antennas combined, for ~45 s, the radio streaming throughout.
namespace {
constexpr int64_t kFbLostMs = 1500, kFbTryMs = 2000, kFbTrySlowMs = 6000, kFbHoldMs = 30000, kFbHoldMaxMs = 300000, kFbRelapseMs = 20000;
}

int Radio::diversity_fallback(int div, double fs, int64_t t, double pa, double pb, size_t ns) {
  if (_flat_since) return _fb_stage;  // a flat input: every way is deaf alike (the deaf watch reprograms the radio)
  static const char *kWay[] = {"", "both antennas afresh (offset held at 0)", "antenna A alone", "antenna B alone"};
  const char *own = div == kDivBest ? "the cleaner of A and B" : "A + B combined";
  if (_fb_hold_ms == 0) _fb_hold_ms = kFbHoldMs;
  const auto enter = [&](int s) {
    _fb_stage = s;
    _fb_stage_t = t;
    if (s == 1) {
      _comb.reset(fs, div == kDivBest);
      _comb.pin_lag(0);
    }
    _comb.cut();
    if (t - _fb_bad_since < 20000) KP_LOGW("radio: picture lost %.1f s: trying %s (diversity fall-back)", (t - _fb_bad_since) / 1e3, kWay[s]);
  };
  if (_video_ok.load(std::memory_order_relaxed)) {
    _fb_bad_since = 0;
    if (!_fb_good_since) {
      _fb_good_since = t;
      if (_fb_stage)
        KP_LOGW("radio: picture back with %s (diversity fall-back); %s again in %lld s if it holds", kWay[_fb_stage], own,
                static_cast<long long>(_fb_hold_ms / 1000));
    }
    if (_fb_stage == 0) {
      if (_fb_back_t && t - _fb_back_t > 60000) _fb_hold_ms = kFbHoldMs, _fb_back_t = 0;  // the setting's way holds
      return 0;
    }
    if (t - _fb_good_since >= _fb_hold_ms) {
      _fb_stage = 0;
      _fb_back_t = t;
      _comb.reset(fs, div == kDivBest);
      _comb.cut();
      KP_LOGI("radio: diversity fall-back over: %s again", own);
    }
    return _fb_stage;
  }
  _fb_good_since = 0;
  if (!_fb_bad_since) _fb_bad_since = _fb_log_t = _fb_stage_t = t;  // (a way that had the picture gets its full try)
  if (_fb_stage == 0) {
    if (t - _fb_bad_since < kFbLostMs) return 0;
    if (_fb_back_t && t - _fb_back_t < kFbRelapseMs) {  // the setting's own way lost it again soon: keep off it longer
      _fb_hold_ms = std::min(2 * _fb_hold_ms, kFbHoldMaxMs);
      KP_LOGW("radio: %s lost the picture again within %lld s: the next fall-back holds %lld s", own,
              static_cast<long long>(kFbRelapseMs / 1000), static_cast<long long>(_fb_hold_ms / 1000));
    }
    _fb_back_t = 0;
    _fb_round = 0;
    enter(1);
  } else if (t - _fb_stage_t >= (_fb_round ? kFbTrySlowMs : kFbTryMs)) {
    if (_fb_stage == 3) _fb_round++;
    enter(_fb_stage % 3 + 1);
  }
  // is there a signal? each antenna's level, every 5 s for the first minute, then every minute
  if (t - _fb_log_t >= (t - _fb_bad_since < 60000 ? 5000 : 60000) && ns > 0) {
    _fb_log_t = t;
    const auto dbfs = [&](double p) { return 10 * std::log10(std::max(p / ns, 1e-3) / (2048.0 * 2048.0)); };
    KP_LOGW("radio: no picture for %.0f s; antenna levels A %.1f dBFS, B %.1f dBFS", (t - _fb_bad_since) / 1e3, dbfs(pa), dbfs(pb));
  }
  return _fb_stage;
}

// Deaf receiver. Twice in flight (Play RX 0.9.4, one 0bda:b812 at 40 MS/s, the quad in sight and transmitting) the
// picture went black at once, no noise, for ~35-45 s while the adapter kept streaming: both antennas fell together
// to a flat input (a transmitter switched off gives static instead: noise, the picture held ~5 s), through stream
// restarts, until it came back by itself. wifi-sdr has measured the 8822B's RX deaf the same way (session.cpp: RMS
// 2.9 against 158) until its RF synth re-latches on a change of channel; a stream restart leaves the channel alone.
//  - Fast: every bank, each antenna's moving level (AC: signal and noise, its standing DC taken out). All antennas in
//    use under kFlatDb for kFlatMs with no picture locked: the radio reprogrammed (Receiver::reprogram: the channel
//    tuned afresh, the synth made to re-latch, the stream restarted; the decoder kept, so it picks the picture up
//    again where it is). ~60-100 ms to see it, ~70 ms to reprogram. Again after kRetryMs, 2x, 4x ... while still flat.
//  - Still flat after kFlatTriesBeforeReopen reprograms: the adapter reopened (status_json says rx_state "error";
//    the app opens it again). Reopens while the picture stays away wait 10 s, 20 s, 40 s, then a minute (across
//    radios: g_deaf_reopens).
//  - Backstop, whatever the cause: no picture for kDeafMs, reprogrammed.
// No picture with an input that is not flat (noise: a transmitter off or out of range) is only reprogrammed, after
// kDeafMs and then 10 s, 20 s ... a minute: the adapter is reopened for a flat input alone, so a real fade doesn't
// cost a reopen as the picture comes back. Each step is logged with the antennas' moving and standing levels.
namespace {
// A path is flat when what moves is kFlatUnderDcDb under what stands still: the input's phase then hardly moves,
// and the picture is black with no noise, as seen in flight. A receiver that hears nothing still has its own noise
// moving (static on screen), so that is never flat. Or when hardly anything is there at all (kFlatDb: a dead input,
// a couple of the ADC's steps). (A fixed level for the moving part alone was tried first: an empty channel's noise
// in the simulator, -54 dBFS, fell under -50 and set it off; an adapter's own noise at a low gain could too.)
constexpr float kFlatDb = -66.f, kFlatUnderDcDb = 15.f;
constexpr int64_t kFlatMs = 40, kRetryMs = 300, kDeafMs = 2500;
constexpr int kFlatTriesBeforeReopen = 2;  // reprograms that leave it flat: then the adapter reopened at once
std::atomic<int> g_deaf_reopens{0};       // reopens in a row with no picture between (any radio)
std::atomic<int64_t> g_deaf_reopen_ms{0};  // the last one
}

void Radio::reprogram(const char *why, int64_t t) {
  char lv[160];
  std::snprintf(lv, sizeof lv, "moving A %.1f B %.1f, standing A %.1f B %.1f dBFS", _ac_a_db.load(), _ac_b_db.load(),
                _dc_a_db.load(), _dc_b_db.load());
  KP_LOGW("radio: %s (%s): reprogramming the radio", why, lv);
  _reprograms++;
  _last_reprogram_ms = t;
  _fe_renew = true;
  if (_rx) _rx->reprogram();
}

void Radio::deaf_watch(int64_t t, bool both) {
  const bool ok = _video_ok.load(std::memory_order_relaxed);
  if (ok) {
    if (_deaf_step || _flat_tries) KP_LOGW("radio: picture back%s", _deaf_step == 2 ? " after reopening the adapter" : "");
    _deaf_tries = 0;
    _deaf_since = 0;
    _deaf_step = 0;
    _flat_since = 0;
    _flat_tries = 0;
    g_deaf_reopens = 0;
    return;
  }
  if (_reopen_req.load()) return;
  if (!_deaf_on.load(std::memory_order_relaxed)) {
    _deaf_since = _flat_since = 0;
    _deaf_step = _flat_tries = 0;
    return;
  }
  // fast: a flat input (every antenna in use)
  const auto flat_path = [](float ac, float dc) { return ac < kFlatDb || ac < dc - kFlatUnderDcDb; };
  const bool flat = flat_path(_ac_a_db.load(std::memory_order_relaxed), _dc_a_db.load(std::memory_order_relaxed)) &&
                    (!both || flat_path(_ac_b_db.load(std::memory_order_relaxed), _dc_b_db.load(std::memory_order_relaxed)));
  if (!flat) {
    _flat_since = 0;
  } else {
    if (!_flat_since) _flat_since = t;
    const int64_t wait = _flat_tries == 0 ? kFlatMs : kRetryMs << std::min(_flat_tries - 1, 4);
    // reprogrammed and still flat: the adapter reopened now rather than at the backstop's time
    if (_flat_tries >= kFlatTriesBeforeReopen && t - _last_reprogram_ms >= kRetryMs && _deaf_step < 2) {
      _deaf_next = t;
      _deaf_step = 1;
    } else if (t - _flat_since >= kFlatMs && t - std::max(_flat_since, _last_reprogram_ms) >= wait) {
      char why[96];
      std::snprintf(why, sizeof why, "input flat for %lld ms, no picture (attempt %d)", static_cast<long long>(t - _flat_since), _flat_tries + 1);
      _flat_tries++;
      reprogram(why, t);
    }
  }
  // backstop: no picture at all
  if (!_deaf_since) {
    _deaf_since = t;
    _deaf_next = t + kDeafMs;
    return;
  }
  if (t < _deaf_next) return;
  if (_deaf_step == 0 || (_deaf_step == 1 && !flat)) {
    // no picture but the input is not flat (noise: a transmitter off or out of range, or a weak one): the radio
    // reprogrammed, cheap, again after 10 s, 20 s ... a minute; the adapter is reopened only for a flat input
    char why[96];
    std::snprintf(why, sizeof why, "no picture for %.1f s", (t - _deaf_since) / 1e3);
    reprogram(why, t);
    _deaf_next = t + (_deaf_step == 0 ? kDeafMs : std::min<int64_t>(10000LL << std::min(_deaf_tries++, 3), 60000));
    _deaf_step = 1;
    return;
  }
  const int n = g_deaf_reopens.load();
  const int64_t wait = n == 0 ? 0 : std::min<int64_t>(10000LL << std::min(n - 1, 3), 60000);
  if (t - g_deaf_reopen_ms.load() < wait) {
    _deaf_next = g_deaf_reopen_ms.load() + wait;
    return;
  }
  g_deaf_reopens = n + 1;
  g_deaf_reopen_ms = t;
  _deaf_step = 2;
  char why[256];
  std::snprintf(why, sizeof why, "no picture for %.1f s after reprogramming (moving A %.1f B %.1f dBFS): reopening the adapter",
                (t - _deaf_since) / 1e3, _ac_a_db.load(), _ac_b_db.load());
  KP_LOGW("radio: %s", why);
  {
    std::lock_guard<std::mutex> l(_m);
    _reopen_why = why;
  }
  _reopen_req = true;
}

void Radio::auto_rate_tick(size_t queued, double bank_s, bool dropped) {
  const int64_t t = now_ms();
  const float load = _dload_now.load(std::memory_order_relaxed);
  const int mode = g_auto_fps.load(std::memory_order_relaxed);
  // switched off, or low latency (which wants every field, and drops what is old instead): every field
  if (mode == kAutoFpsOff || _lowlat.load(std::memory_order_relaxed)) {
    if (_auto_rate != 0 || _skipping) KP_LOGI("radio: every field drawn again (%s)", _lowlat.load() ? "low latency" : "Keep up on a busy PC is off");
    _auto_rate = 0;
    _skipping = false;
    _auto_rate_now.store(0, std::memory_order_relaxed);
    _auto_q_since_ms = 0;
    return;
  }
  if (mode == kAutoFpsSkip) {
    if (_auto_rate != 0) {  // (from the steps: every field, and skipping decides from here)
      _auto_rate = 0;
      _auto_changed_ms = t;
    }
    _auto_q_since_ms = 0;
    const double behind_ms = queued * bank_s * 1000 - (batching() ? 5.0 : 0.0);
    if (behind_ms > 10 || dropped) _skipping = true;
    else if (behind_ms <= 3) _skipping = false;
    if (_skipping) _skip_seen_ms = t;
    const int busy = t - _skip_seen_ms < 5000 ? 3 : 0;  // ("PC busy" shown until it has kept up for 5 s)
    if (busy != _auto_rate_now.load(std::memory_order_relaxed)) {
      KP_LOGW("radio: %s (%.0f%% busy, %zu blocks waiting)",
              busy ? "decoding behind: skipping the pictures the PC can't decode in time" : "decoding keeping up: every picture again",
              load * 100, queued);
      _auto_rate_now.store(busy, std::memory_order_relaxed);
    }
    return;
  }
  if (_skipping) _skipping = false;  // (from Skip late pictures: the steps judge afresh)
  if (queued > 24) {
    if (_auto_q_since_ms == 0) _auto_q_since_ms = t;
  } else {
    _auto_q_since_ms = 0;
  }
  const bool behind = load > 0.9f || (_auto_q_since_ms != 0 && t - _auto_q_since_ms >= 300) || dropped;
  if (behind || load > 0.45f || _auto_q_since_ms != 0) _auto_busy_ms = t;
  if (_auto_hold_ms > kAutoHoldMs && _auto_rate == 0 && t - _auto_up_ms >= 60000) _auto_hold_ms = kAutoHoldMs;
  int r = _auto_rate;
  if (behind && r < 2 && t - _auto_changed_ms >= 1000) {
    r++;
    // behind again soon after a step up: that step wasn't kept up, so wait longer before the next one
    if (t - _auto_up_ms < 15000) _auto_hold_ms = std::min(_auto_hold_ms * 2, 30000);
  } else if (r > 0 && t - _auto_busy_ms >= _auto_hold_ms && t - _auto_changed_ms >= _auto_hold_ms) {
    r--;
    _auto_up_ms = t;
  }
  if (r == _auto_rate) return;
  KP_LOGW("radio: decoding %s (%.0f%% busy, %zu blocks waiting): %s", r > _auto_rate ? "falling behind" : "keeping up again",
          load * 100, queued, r == 0 ? "every field drawn again" : r == 1 ? "drawing 30 (PAL 25) pictures a second for now" : "drawing one field in four for now");
  _auto_rate = r;
  _auto_changed_ms = t;
  _auto_rate_now.store(r, std::memory_order_relaxed);
}

void Radio::handle_scan(Bank &b) {
  if (_step >= _plan.size()) return;
  const double req = _plan[_step];
  if (std::fabs(b.centre_hz + b.shift_hz - req) > 1e3 || b.fs != kFs) return;
  if (_settle < 0) {
    _settle = kSettleBanks;
    _cap.clear();
    _cap_need = static_cast<size_t>(kPsdSpan * kFs);  // first just enough for the spectrum
    _humps.clear();
  }
  if (_settle > 0) {
    _settle--;
    _cap_last_seq = b.seq;
    return;
  }
  if (!_cap.empty() && b.seq != _cap_last_seq + 1) _cap.clear();  // a gap: start the capture over
  _cap_last_seq = b.seq;
  _cap_centre = b.centre_hz;
  const size_t ns = b.data.size() / 8;
  const uint8_t *p = b.data.data();
  for (size_t i = 0; i < ns && _cap.size() < _cap_need; i++) {
    uint64_t w;
    std::memcpy(&w, p + 8 * i, 8);
    _cap.emplace_back(static_cast<int16_t>(wsdr::la_i(w)), static_cast<int16_t>(wsdr::la_q(w)));
  }
  if (_cap.size() < _cap_need) return;
  if (_cap_need < static_cast<size_t>(kCapture * kFs)) {
    // spectrum first: a step with no candidate is done now; otherwise keep capturing for the sync check
    std::vector<cf> x(_cap.size());
    for (size_t i = 0; i < _cap.size(); i++) x[i] = cf(_cap[i].real(), _cap[i].imag());
    Psd psd(1024);
    psd.add(x.data(), x.size());
    _humps = find_humps(psd.db(), kFs, kEdge);
    if (!_humps.empty()) {
      _cap_need = static_cast<size_t>(kCapture * kFs);
      return;
    }
  }
  scan_step_done();
}

void Radio::scan_step_done() {
  const double centre = _cap_centre;  // the samples are centred on the hardware centre, not the request
  // start the next retune now; the chip settles while this step is analysed
  _step++;
  if (_step < _plan.size()) {
    tune(_plan[_step], 1);
    _settle = -1;
  }
  std::vector<cf> x(_humps.empty() ? 0 : _cap.size());
  for (size_t i = 0; i < x.size(); i++) x[i] = cf(_cap[i].real(), _cap[i].imag());
  const auto humps = _humps;
  std::vector<Pilot> found;
  for (const auto &h : humps) {
    const auto vc = check_video(x.data(), x.size(), kFs, h.offset_hz);
    const double mhz = (centre + h.offset_hz) / 1e6;
    KP_LOGI("scan: %.1f MHz hump %+.2f MHz (%.1f MHz wide, %.1f dB) -> %s %s lock %.2f", centre / 1e6,
            h.offset_hz / 1e6, h.width_hz / 1e6, h.snr_db, vc.video ? "VIDEO" : "no video", vc.std_name, vc.lock);
    if (!vc.video) continue;
    Pilot pl;
    pl.mhz = mhz;
    const auto *ch = nearest_channel(mhz);
    pl.name = ch ? ch->name : "";
    pl.std_name = vc.std_name;
    pl.snr_db = h.snr_db;
    pl.lock = vc.lock;
    pl.seen_ms = now_ms();
    found.push_back(pl);
  }
  bool done = _step >= _plan.size();
  double next_watch = 0;
  {
    std::lock_guard<std::mutex> l(_m);
    for (const auto &f : found) {
      auto it = std::find_if(_pilots.begin(), _pilots.end(), [&](const Pilot &p) { return std::fabs(p.mhz - f.mhz) < 4; });
      if (it == _pilots.end()) _pilots.push_back(f);
      else if (f.snr_db >= it->snr_db - 3) *it = f;  // prefer the newer sighting unless much weaker
      else it->seen_ms = f.seen_ms;
    }
    std::sort(_pilots.begin(), _pilots.end(), [](const Pilot &a, const Pilot &b) { return a.snr_db > b.snr_db; });
    if (done) {
      // after a scan: the pilot watched before, if still there, else the strongest seen in this scan
      const int64_t scan_start = now_ms() - 60000;
      for (const auto &p : _pilots)
        if (_resume_hz > 0 && std::fabs(p.mhz * 1e6 - _resume_hz) < 4e6) next_watch = p.mhz * 1e6;
      if (next_watch == 0)
        for (const auto &p : _pilots)
          if (p.seen_ms >= scan_start) {
            next_watch = p.mhz * 1e6;
            break;
          }
      if (next_watch == 0 && _resume_hz > 0) next_watch = _resume_hz;
      KP_LOGI("scan: done, %zu pilot(s)%s", _pilots.size(), next_watch > 0 ? ", watching" : "");
      if (next_watch > 0) {
        _watch_hz = next_watch;
        _watch_kind = Kind::Analog;  // (the scan finds analog pilots)
        _mode = Mode::Watch;
      } else {
        _mode = Mode::Idle;
      }
      _mode_epoch++;
    }
  }
  _cap.clear();
}

static std::string jstr(const std::string &s) {
  std::string o = "\"";
  for (char c : s) {
    if (c == '"' || c == '\\') o += '\\';
    if (static_cast<unsigned char>(c) < 0x20) continue;
    o += c;
  }
  return o + "\"";
}

std::string Radio::status_json() {
  std::ostringstream o;
  wsdr::RxStatus rs;
  if (_rx) rs = _rx->status();
  std::lock_guard<std::mutex> l(_m);
  static const char *modes[] = {"idle", "scan", "watch", "test", "timing"};
  o << "{\"open\":" << (_open ? "true" : "false") << ",\"usb3\":" << (_superspeed ? "true" : "false")
    << ",\"chip\":" << jstr(_chip) << ",\"rx_state\":" << jstr(_reopen_req.load() ? "error" : wsdr::rx_state_name(rs.state))
    << ",\"rx_error\":" << jstr(_reopen_req.load() ? _reopen_why : rs.error) << ",\"last_fault\":" << jstr(rs.last_fault)
    << ",\"mode\":\"" << modes[static_cast<int>(_mode)] << "\",\"freq_hz\":" << _req_hz
    << ",\"watch_hz\":" << _watch_hz << ",\"fs\":" << rs.fs << ",\"banks\":" << _banks.load() << ",\"bytes\":" << _bytes.load()
    << ",\"dropped\":" << _dropped.load() << ",\"decode_dropped\":" << _ddropped.load() << ",\"auto_gain\":" << _ag_status.load()
    << ",\"restarts\":" << rs.restarts << ",\"rx_banks\":" << rs.banks << ",\"unwedged\":" << rs.unwedged << ",\"stale\":" << rs.stale
    << ",\"mid_drops\":" << rs.mid_drops << ",\"start_drops\":" << rs.start_late_skips
    << ",\"start_retries\":" << rs.start_retries << ",\"gapped\":" << (rs.gapped ? "true" : "false") << ",\"dsp_load\":" << _load << ",\"decode_load\":" << _dload;
  if (_mode == Mode::Scan) o << ",\"scan_step\":" << _step << ",\"scan_steps\":" << _plan.size();
  o << ",\"kind\":\"" << kind_name(_watch_kind) << "\"";
  {
    // a signal acquired: a transmitter's picture is being decoded (analog: the line and field timing found, also
    // through a weak spell the hold rides out; HDZero: its sync, with frames). The app keeps the computer awake on it.
    const bool acquired = _mode == Mode::Watch &&
                          (_watch_kind == Kind::Hdz ? _hstat.locked && _hfps > 0 : !_vstats.acquiring);
    o << ",\"acquired\":" << (acquired ? "true" : "false");
  }
  if (_mode == Mode::Watch && _watch_kind == Kind::Hdz) status_hdz(o);
  else o << ",\"video\":{\"locked\":" << (!_vstats.acquiring && _vstats.lock_recent > 0.5f ? "true" : "false")
    << ",\"lock\":" << _vstats.lock_recent << ",\"std\":" << jstr(_vstats.std_name) << ",\"fps\":" << _fps
    << ",\"acquisitions\":" << _vstats.acquisitions << ",\"losses\":" << _vstats.losses
    << ",\"rephases\":" << _vstats.rephases << ",\"gaps_bridged\":" << _vstats.gaps_filled << ",\"gaps\":" << _vstats.vgaps
    << ",\"upside_down\":" << _vstats.upside_down << ",\"auto_rate\":" << _auto_rate_now.load()
    << ",\"clicks_repaired\":" << _vstats.clicks_repaired
    << ",\"lines_kept\":" << _vstats.lines_kept << ",\"colour\":" << (_vstats.colour ? "true" : "false") << ",\"wide\":" << _vstats.wide << "}";
  {
    const auto &d = _comb_status.s;
    o << ",\"antennas\":{\"diversity\":" << _comb_status.mode << ",\"fallback\":" << _comb_status.fallback << ",\"lag\":" << d.lag << ",\"lag_measured\":"
      << (d.lag_measured ? "true" : "false") << ",\"active\":" << d.active << ",\"switches\":" << d.switches << ",\"snr_a\":" << d.snr_a_db
      << ",\"snr_b\":" << d.snr_b_db << ",\"snr_c\":" << d.snr_c_db << ",\"b_share\":" << d.b_share
      << ",\"a_fade\":" << d.a_fade << ",\"rescued\":" << d.rescued << ",\"coherence\":" << d.coherence << "}";
  }
  o << ",\"pilots\":[";
  const int64_t t = now_ms();
  for (size_t i = 0; i < _pilots.size(); i++) {
    const auto &p = _pilots[i];
    o << (i ? "," : "") << "{\"mhz\":" << p.mhz << ",\"name\":" << jstr(p.name) << ",\"std\":" << jstr(p.std_name)
      << ",\"snr\":" << p.snr_db << ",\"age_s\":" << (t - p.seen_ms) / 1000 << "}";
  }
  o << "]}";
  return o.str();
}

}  // namespace kp
