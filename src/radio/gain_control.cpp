// Play RX: fpvDROID's native/radio/gain_control.cpp (github.com/Auburn/fpvDROID v1.0.1, 1b3fa9a, GPL-2.0; Jordan Peck), unchanged.
#include "gain_control.h"

namespace kp {

void GainControl::watch_started(double hz) {
  _hdz.reset();
  if (std::fabs(hz - _hz) <= kSameCarrierHz) {
    changed();  // the rung stays; the reading starts over with the new stream
    return;
  }
  _rule = AnalogGain();
  _level = LevelReading();
  _size = 0;
  _hz = hz;
}

GainControl::Setting GainControl::for_tune(bool watching) {
  const double hand = _hand_db.load();
  Setting s;
  s.chip = hand < 0 && !_enabled.load();
  s.db = hand >= 0 ? hand : watching ? picked_db() : kScan;
  _asked_db = s.db;
  return s;
}

// Held at kTop from the bank whose stream is of kHoldFs with the carrier kHoldHz or more off its 0 Hz; a change either
// way starts the reading over.
void GainControl::hold_for(double fs, double shift_hz) {
  const bool held = fs >= kHoldFs && std::fabs(shift_hz) >= kHoldHz;
  if (held == _held) return;
  _held = held;
  changed();
}

bool GainControl::watch(const BankSeen &s, const LevelReading::Looked &a, const LevelReading::Looked *b,
                        int64_t t_ms) {
  _bank_db = _stamps.of(s.stamp, s.gen, asked_db());
  hold_for(s.fs, s.shift_hz);
  const bool ours = this->ours();
  // held: kTop at once, from whatever rung the carrier had
  if (_held && ours && _rule.to_top()) {
    changed();
    return true;
  }
  // while the gain is the app's, only banks the chip took at its pick
  if (ours && !at(_rule.db())) return false;
  _level.add(a, b, t_ms);
  // the glance: a collapse of the stream answered without waiting for the reading to end
  if (const std::optional<float> g = _level.glance(t_ms); g && ours && _rule.glanced(*g, t_ms)) {
    _size = *g;
    changed();
    return true;
  }
  const std::optional<LevelReading::Reading> r = _level.reading(t_ms);
  if (!r) return false;
  _size = r->size;
  if (!ours || _held) {  // by hand, the chip's own, or held at kTop: read, never moved
    _rule.forget();
    return false;
  }
  if (!_rule.read(r->size, r->len, t_ms)) return false;
  changed();
  return true;
}

bool GainControl::hdz_bank(const BankSeen &s, const HdzLevel::Looked &l) {
  _bank_db = _stamps.of(s.stamp, s.gen, asked_db());
  if (!_hdz) return false;
  Hdz &h = *_hdz;
  // by hand or the chip's own: never moved, and the stretch starts again with the next bank that is the app's
  if (!ours()) {
    h.level.restart();
    return false;
  }
  // only banks the chip took at the pick
  if (!at(h.pick.gain())) return false;
  h.level.add(l);
  const std::optional<HdzLevel::Read> r = h.level.stretch(s.fs);
  if (!r) return false;
  h.read = r->rms();
  const double before = h.pick.gain();
  return h.pick.update(h.read) != before;  // (a change ends a stretch: the next begins with the new gain's banks)
}

// The pick has changed, or the stream is a new one: what was read goes.
void GainControl::changed() {
  _rule.forget();
  _level.restart();
}

}  // namespace kp
