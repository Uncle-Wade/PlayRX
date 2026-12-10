// test bench: a Session that is only a Reg
#pragma once
#include "rtlreg.h"
namespace wsdr {
class Session {
public:
  Session() : _reg(nullptr, true) {}
  Reg &reg() { return _reg; }
  libusb_device_handle *handle() const { return nullptr; }
  libusb_context *context() const { return nullptr; }
  bool superspeed() const { return true; }
private:
  Reg _reg;
};
} // namespace wsdr
