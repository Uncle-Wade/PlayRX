// Play RX: one HDZero watch's decoder. fpvDROID's HdzWatch (native/radio/hdz_watch.h/.cpp, github.com/Auburn/fpvDROID
// v1.0.1, 1b3fa9a, GPL-2.0; Jordan Peck), itself kepyur's HDZero half of the radio (github.com/gilankpam/kepyur, GPL-2.0:
// native/radio/watch_hdz.cpp). Changed for Play RX on 2026-12-17:
//   - the pictures go out whole to the FrameSink, and with low latency each line as its rows are decoded to the
//     LineSink (as two fields of half the lines, the way analog's come), as Play RX's watch did before;
//   - the OSD is drawn into the picture's lines (osd_draw.h), not kept as a layer: the feeds, the DVR and the low latency
//     window all show it;
//   - no core pinning (Android's), no picture keeper (the DVR takes its copy from the FrameSink);
//   - its threads named "<tag> hdz ..." (arx::perf) and raised as Play RX's radio threads are.
//
// It runs the decoder (kepyur dsp/hdz) on up to five threads after the DSP thread:
//   DSP thread         bank(): each bank unpacked (int16 I, Q = the 12-bit value x 16, as the decoder was checked on),
//                      its level read, the better antenna taken (Best), and resampled (40 -> 27 MS/s, or 17 in the
//                      narrow band); while the front end has no lock, the band the samples show (dsp/hdz/band.h);
//                      banks the stream lost stood in for (fill_lost)
//   antenna B thread   with Combine: antenna B's delay and resampler; the DSP thread waits for it when its queue is
//                      full (both resamplers must see the same banks)
//   front-end thread   finds and corrects each symbol (FrontEnd::push_sync)
//   equalizer thread   each frame's picture stream from the symbols (FrontEnd::equalize), and the data link (OSD)
//   decode thread      the picture stream to an RGBX frame of the VTX's mode (960 x 720, or 720 x 536 at 90 fps,
//                      1440 x 1080 at 30: dsp/hdz/mode.h), with a helper that takes every other row, and the OSD
// Each queue loses its oldest entry when full, never waits (but B's).
//
// An HdzWatch is one watch with one use of the antennas. Its threads start with it and end with it: the radio makes
// one with the watch's first bank, another when Diversity or the band changes (the new decoder locks within a frame or
// two), and lets it go with the watch.
#pragma once
#include <algorithm>
#include <atomic>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "band.h"
#include "hdz.h"
#include "hdz_gain.h"
#include "resample.h"
#include "select.h"
#include "thread_queue.h"
#include "video.h"

namespace kp {

// Low latency: the picture rows (8 lines each) of a strip, ~2 ms of picture (kepyur's 02fcec9).
constexpr int kHdzStripRows = 10;

class HdzWatch {
public:
  enum class Antennas { Off, Combine, Best };  // Radio::kDivOff, kDivCombine, kDivBest
  struct Setup {
    double shift_hz;     // where the carrier is in the stream, from its centre
    Antennas antennas;   // Off: A alone. Combine: both through the decoder. Best: one at a time (dsp/hdz/select.h)
    hdz::Band band = hdz::Band::Wide;  // the wide (every mode but one) or the narrow (540p60)
    bool fill_lost = true;  // banks the stream lost are stood in for (bank()); false: left out, as they once were
    std::string tag;        // the radio's ("slot 2"), for its threads' names
  };
  // The watch as the status and the log show it. As made: a watch before its first bank.
  struct Status {
    Antennas antennas = Antennas::Off;
    hdz::Band band = hdz::Band::Wide;
    hdz::Status fe{};        // the front end's: lock, carrier, clock, EVM, frames, the VTX's mode
    // The VTX's mode where its status packet names one the decoder does not take (dsp/hdz/mode.h, undecoded_mode):
    // then the front end gives no frame, and this mode is named in place of fe.mode. nullptr otherwise.
    const hdz::StatusMode *undecoded = nullptr;
    // The shape the goggles would show the mode's picture at, "4:3" or "16:9" (dsp/hdz/mode.h picture_aspect);
    // nullptr while not known.
    const char *aspect = nullptr;
    float snr_db[2] = {};    // each antenna's signal over noise (0: none). Best: the idle one's is an estimate
    int active = -1;         // Best: the antenna receiving (0 = A, 1 = B); -1: not Best
    uint64_t switches = 0;   // Best: its changes of antenna
    double level = 0, level_a = 0, level_b = 0;  // the last stretch's level (rms): the stronger antenna's, each one's
    float fps = 0;
    int64_t frame_age_ms = -1;  // since the decoder last finished a frame; -1: none yet
    double load_b = 0, load_fe = 0, load_eq = 0, load_decode = 0;  // each thread's share of its time
    uint64_t dropped_fe = 0, dropped_eq = 0, dropped_decode = 0;   // lost to each full queue, since the watch was made
    uint64_t filled = 0;     // lost banks stood in for
    uint64_t link_packets = 0, link_bad = 0;  // the data link: packets with both checksums right; headers that failed
    std::string fc;          // the flight controller's name as the VTX sends it ("BTFL"; none without one)
    int vtx_temp = 0;        // the VTX's temperature level (its status packet)
    // A picture is coming. (The front end's lock is its timing alone, which comes and goes on a transmitter a channel
    // away with no frame decoded, and of a VTX in a mode the decoder does not take the front end gives no frame.)
    bool picture() const { return fe.locked && fps > 0 && !undecoded; }
    // "720p60", "540p90 crop", "1080p30" (dsp/hdz/mode.h), or undecoded's ("1080p24")
    const char *mode_name() const { return undecoded ? undecoded->name : fe.mode ? fe.mode->name : ""; }
  };

  // frames: its whole pictures (of the VTX's mode), on its decode thread. lines: with *low_latency, each picture
  // line as soon as its rows are decoded (and the OSD drawn on them). Both and low_latency are read for as long as the
  // watch lives.
  HdzWatch(const Setup &setup, FrameSink frames, LineSink lines, const std::atomic<bool> &low_latency);
  ~HdzWatch();
  HdzWatch(const HdzWatch &) = delete;
  HdzWatch &operator=(const HdzWatch &) = delete;

  const Setup &setup() const { return _setup; }
  // DSP thread: one bank of the watch (64-bit words, both paths in each: wifi-sdr stream88xx.h), its samples in at
  // t_s (steady clock, s). Returns the bank's level sums: what the gain follows, a stretch at a time (hdz_gain.h).
  // missing: banks the stream lost between the one before and this one (BankOrder; 0: it follows on). Placeholders
  // of their length stand in for them (fill_lost), so that the symbols after them come when they are due.
  HdzLevel::Looked bank(const std::vector<uint8_t> &words, double t_s, uint64_t missing);
  Status status() const;  // any thread
  // What waits in its queues now: blocks of samples for the front end (with those still on their way through antenna
  // B's resampler), batches of symbols for the equalizer, frames (or strips) for the decoder. A caller that can hold
  // its banks back while these are long loses nothing to a full queue: the tests do. Any thread.
  struct Queued {
    size_t blocks = 0, batches = 0, frames = 0;
  };
  Queued queued() const { return {_bq.size() + _fq.size(), _eq.size(), _dq.size()}; }
  // The band its samples show while its front end has no lock (dsp/hdz/band.h BandProbe): another than Setup::band
  // means the VTX is in the other band, and the watch must be made again for it. Setup::band until then. Any thread.
  hdz::Band band() const { return _band; }

private:
  // 27 MS/s samples on their way to the front end, one block per bank
  struct Block {
    std::vector<std::complex<float>> y, y_b;  // y_b: antenna B, the same length (empty with one antenna)
    std::vector<int16_t> iq_b;                // antenna B's bank, on its way to its resampler (_bq only): kBLead
                                              // values of room, then the bank
    double t_s = 0;                           // its bank's
    bool lost = false;                        // placeholders for a lost bank (fill_lost)
  };
  // A lost bank took its samples with it: the symbols after it came sooner than the front end expected, it moved its
  // window and gave up the frame it was in, one frame a lost bank. Placeholders of the bank's length in its place
  // (hdz::placeholders), told to the front end as such, keep every symbol after it where it was due; the few symbols
  // lost show nothing and the frame goes on. A hole longer than hdz::kLostMost is left as it is.
  void fill_lost(uint64_t missing, size_t pairs, double t_s);
  void send_bank(size_t pairs, double t_s, bool lost);  // _iq (and _iq_b) resampled, on to the front end
  std::atomic<uint64_t> _filled{0};  // banks stood in for so far

  struct Batch {
    std::shared_ptr<hdz::FrontEnd> fe;
    std::vector<hdz::EqIn> syms;
    bool gap = false;  // batches before this one were lost: the frame in progress is lost
    double t_s = 0;
  };
  // one frame's picture stream on its way to the decoder, or a strip of it
  struct Cells {
    std::vector<uint8_t> cells;             // of picture rows row0 <= r < row1, from row0's first cell
    const hdz::Mode *mode = &hdz::k720p60;  // how the cells make a picture
    int row0 = 0, row1 = 0;
    double t_s = 0;                         // when the samples that completed them came in
  };
  static constexpr size_t kBQueue = 16;          // ~3 ms
  static constexpr size_t kFrontEndQueue = 256;  // ~50 ms
  static constexpr size_t kEqQueue = 256;        // ~50 ms, about 5 symbols (43 kB) each
  static constexpr size_t kDecodeQueue = 4;      // frames (a strip joins the one of its frame still queued)

  bool two() const { return _setup.antennas == Antennas::Combine; }  // both antennas go through the decoder
  bool best() const { return _setup.antennas == Antennas::Best; }    // one at a time: _sel picks
  bool uses_b() const { return _setup.antennas != Antennas::Off; }   // either way, antenna B's samples are read
  // Antenna B's bank sits in its vector after room for B's delay, so that with both antennas through the decoder B's
  // thread has the delayed bank without moving it (hdz::AntennaPrep::process_ahead; Best reads B where it is).
  static constexpr size_t kBLead = 16;
  static_assert(kBLead >= 2 * hdz::AntennaPrep::SKEW);
  HdzLevel::Looked read_level();
  void to_front_end(Block &&blk);
  void recycle(Block &blk);
  void resample_b_loop();
  void frontend_loop();
  void equalize_loop();
  void decode_loop();

  const Setup _setup;
  const FrameSink _frames;
  const LineSink _lines;
  const std::atomic<bool> &_lowlat;
  std::atomic<bool> _stop{false};

  // the DSP thread's (bank())
  hdz::Resampler _rs;
  hdz::AntennaSelect _sel;
  std::vector<int16_t> _iq, _iq_b;        // the bank as int16 I, Q (the 12-bit value x 16), each antenna (B's from
                                          // _iq_b[kBLead] on)
  hdz::BandProbe _probe;                  // while the front end has no lock: the band its samples show
  std::atomic<hdz::Band> _band;           // band()
  HdzLevel _lv;                           // the status's level, a stretch at a time

  ThreadQueue<Block> _bq{kBQueue};        // to antenna B's resampler: the one the DSP thread waits for
  ThreadQueue<Block> _fq{kFrontEndQueue};
  ThreadQueue<Batch> _eq{kEqQueue};
  ThreadQueue<Cells> _dq{kDecodeQueue};
  Pool<std::vector<int16_t>> _bpool{kBQueue};
  Pool<std::vector<std::complex<float>>> _ypool{2 * kFrontEndQueue};
  Pool<std::vector<hdz::EqIn>> _epool{kEqQueue};
  Pool<std::vector<uint8_t>> _cpool{2 * kDecodeQueue};

  std::atomic<bool> _fe_locked{false};  // the front-end thread, after every block: its lock, and the antenna in
  std::atomic<float> _fe_reading{0};    // use's signal over noise, dB (what Best's selector goes by)
  std::atomic<int> _active{-1};
  std::atomic<uint64_t> _switches{0};
  std::atomic<double> _load_b{0}, _load_fe{0}, _load_eq{0}, _load_decode{0};
  std::atomic<float> _fps{0};
  std::atomic<int64_t> _last_frame_ms{-1};
  mutable std::mutex _fm;  // _stat
  hdz::Status _stat{};     // the front end's, after its last block (frontend_loop)
  mutable std::mutex _sm;  // the status's values below
  hdz::Osd _osd{};         // the data link's (the OSD screen), as the equalizer thread last had it
  double _level = 0, _level_a = 0, _level_b = 0;

  std::vector<std::thread> _threads;
};

}  // namespace kp
