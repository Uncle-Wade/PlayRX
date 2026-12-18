// Play RX: fpvDROID's HdzWatch, changed (hdz_watch.h says how).
#include "hdz_watch.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>

#include "blocks.h"
#include "log.h"
#include "osd_draw.h"
#include "perf.h"
#include "stream88xx.h"
#include "tables.h"

#include <sys/resource.h>  // (Windows: Play RX's compat header)
#include <unistd.h>
#ifdef __APPLE__
#include <pthread.h>
#include <pthread/qos.h>
#endif

namespace kp {

namespace {
using Clock = std::chrono::steady_clock;

constexpr double kFs = 40e6;   // HDZero is only ever watched at 40 MS/s
constexpr int kAvgCycles = 8;  // scattered-pilot cycles the front end's channel estimate averages
constexpr int kPopMs = 200;    // how long a thread waits for work before it looks about (at _stop, at its load)

double since_s(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }
int64_t ms_now() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
}

// A thread of the watch: named for the CPU readout ("slot 2 hdz front end") and raised as Play RX's radio threads are.
void start_thread(const std::string &tag, const char *what) {
  arx::perf::name_thread(tag + " " + what);
#ifdef __APPLE__
  pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#else
  const int rc = setpriority(PRIO_PROCESS, static_cast<int>(gettid()), -10);
  if (rc != 0) KP_LOGD("radio: %s thread nice -10 refused", what);
#endif
}

// One bank of 64-bit words -> int16 I, Q of path A (and of path B, from (*b)[lead] on: its 12-bit values 24 bits
// up, kDmaBothPaths8822b), the 12-bit value x 16 as .cs16 recordings have it.
void unpack16(const std::vector<uint8_t> &data, std::vector<int16_t> &a, std::vector<int16_t> *b, size_t lead) {
  const size_t ns = data.size() / 8;
  a.resize(2 * ns);
  if (b) b->resize(lead + 2 * ns);
  const uint8_t *p = data.data();
  int16_t *pa = a.data();
  if (!b) {
    for (size_t i = 0; i < ns; i++) {
      uint64_t w;
      std::memcpy(&w, p + 8 * i, 8);
      pa[2 * i] = static_cast<int16_t>(wsdr::la_i(w) * 16);
      pa[2 * i + 1] = static_cast<int16_t>(wsdr::la_q(w) * 16);
    }
    return;
  }
  int16_t *pb = b->data() + lead;
  for (size_t i = 0; i < ns; i++) {
    uint64_t w;
    std::memcpy(&w, p + 8 * i, 8);
    pa[2 * i] = static_cast<int16_t>(wsdr::la_i(w) * 16);
    pa[2 * i + 1] = static_cast<int16_t>(wsdr::la_q(w) * 16);
    pb[2 * i] = static_cast<int16_t>(wsdr::la_i(w >> 24) * 16);
    pb[2 * i + 1] = static_cast<int16_t>(wsdr::la_q(w >> 24) * 16);
  }
}

// The share of its time one thread spends working, renewed about once a second for the status.
class Load {
public:
  explicit Load(std::atomic<double> &shown) : _shown(shown) {}
  void add(double busy_s) { _busy += busy_s; }
  // Once a second: the load renewed, and the seconds it was taken over. 0 otherwise.
  double second() {
    const double dt = since_s(_t0);
    if (dt < 1) return 0;
    _shown = _busy / dt;
    _busy = 0;
    _t0 = Clock::now();
    return dt;
  }

private:
  std::atomic<double> &_shown;
  double _busy = 0;
  Clock::time_point _t0 = Clock::now();
};

// A frame's picture rows decoded by two threads: the caller and a helper each take the next row not yet taken, so the
// split follows whichever core is faster at the moment and a helper that wakes late costs nothing. A strip of a few
// rows is done by the caller alone (waking the helper is not worth it).
class RowPair {
public:
  explicit RowPair(const std::string &tag) : _helper([this, tag] { help(tag); }) {}
  ~RowPair() {
    {
      std::lock_guard<std::mutex> l(_m);
      _quit = true;
    }
    _cv.notify_all();
    _helper.join();
  }
  // `count` picture rows of a frame, from their own cells (cells[0]: the first row's first) into the picture from the
  // first row's first line. hide: null, or the blocks' ages from the first row's. Back when every row is done.
  void decode(const std::vector<uint8_t> &cells, const hdz::Mode &mode, uint8_t *rgbx, int count, const hdz::Hide *hide) {
    _next = 0;
    _end = count;
    _rgbx = rgbx;
    _mode = &mode;
    _hide = hide;
    if (count <= kHdzStripRows) return rows(cells);
    {
      std::lock_guard<std::mutex> l(_m);
      _job = &cells;
    }
    _cv.notify_all();
    rows(cells);
    std::unique_lock<std::mutex> l(_m);
    _job = nullptr;  // if the helper never woke, this thread did every row
    _cv.wait(l, [&] { return !_helping; });
  }

private:
  void rows(const std::vector<uint8_t> &cells) {
    for (int r; (r = _next.fetch_add(1)) < _end;)
      hdz::decode_rows(*_mode, cells.data(), cells.size(), _rgbx, r, r + 1, nullptr, _hide);
  }
  void help(const std::string &tag) {
    start_thread(tag, "hdz decode helper");
    std::unique_lock<std::mutex> l(_m);
    for (;;) {
      _cv.wait(l, [&] { return _job || _quit; });
      if (!_job) return;
      const std::vector<uint8_t> *cells = _job;
      _job = nullptr, _helping = true;
      l.unlock();
      rows(*cells);
      l.lock();
      _helping = false;
      _cv.notify_all();
    }
  }

  std::mutex _m;
  std::condition_variable _cv;
  const std::vector<uint8_t> *_job = nullptr;  // under _m: a frame the helper has not joined yet
  bool _helping = false, _quit = false;        // under _m
  uint8_t *_rgbx = nullptr;                    // where the frame under way goes, its mode and Hide (set before _job)
  const hdz::Mode *_mode = &hdz::k720p60;
  const hdz::Hide *_hide = nullptr;
  std::atomic<int> _next{0};
  int _end = 0;         // the rows under way: _next up to _end (set before _job)
  std::thread _helper;  // last: it starts with the rest in place
};
}  // namespace

HdzWatch::HdzWatch(const Setup &setup, FrameSink frames, LineSink lines, const std::atomic<bool> &low_latency)
    : _setup(setup), _frames(std::move(frames)), _lines(std::move(lines)), _lowlat(low_latency),
      _rs(setup.shift_hz, setup.band), _band(setup.band) {
  if (best()) _active = 0;
  if (two()) _threads.emplace_back([this] { resample_b_loop(); });
  _threads.emplace_back([this] { frontend_loop(); });
  _threads.emplace_back([this] { equalize_loop(); });
  _threads.emplace_back([this] { decode_loop(); });
}

HdzWatch::~HdzWatch() {
  _stop = true;
  _bq.wake(), _fq.wake(), _eq.wake(), _dq.wake();
  for (auto &t : _threads) t.join();
}

// One bank of the watch: unpacked, its level read, the antenna taken (Best), resampled, on to the front end.
HdzLevel::Looked HdzWatch::bank(const std::vector<uint8_t> &words, double t_s, uint64_t missing) {
  fill_lost(missing, words.size() / 8, t_s);
  unpack16(words, _iq, uses_b() ? &_iq_b : nullptr, kBLead);
  const HdzLevel::Looked level = read_level();
  const size_t pairs = _iq.size() / 2;
  int16_t *const iq_b = uses_b() ? _iq_b.data() + kBLead : nullptr;
  if (best()) {  // one antenna from here on: the one in use, as the front end reads it now (select.h)
    _sel.process(_iq.data(), iq_b, pairs, _fe_locked, _fe_reading);
    _active = _sel.active();
    _switches = _sel.switches();
  }
  // A front end locks only to its own band's symbols, so a watch of the other band never locks: while it has no lock,
  // the band the samples show (dsp/hdz/band.h), and band() tells the radio to make the watch again for it
  if (_fe_locked) _probe.locked();
  else _band = _probe.push(_band, _iq.data(), iq_b, pairs);
  send_bank(pairs, t_s, false);
  return level;
}

void HdzWatch::fill_lost(uint64_t missing, size_t pairs, double t_s) {
  if (!_setup.fill_lost || missing == 0 || pairs == 0 || missing > hdz::kLostMost / pairs) return;
  uint32_t seed = static_cast<uint32_t>(_filled.load());
  for (uint64_t k = 0; k < missing; k++) {
    _iq.resize(2 * pairs);
    hdz::placeholders(_iq.data(), _iq.size(), seed);
    if (uses_b()) {
      _iq_b.resize(kBLead + 2 * pairs);
      hdz::placeholders(_iq_b.data() + kBLead, 2 * pairs, seed);
    }
    send_bank(pairs, t_s, true);
  }
  const uint64_t filled = _filled += missing;
  if (filled % 256 < missing) KP_LOGI("radio: hdz %llu lost banks stood in for", static_cast<unsigned long long>(filled));
}

void HdzWatch::send_bank(size_t pairs, double t_s, bool lost) {
  Block blk;
  blk.t_s = t_s;
  blk.lost = lost;
  blk.y = _ypool.take();
  blk.y.resize(_rs.capacity(pairs));
  blk.y.resize(_rs.process(_iq.data(), pairs, blk.y.data()));
  if (two()) {  // on to antenna B's resampler (resample_b_loop), which queues it for the front end
    blk.iq_b = std::move(_iq_b);
    _iq_b = _bpool.take();
    _bq.push_waiting(std::move(blk));
  } else {
    to_front_end(std::move(blk));
  }
}

// The bank's level sums (HdzLevel), into the status's stretch.
HdzLevel::Looked HdzWatch::read_level() {
  const HdzLevel::Looked l = HdzLevel::look(_iq.data(), uses_b() ? _iq_b.data() + kBLead : nullptr, _iq.size() / 2);
  _lv.add(l);
  if (const std::optional<HdzLevel::Read> r = _lv.stretch(kFs)) {
    std::lock_guard<std::mutex> lk(_sm);
    _level = r->rms(), _level_a = r->a, _level_b = r->b;
  }
  return l;
}

void HdzWatch::to_front_end(Block &&blk) {
  // the front end is behind: its oldest block goes (it locks again), the writer never waits
  _fq.push(std::move(blk), [this](Block &lost, Block &) { recycle(lost); });
}

void HdzWatch::recycle(Block &blk) {
  _ypool.give(std::move(blk.y));
  if (blk.y_b.capacity()) _ypool.give(std::move(blk.y_b));
}

// Antenna B's half of bank(): each block's bank of B through the delay and B's resampler, then the block to the front
// end's queue. A's resampler and this one are made for the same watch and see the same banks, so the two halves of a
// block come out the same length.
void HdzWatch::resample_b_loop() {
  start_thread(_setup.tag, "hdz antenna b");
  hdz::Resampler rs(_setup.shift_hz, _setup.band);
  hdz::AntennaPrep prep;
  Load load(_load_b);
  Block blk;
  while (!_stop) {
    if (_bq.pop(blk, kPopMs, _stop)) {
      const auto t0 = Clock::now();
      const size_t pairs = (blk.iq_b.size() - kBLead) / 2;  // (the bank after its room: kBLead)
      const int16_t *const delayed = prep.process_ahead(blk.iq_b.data() + kBLead, pairs);
      blk.y_b = _ypool.take();
      blk.y_b.resize(rs.capacity(pairs));
      rs.process(delayed, pairs, blk.y_b.data());
      blk.y_b.resize(blk.y.size());  // (the same count by construction; the front end reads this many of both)
      _bpool.give(std::move(blk.iq_b));
      to_front_end(std::move(blk));
      load.add(since_s(t0));
    }
    load.second();
  }
}

void HdzWatch::frontend_loop() {
  start_thread(_setup.tag, "hdz front end");
  std::shared_ptr<hdz::FrontEnd> fe;  // shared with the batches the equalizer thread still holds
  // fe's status after every block: for the radio's status, and for Best's selector on the DSP thread
  const auto publish = [this](const hdz::Status &st) {
    {
      std::lock_guard<std::mutex> l(_fm);
      _stat = st;
    }
    _fe_locked = st.locked, _fe_reading = st.ant_snr_db[0];
  };
  Load load(_load_fe);
  auto t_prev = Clock::now();
  bool deep = false;  // the queue is half full and that was logged
  Block blk;
  while (!_stop) {
    if (_fq.pop(blk, kPopMs, _stop)) {
      const auto ta = Clock::now();
      // A stall, for reading after a flight: a block 20 ms after the one before (they come every 0.2 ms), or the
      // queue half full.
      const double gap = std::chrono::duration<double>(ta - t_prev).count();
      const size_t depth = _fq.size();
      const bool was_deep = deep;
      deep = depth >= (deep ? kFrontEndQueue / 8 : kFrontEndQueue / 2);
      if (fe && (gap >= 0.020 || (deep && !was_deep)))
        KP_LOGW("stall: HDZero front end: %.1f ms since the block before, queue %zu of %zu, dropped %llu", gap * 1e3,
                depth, kFrontEndQueue, (unsigned long long)_fq.dropped());
      t_prev = ta;
      if (!fe) {
        fe = std::make_shared<hdz::FrontEnd>(_setup.shift_hz, kAvgCycles, blk.y_b.empty() ? 1 : 2, _setup.band);
        fe->set_doubt(true);  // the cells' doubts, for hiding blocks received badly (decode_loop)
      }
      std::vector<hdz::EqIn> syms = _epool.take();
      syms.clear();
      fe->push_sync(blk.y.data(), blk.y.size(), syms, blk.y_b.empty() ? nullptr : blk.y_b.data(), blk.lost);
      publish(fe->status());
      load.add(since_s(ta));
      if (syms.empty()) {
        _epool.give(std::move(syms));
      } else {
        // the equalizer is behind: its oldest batch goes, and the one after it knows that symbols are missing
        _eq.push(Batch{fe, std::move(syms), false, blk.t_s}, [this](Batch &lost, Batch &next) {
          _epool.give(std::move(lost.syms));
          next.gap = true;
        });
      }
      recycle(blk);
    } else if (fe) {  // no samples for a while (the stream stalled): the old front end and its status go
      fe.reset();
      publish(hdz::Status{});
    }
    load.second();
  }
}

void HdzWatch::equalize_loop() {
  start_thread(_setup.tag, "hdz equalizer");
  Load load(_load_eq);
  uint64_t link_packets = 0;  // of the front end whose data link _osd holds
  const void *link_fe = nullptr;
  std::vector<std::vector<hdz::EqIn>> done;  // batches the front end's equalizer side gave back
  double t_s = 0;                            // the batch in hand's
  // The decoder is behind: a strip joins the one before it while that is still queued (its rows follow that one's),
  // and when the queue is full its oldest entry goes.
  const auto join = [this](Cells &ahead, Cells &next) {
    if (ahead.mode != next.mode || ahead.row1 != next.row0) return false;
    ahead.cells.insert(ahead.cells.end(), next.cells.begin(), next.cells.end());
    ahead.row1 = next.row1, ahead.t_s = next.t_s;
    _cpool.give(std::move(next.cells));
    return true;
  };
  const auto lost = [this](Cells &oldest, Cells &) { _cpool.give(std::move(oldest.cells)); };
  // a frame's picture rows row0 <= r < row1, to the decode thread
  const hdz::FrontEnd::FrameFn on_cells = [&](const uint8_t *cells, size_t n, const hdz::Mode &mode, int row0, int row1) {
    Cells f{_cpool.take(), &mode, row0, row1, t_s};
    f.cells.assign(cells, cells + n);
    _dq.push_merging(std::move(f), join, lost);
  };
  Batch b;
  while (!_stop) {
    if (_eq.pop(b, kPopMs, _stop)) {
      const auto ta = Clock::now();
      if (b.gap) b.fe->equalize_gap();  // symbols are missing: the frame in progress goes, the next start is awaited
      done.clear();
      t_s = b.t_s;
      b.fe->set_strips(_lowlat.load(std::memory_order_relaxed) ? kHdzStripRows : 0);
      b.fe->equalize(std::move(b.syms), on_cells, done);  // (it keeps the batch a few rounds: hdz::EqIn)
      if (const hdz::Osd &o = b.fe->osd(); o.packets != link_packets || b.fe.get() != link_fe) {
        std::lock_guard<std::mutex> l(_sm);
        _osd = o, link_packets = o.packets, link_fe = b.fe.get();
      }
      load.add(since_s(ta));
      b.fe.reset();
      for (auto &v : done) _epool.give(std::move(v));
    }
    load.second();
  }
}

void HdzWatch::decode_loop() {
  start_thread(_setup.tag, "hdz decode");
  // the picture, its mode's size (960 x 720; 720 x 536 at 90 fps, 1440 x 1080 at 30); another mode: black until its
  // rows come
  std::vector<uint8_t> rgbx(size_t(hdz::MAX_W) * hdz::MAX_H * 4);
  const hdz::Mode *shape = nullptr;
  // blocks received badly keep the picture before for a frame or two instead of flashing (blocks.h Hide)
  hdz::HideState hidden;
  RowPair rows(_setup.tag);
  hdz::Osd osd;
  const OsdPainter &painter = osd_painter();
  Load load(_load_decode);
  uint64_t decoded = 0, decoded_at_last = 0;
  Cells f;
  while (!_stop) {
    if (_dq.pop(f, kPopMs, _stop)) {
      const auto ta = Clock::now();
      const hdz::Mode &m = *f.mode;
      if (&m != shape) {
        std::fill(rgbx.begin(), rgbx.end(), 0), shape = &m;
        KP_LOGI("radio: HDZero mode %s, %d x %d", m.name, m.w, m.h);
      }
      const int y0 = 8 * f.row0, y1 = 8 * f.row1;
      const size_t stride = size_t(m.w) * 4;
      const hdz::Hide h = hidden.from(m, f.row0);
      rows.decode(f.cells, m, rgbx.data() + size_t(y0) * stride, f.row1 - f.row0, &h);
      // the OSD into those lines, as the data link has it now (every pixel under it is the picture's again each
      // time, a block that is kept too: blocks.h Hide decodes it again from the cells it was last shown from)
      {
        std::lock_guard<std::mutex> l(_sm);
        osd = _osd;
      }
      painter.draw(osd, rgbx.data(), m.w, m.h, y0, y1);
      // low latency: each line at once (as two fields of half the lines, the way analog's come)
      if (_lines && _lowlat.load(std::memory_order_relaxed))
        for (int y = y0; y < y1; y++) {
          Line ln{rgbx.data() + stride * y, m.w, y / 2, (y & 1) ? 0 : 1, m.h / 2, nullptr};
          ln.t_s = f.t_s;
          _lines(ln);
        }
      if (f.row1 == m.rows) {  // (a frame is counted, and given whole, at its last rows)
        decoded++;
        _last_frame_ms = ms_now();
        if (_frames) _frames(Frame{rgbx.data(), m.w, m.h, nullptr});
      }
      load.add(since_s(ta));
      _cpool.give(std::move(f.cells));
    }
    if (const double dt = load.second(); dt > 0) {
      _fps = static_cast<float>((decoded - decoded_at_last) / dt);
      decoded_at_last = decoded;
    }
  }
}

HdzWatch::Status HdzWatch::status() const {
  Status s;
  s.antennas = _setup.antennas;
  s.band = _setup.band;
  s.active = _active;
  s.switches = _switches;
  s.fps = _fps;
  const int64_t last = _last_frame_ms;
  s.frame_age_ms = last < 0 ? -1 : ms_now() - last;
  s.load_b = _load_b, s.load_fe = _load_fe, s.load_eq = _load_eq, s.load_decode = _load_decode;
  s.dropped_fe = _fq.dropped(), s.dropped_eq = _eq.dropped(), s.dropped_decode = _dq.dropped();
  s.filled = _filled;
  {
    std::lock_guard<std::mutex> l(_fm);
    s.fe = _stat;
  }
  std::lock_guard<std::mutex> l(_sm);
  s.level = _level, s.level_a = _level_a, s.level_b = _level_b;
  s.snr_db[0] = s.fe.ant_snr_db[0], s.snr_db[1] = s.fe.ant_snr_db[1];
  if (s.active >= 0 && s.fe.ants > 0) {
    // Best: the front end reads the antenna in use alone. The idle one's figure is an estimate: that reading moved by
    // the two levels' ratio (what the selector compares). None without a reading or a level.
    const double r = s.fe.ant_snr_db[0], lv[2] = {_level_a, _level_b};
    const double idle = r > 0 && lv[0] > 0 && lv[1] > 0 ? r + 20 * std::log10(lv[!s.active] / lv[s.active]) : 0;
    s.snr_db[s.active] = static_cast<float>(r), s.snr_db[!s.active] = static_cast<float>(idle);
  }
  s.undecoded = hdz::undecoded_mode(_osd);
  if (s.fe.mode) s.aspect = hdz::picture_aspect(*s.fe.mode, _osd);
  s.link_packets = _osd.packets, s.link_bad = _osd.bad;
  // ("BTFL"; ff ff ff ff without one. Bytes off the air: only what a JSON string takes as it is)
  for (int i = 1; i < 5 && _osd.have_status; i++)
    if (const uint8_t c = _osd.status[i]; c > 0x20 && c < 0x7f && c != '"' && c != '\\') s.fc += static_cast<char>(c);
  s.vtx_temp = _osd.status[6];
  return s;
}

}  // namespace kp
