// Play League: the HDZero half of the radio, on the DSP thread: an HDZero watch's start, its banks to its decoder
// (hdz_watch.h: fpvDROID's HdzWatch, which runs kepyur's HDZero decoder, third_party/kepyur native/dsp/hdz; GPL-2.0)
// and its gain (gain_control.h, hdz_gain.h), as fpvDROID's radio_hdz.cpp does (github.com/Auburn/fpvDROID v1.0.1, 1b3fa9a).
#include "radio.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <sstream>

#include "hdz_watch.h"
#include "log.h"
#include "receiver.h"

namespace kp {

namespace {
// KP_HDZ_FILL=0: banks the stream lost are left out of an HDZero watch, as they were before placeholders stood in for
// them (HdzWatch::Setup::fill_lost): for comparing the two.
bool fill_lost_banks() {
  static const bool on = [] {
    const char *e = std::getenv("KP_HDZ_FILL");
    return !e || std::atoi(e) != 0;
  }();
  return on;
}

HdzWatch::Antennas antennas_of(int div) {
  return div == Radio::kDivCombine ? HdzWatch::Antennas::Combine
         : div == Radio::kDivBest  ? HdzWatch::Antennas::Best
                                   : HdzWatch::Antennas::Off;
}
}  // namespace

void Radio::HdzGone::operator()(HdzWatch *w) const { delete w; }

void Radio::stop_hdz() { end_hdz(); }

// A mode change: the watch before is over.
void Radio::reset_hdz() {
  end_hdz();
  _hdz_order.reset();
  std::lock_guard<std::mutex> l(_m);
  _hlevel_rms = 0;
}

// The HDZero watch that was on, if one was, is over: its decoder goes, and its threads with it. Out of the status's
// sight first (the threads take a moment to end).
void Radio::end_hdz() {
  std::unique_ptr<HdzWatch, HdzGone> over;
  {
    std::lock_guard<std::mutex> l(_m);
    over = std::move(_hdz);
  }
  _hdz_div = -1;
}

// An HDZero watch begins: always at 40 MS/s, the gain the app's (HdzGain: from 12 dB, up to 36 or the receiver's top).
// Its decoder comes with its first bank, in the band watched last; a watch in the wrong band shows it
// (HdzWatch::band) and is made again.
void Radio::begin_watch_hdz() {
  _hgain_max = _rx ? _rx->caps().gain_max : 45;
  if (_hgain_max <= 0) _hgain_max = 45;
  _gain.set_by_hand(-1);
  _gain.set_enabled(true);
  _gain.hdz_watch_started(_hgain_max);
  _app_gain = true;
  _hdz_order.reset();
  std::lock_guard<std::mutex> l(_m);
  _hgain_ref = _gain_db >= 0 ? _gain_db : 30;  // the gate's scale (AGC: as the default 30 dB)
  _hlevel_rms = 0;
  _lv_comp_db = _lv_comp_next = static_cast<float>(_hgain_ref - _gain.picked_db());
  _lv_comp_delay = 0;
}

// One bank of an HDZero watch, to its decoder: made here for the watch's first bank, and again when the antennas asked
// for, or the VTX's band, change (another front end: it locks within a frame or two).
void Radio::handle_watch_hdz(Bank &b) {
  double req;
  {
    std::lock_guard<std::mutex> l(_m);
    req = _req_hz;
  }
  if (std::fabs(b.centre_hz + b.shift_hz - req) > 1e3 || b.fs != 40e6) return;  // from before the retune
  const int div = _diversity.load();
  // what this bank is to the watch's last: banks lost between the two are stood in for (HdzWatch::bank)
  const BankOrder::Step step = _hdz_order.next(b.seq, b.gen);
  uint64_t missing = step.missing;
  if (!_hdz || _hdz->setup().shift_hz != b.shift_hz || _hdz_div != div || _hdz->setup().band != _hdz_band) {
    end_hdz();
    const HdzWatch::Antennas ant = antennas_of(div);
    KP_LOGI("radio: HDZero, carrier at %+.3f MHz of the centre %.1f MHz, %s%s", b.shift_hz / 1e6, b.centre_hz / 1e6,
            ant == HdzWatch::Antennas::Combine ? "two antennas, combined"
            : ant == HdzWatch::Antennas::Best  ? "two antennas, the better one at a time"
                                               : "one antenna",
            _hdz_band == hdz::Band::Narrow ? ", narrow band" : "");
    std::unique_ptr<HdzWatch, HdzGone> made(
        new HdzWatch(HdzWatch::Setup{b.shift_hz, ant, _hdz_band, fill_lost_banks(), _tag}, _frames, _lines, _lowlat));
    missing = 0;  // (a new decoder: this bank follows on from nothing of its own)
    _hdz_div = div;
    std::lock_guard<std::mutex> l(_m);
    _hdz = std::move(made);
  } else if (step.restarted) {
    std::string why;
    if (_rx) why = _rx->status().last_fault;
    KP_LOGW("radio: stream restarted (gen %u, %s), HDZero decoder keeps going", b.gen, why.c_str());
  }
  unpack(b, _iq);  // the spectrum (measure) and the levels for lap timing
  measure(b);
  hdz_gain(b, _hdz->bank(b.data, b.t_s, missing));
  if (const hdz::Band band = _hdz->band(); band != _hdz->setup().band) {  // the VTX is in the other band: made again
    KP_LOGI("radio: HDZero in the %s band", hdz::band_name(band));
    _hdz_band = band;
  }
}

// A bank of the HDZero watch and its level sums: the gain follows the level, a stretch of the banks the chip took at
// the gain in use at a time (GainControl::hdz_bank, hdz_gain.h).
void Radio::hdz_gain(const Bank &b, const HdzLevel::Looked &l) {
  const bool moved = _gain.hdz_bank({b.fs, b.shift_hz, b.gain_db, b.gen}, l);
  {
    std::lock_guard<std::mutex> lk(_m);
    _hlevel_rms = _gain.hdz_read();
  }
  if (moved) write_watch_gain("HDZero");
}

bool Radio::hdz_picture() {
  if (!_hdz) return false;
  return _hdz->status().picture();
}

// The status's watch part while watching HDZero (under _m): the keys the analog watch has, for the UI, and HDZero's own.
void Radio::status_hdz(std::ostream &o) {
  const HdzWatch::Status s = _hdz ? _hdz->status() : HdzWatch::Status{};
  const auto num = [](double v) { return std::isfinite(v) ? v : 0.0; };
  const auto yes = [](bool v) { return v ? "true" : "false"; };
  const bool pic = s.picture();
  // the shape the goggles would show it at: the app's Auto picture shape goes by it, as by an analog camera's signal
  const int wide = !pic || !s.aspect ? -1 : std::string(s.aspect) == "16:9" ? 1 : 0;
  o << ",\"video\":{\"locked\":" << yes(pic) << ",\"lock\":" << (pic ? 1 : 0) << ",\"std\":\"HDZero" << (pic || s.undecoded ? std::string(" ") + s.mode_name() : "")
    << (s.undecoded ? " (not decoded)" : "") << "\",\"fps\":"
    << num(s.fps) << ",\"acquisitions\":0,\"losses\":0,\"rephases\":0,\"clicks_repaired\":0,\"lines_kept\":0"
    << ",\"colour\":true,\"hdz\":true,\"wide\":" << wide << ",\"sync\":" << yes(s.fe.locked)
    << ",\"carrier_hz\":" << num(s.fe.carrier_hz) << ",\"clock_ppm\":" << num(s.fe.clock_ppm)
    << ",\"evm_db\":" << num(s.fe.evm_db) << ",\"frames\":" << s.fe.frames << ",\"dropped\":" << s.fe.dropped
    << ",\"held\":" << s.fe.held << ",\"hdz_mode\":\"" << s.mode_name() << "\",\"decoded\":" << yes(!s.undecoded)
    << ",\"aspect\":\"" << (s.aspect ? s.aspect : "") << "\",\"frame_age_ms\":" << s.frame_age_ms << "}";
  const int div = s.antennas == HdzWatch::Antennas::Combine ? kDivCombine
                  : s.antennas == HdzWatch::Antennas::Best  ? kDivBest
                                                            : kDivOff;
  o << ",\"antennas\":{\"diversity\":" << div << ",\"fallback\":0,\"lag\":0,\"lag_measured\":false,\"active\":"
    << std::max(0, s.active) << ",\"switches\":" << s.switches << ",\"snr_a\":" << num(s.snr_db[0])
    << ",\"snr_b\":" << num(s.snr_db[1]) << ",\"snr_c\":0,\"b_share\":0,\"a_fade\":0,\"rescued\":0,\"coherence\":0}";
  o << ",\"hdz\":{\"fe_load\":" << num(s.load_fe) << ",\"eq_load\":" << num(s.load_eq) << ",\"decode_load\":"
    << num(s.load_decode) << ",\"resample_b\":" << num(s.load_b) << ",\"fe_dropped\":" << s.dropped_fe
    << ",\"eq_dropped\":" << s.dropped_eq << ",\"decode_dropped\":" << s.dropped_decode << ",\"filled\":" << s.filled
    << ",\"band\":" << hdz::msps(s.band) << ",\"gain_db\":" << _hgain_status << ",\"level\":" << num(_hlevel_rms)
    << ",\"level_a\":" << num(s.level_a) << ",\"level_b\":" << num(s.level_b) << ",\"link_packets\":" << s.link_packets
    << ",\"link_bad\":" << s.link_bad << ",\"fc\":\"" << s.fc << "\",\"vtx_temp\":" << s.vtx_temp << "}";
}

// The status line every 5 s while watching HDZero (under _m).
void Radio::log_hdz_status() {
  const HdzWatch::Status s = _hdz ? _hdz->status() : HdzWatch::Status{};
  KP_LOGI("status: watch %.1f MHz HDZero %s%s, antennas %s%s, cpu dsp %.0f%% front end %.0f%% equalize %.0f%% decode "
          "%.0f%% antenna b %.0f%%, dropped usb %llu front end %llu equalize %llu decode %llu, lost banks stood in for "
          "%llu, restarts %llu, %s carrier %.0f Hz clock %.1f ppm evm %.1f dB snr a %.1f b %.1f dB, fps %.0f, gain %.0f "
          "dB level %.0f (a %.0f b %.0f), link packets %llu bad %llu",
          _watch_hz / 1e6, s.mode_name(), s.undecoded ? " (not decoded)" : "",
          s.antennas == HdzWatch::Antennas::Combine ? "combined" : s.antennas == HdzWatch::Antennas::Best ? "best" : "A",
          s.active < 0 ? "" : s.active ? " (on B)" : " (on A)", _load * 100, s.load_fe * 100, s.load_eq * 100,
          s.load_decode * 100, s.load_b * 100, (unsigned long long)_dropped.load(), (unsigned long long)s.dropped_fe,
          (unsigned long long)s.dropped_eq, (unsigned long long)s.dropped_decode, (unsigned long long)s.filled,
          (unsigned long long)(_rx ? _rx->status().restarts : 0), s.fe.locked ? "locked" : "searching",
          s.fe.carrier_hz, s.fe.clock_ppm, s.fe.evm_db, s.snr_db[0], s.snr_db[1], s.fps, _hgain_status, _hlevel_rms,
          s.level_a, s.level_b, (unsigned long long)s.link_packets, (unsigned long long)s.link_bad);
}

}  // namespace kp
