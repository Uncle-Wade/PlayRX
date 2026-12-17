// The HDZero half of the radio in a build without HDZero (cmake -DPLAYRX_HDZERO=OFF), in place of radio_hdz.cpp: the app
// never asks for an HDZero watch then (kHasHdzero in main.cpp), so there is nothing to do here.
#include "radio.h"

namespace kp {

void Radio::start_hdz() {}
void Radio::stop_hdz() {}
void Radio::reset_hdz() {}
void Radio::begin_watch_hdz() {}
void Radio::hdz_gain(const Bank &) {}
void Radio::handle_watch_hdz(Bank &) {}
void Radio::hdz_frontend_loop() {}
void Radio::hdz_equalize_loop() {}
void Radio::status_hdz(std::ostream &) {}

}  // namespace kp
