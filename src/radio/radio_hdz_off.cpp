// The HDZero half of the radio in a build without HDZero (cmake -DPLAYRX_HDZERO=OFF), in place of radio_hdz.cpp: the app
// never asks for an HDZero watch then (kHasHdzero in main.cpp), so there is nothing to do here.
#include "radio.h"

namespace kp {

void Radio::HdzGone::operator()(HdzWatch *) const {}  // (never made)
void Radio::stop_hdz() {}
void Radio::reset_hdz() {}
void Radio::end_hdz() {}
void Radio::begin_watch_hdz() {}
void Radio::hdz_gain(const Bank &, const HdzLevel::Looked &) {}
void Radio::handle_watch_hdz(Bank &) {}
void Radio::status_hdz(std::ostream &) {}
bool Radio::hdz_picture() { return false; }
void Radio::log_hdz_status() {}

}  // namespace kp
