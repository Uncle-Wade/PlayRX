// Play RX: fpvDROID's native/radio/gain_control.h (github.com/Auburn/fpvDROID v1.0.1, 1b3fa9a, GPL-2.0; Jordan Peck), unchanged.
// fpvDROID radio: the adapter's gain, by hand or left to the app ("Auto"): whose it is, which banks the analog
// rule reads, the hold at 40 MS/s, and how a change reaches the chip. The analog rule itself is analog_gain.h,
// HDZero's hdz_gain.h.
//
// The chip's own gain control is made for Wi-Fi frames. With it on, the chip's frame detector takes an FM video
// signal for the start of a frame about once a line: the gain steps (up to some 13 dB, for 12 us, and back;
// thousands of times a second). Each step leaves an offset behind the chip's DC filter, decaying over some 4 us at
// the stream's zero frequency. Where the signal is no larger than that offset the discriminator follows the offset
// in place of the signal: black streaks across the picture (at 20 MS/s the stream's zero frequency is under
// blanking). So the chip's control is never on: Auto is a gain the app picks and writes to the chip, as Manual is.
//
// Held at kTop: a stream of kHoldFs with the carrier kHoldHz or more off its 0 Hz (from the banks' own rate and
// shift_hz). The limiter's colour harm depends on where the carrier sits in the stream, not on the rate
// (logs/rev40/impl/delimit.md): a carrier squared on I and Q has its angle off by an error at four times its
// frequency off 0 Hz, and the levels whose four times land in the colour band are the ones within about 1.2 MHz of
// 0 Hz. At 20 MS/s the carrier is 2 MHz off and those are the dark greys; at 40 MS/s off-centre tuning puts it 5 to
// 7.5 MHz off (Radio::offset_centre), and the levels from blanking up stay clear of it (but for the whites when the
// carrier is 5 MHz under the centre). MEASURED (Pixel 8 Pro, 2026-12-10): the VTX next to the phone at 30 dB,
// 40 MS/s, 7 MHz off, the stream 25 dB over the ceiling: the colour noise 7 % more than at 0 dB, luma no worse. A model
// of the limiter (logs/rev40/impl/gain3.md) brackets that recording when it limits at 160 MS/s (+17 %) or 320 MS/s
// (+1 %) ahead of the 40 MHz band, and not at 80 MS/s (1.9 times) or at 40 MS/s (2.3 times in the bright parts, where
// the real one has 10 % more). At 160 MS/s it puts a darker scene, 7 MHz off, at +1 % at 6 dB over the ceiling (a VTX
// across a room), +5 % at 17, +20 % at 25 and +32 % at 35 (beside the receiver), the bright parts a little more;
// 5 MHz under the centre (the whites nearest 0 Hz) at +31 to +45 % from 17 to 35 dB over, the bright parts 1.5 to 1.7
// times (2.3 on the close scene at 25 dB over). The hold gives that colour noise up for never standing at a lower rung
// when the signal drops (behind a wall). kHoldHz is under the 5 MHz the tuning gives at its nearest; nearer is worse
// on the model (3.5 MHz off: the colour lost on one side, the whites 2.8 times on the other). With off-centre tuning
// off (the carrier on 0 Hz), at 20 MS/s, and after a fallback from 40 to 20 MS/s (from kTop, the reading begun
// again) AnalogGain's steps apply.
//
// A reading (an HDZero stretch, as an analog reading) takes only banks the chip captured at the app's pick: wifi-sdr
// stamps each bank with the gain it has (BankMeta::gain_db; none while a change is under way, from the write until the
// banks queued behind it have gone). Banks from before a change, or taken while the chip has not yet got it (a write
// held up, or tried again), are not read, so they cannot be answered with a second step.
//
// A change of gain must not cost picture: the radio has it written to the chip while the stream runs (one register
// for each antenna: wifi-sdr's live gain, StreamCfg::live_igi), never by starting the stream again, which would drop
// 150 ms of samples. What a step does to the samples: the carrier's size changes by the step's ratio from one sample
// to the next, and the mixer's offset, which is ahead of the gain, steps with it; the chip's DC filter takes that
// step out again over its time constant (some 5 us). The discriminator minds neither: the video's levels are in the
// carrier's frequency, which the gain does not move, so the decoder is not told. Nor can the step be put into the
// vertical blanking: the chip takes the new gain as it captures one of the next banks, which may be anything up to
// the queue of banks on their way (tens of ms), and path B's register a few banks after path A's. MEASURED on a
// model of a step put into a strong recording (both ways, the offset's step up to 150 counts; logs/rev40/impl/gain.md):
// no line is drawn (the step's own picture within 3.7 levels); with Blind spot repair on, the pictures differ from a
// stream that had the new gain all along by 1 to 3 levels for 0.4 s or so while the repair settles at the new size.
// Blind spot repair keeps a time constant for each gain (blind_spot_repair.h), and is told the gain from the same
// stamps.
//
// An HDZero watch has another pick: its OFDM is not of one size, and the gain follows the samples' level (hdz_gain.h).
// Whose the gain is, and how a change reaches the chip, are the same.
//
// Whose the gain is, is kept here too, so that the radio only asks (for_tune) and feeds (watch):
//   by hand           the Gain setting holds it, for a watch and for a scan alike;
//   left to the app   AnalogGain's pick for the carrier being watched (HDZero's for an HDZero watch); a scan, a sweep
//                     and the stream test have kScan;
//   the chip's own    never, but for the debug switch KP_APP_GAIN=0 (to see its steps beside the app's gain).
//
// The clock is the caller's, in ms of one steady clock. The Gain setting, the debug switch, automatic() and
// asked_db() are for any thread; the rest is the DSP thread's.
#pragma once
#include <atomic>
#include <cmath>
#include <cstdint>
#include <optional>

#include "analog_gain.h"
#include "hdz_gain.h"

namespace kp {

// The gain a watched bank was taken at, from the chip's stamps (wifi-sdr's BankMeta::gain_db, on its 0.95 dB steps):
// the gain asked when the stamp is within kStampDb of it, else the whole dB, as the gains asked are. A bank with none
// (a change under way: from the write until the banks queued behind it have gone) has the last stamped bank's of the
// same stream. wifi-sdr stamps the first bank of every stream, and goes on stamping the gain from before a change
// until the write; so a bank taken before the chip has a new gain never reads as at it, and a step is never answered
// twice (GainControl::watch reads only banks at its pick).
class StampedGain {
public:
  static constexpr double kStampDb = 1;  // a bank's stamp within this of the pick is the pick (0.95 dB steps)
  // A bank's stamp (< 0: none) and stream (wifi-sdr's generation), with the gain last asked for. The gain it was taken
  // at, or -1: not known (no bank of this stream stamped yet: the chip's own gain control never stamps).
  double of(double stamp, uint32_t gen, double asked) {
    if (stamp >= 0) {
      _db = std::fabs(stamp - asked) < kStampDb ? asked : std::round(stamp);
      _gen = gen;
      return _db;
    }
    return _gen == gen ? _db : -1;
  }

private:
  double _db = -1;      // the last stamped bank's gain
  uint32_t _gen = ~0u;  // and its stream
};

class GainControl {
public:
  // A scan, a sweep and the stream test, and the adapter as it is opened: the gain the chip idles at with its own
  // control on (IGI 0x40, what wifi-sdr's bring-up leaves). Weak carriers have been found with it all along.
  static constexpr double kScan = 15;
  // A stream of this rate or more with the carrier this far or further off its 0 Hz: AnalogGain::kTop, held
  static constexpr double kHoldFs = 40e6, kHoldHz = 4.5e6;
  static constexpr double kSameCarrierHz = 1e6;  // a watch within this of the last one is of the same carrier

  // What the receiver is given (wifi-sdr's RxSettings::agc and gain_db; this builds without its header).
  struct Setting {
    bool chip;  // the chip's own gain control
    double db;  // otherwise: fixed at this
  };

  // ---- any thread
  // The Gain setting: db >= 0 holds the adapter there; below 0 leaves the gain to the app (as at the start).
  // True: that is a change, which the next tune takes up.
  bool set_by_hand(double db) { return _hand_db.exchange(db) != db; }
  // The debug switch (KP_APP_GAIN): off, a gain left to the app goes to the chip's own gain control instead, as
  // it did before there was this. From the next tune.
  void set_enabled(bool on) { _enabled = on; }
  bool automatic() const { return _hand_db.load() < 0; }  // the Gain setting leaves it to the app
  double asked_db() const { return _asked_db.load(); }    // the gain the receiver was last given (for_tune)

  // ---- the DSP thread
  // An analog watch of the carrier at hz begins. Another carrier than the last one watched: AnalogGain::kTop again,
  // and nothing known of its level. The same one: the rung it had.
  void watch_started(double hz);
  // An HDZero watch begins: the app's pick is HdzGain's until the next analog watch, from HdzGain::kStart, up to
  // HdzGain::kTop, or the receiver's top gain max_db if that is less. What is known of the analog carrier watched last
  // stays.
  void hdz_watch_started(double max_db) { _hdz.emplace(max_db); }
  // What the receiver is to be given: at a tune, and after watch() has said true. watching: for the carrier being
  // watched; otherwise for a scan, a sweep or the stream test.
  Setting for_tune(bool watching);
  // A bank of the watched stream as the chip gave it: its rate, the carrier's distance from its 0 Hz (shift_hz),
  // the chip's gain stamp (< 0: none) and the stream it is of (wifi-sdr's BankMeta).
  struct BankSeen {
    double fs, shift_hz, stamp;
    uint32_t gen;
  };
  // Such a bank, with what LevelReading::look() made of path A, and of path B when both are in use (b: null when
  // path A is used alone), taken at t_ms. True: the app's pick has changed, and the receiver is to be given
  // for_tune(true), the gain alone. At kHoldFs with the carrier kHoldHz or more off, the app's pick is kTop and stays
  // there (held()); a change either way starts the reading over. The stream is read whoever has the gain (size());
  // while the gain is the app's, only banks at its pick are, and it is only then ever moved.
  bool watch(const BankSeen &s, const LevelReading::Looked &a, const LevelReading::Looked *b, int64_t t_ms);
  // A bank of the HDZero watch as the chip gave it, with its level sums (HdzWatch::bank()). True: the app's pick has
  // changed, as watch() says it. As an analog reading, the stretch the pick follows (HdzGain::update) is of banks the
  // chip took at the pick alone, and it only moves while the gain is the app's (the stretch starts again meanwhile).
  bool hdz_bank(const BankSeen &s, const HdzLevel::Looked &l);
  double hdz_read() const { return _hdz ? _hdz->read : 0; }  // the last HDZero stretch hdz_bank() gave HdzGain (rms)
  // The gain the last bank given to watch() (or hdz_bank()) was taken at, or with no stamp to go by (the chip's own
  // gain control) the one asked: what Blind spot repair is told.
  double bank_db() const { return _bank_db >= 0 ? _bank_db : asked_db(); }
  bool held() const { return _held; }
  // the app's pick for the carrier being watched
  double picked_db() const { return _hdz ? _hdz->pick.gain() : _rule.db(); }
  // The last reading's size (or the glance's that took the gain up): the stronger path's, less its DC line (counts
  // rms).
  float size() const { return _size; }

private:
  // The last bank given to watch() or hdz_bank() was taken at the pick `db`.
  bool at(double db) const { return _bank_db >= 0 && std::fabs(_bank_db - db) < StampedGain::kStampDb; }
  void hold_for(double fs, double shift_hz);
  void changed();
  // The gain is the app's to move: not held by hand, nor given to the chip's own gain control (set_enabled).
  bool ours() const { return automatic() && _enabled.load(); }

  std::atomic<double> _hand_db{-1};        // set_by_hand()
  std::atomic<bool> _enabled{true};        // set_enabled()
  std::atomic<double> _asked_db{kScan};    // for_tune()
  AnalogGain _rule;      // the pick for the carrier being watched,
  LevelReading _level;   // its stream's size as it is read,
  float _size = 0;       // and the last size the rule was given
  double _hz = 0;        // the carrier they are of
  bool _held = false;    // hold_for()
  StampedGain _stamps;   // the gain each watched bank was taken at
  double _bank_db = -1;  // the last one's (< 0: not known)
  // The HDZero watch that is on, made with it: its pick, the stretch under way of banks at the pick, and the last
  // stretch's level the pick was given (hdz_read()).
  struct Hdz {
    explicit Hdz(double max_db) : pick(max_db) {}
    HdzGain pick;
    HdzLevel level;
    double read = 0;
  };
  std::optional<Hdz> _hdz;  // (none: an analog watch's pick is _rule's)
};

}  // namespace kp
