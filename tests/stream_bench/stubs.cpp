// Test bench for the 8812BU stream (see run.sh): the chip's side, faked.
// test bench: the chip's registers and the host-side helpers, faked
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include "c2h88xx.h"
#include "cpu88xx.h"
#include "la88xx.h"
#include "rtlreg.h"
#include "bulkin88xx.h"
#ifdef OLD
#define UCODE(c)
#else
#define UCODE(c) , c
#endif
namespace fake {
std::deque<Pkt> queue;
void (*refill)() = nullptr;
unsigned starts = 0;
std::map<uint16_t, uint32_t> regs;
// a control transfer fails with this libusb code when it returns non-zero (addr, write?)
std::function<int(uint16_t, bool)> ctrl_fail;
unsigned ctrl_calls = 0;
}
namespace wsdr {
std::string hex32(uint32_t v) { char b[16]; std::snprintf(b, sizeof b, "0x%08x", v); return b; }
Reg::Reg(libusb_device_handle *h, bool ss) : _h(h), _cap(ss ? 504 : 4096) {}
uint32_t Reg::rd(uint16_t a, int) {
  fake::ctrl_calls++;
  if (fake::ctrl_fail) if (int c = fake::ctrl_fail(a, false)) throw UsbError(std::string("read failed: ") + libusb_error_name(c) UCODE(c));
  if (a == 0x07C0) return 0xCB;
  if (a >= 0x8800 && a < 0x8900) return a - 0x8800;  // the IGI table
  auto it = fake::regs.find(a);
  return it == fake::regs.end() ? 0 : it->second;
}
void Reg::wr(uint16_t a, uint32_t v, int) {
  fake::ctrl_calls++;
  if (fake::ctrl_fail) if (int c = fake::ctrl_fail(a, true)) throw UsbError(std::string("write failed: ") + libusb_error_name(c) UCODE(c));
  fake::regs[a] = v;
}
void Reg::block_read(uint16_t, void *b, size_t n) { std::memset(b, 0, n); }
void Reg::block_write(uint16_t, const void *, size_t) {}
void Reg::sram_read(uint32_t, void *b, size_t n) { std::memset(b, 0, n); }
void Reg::sram_write(uint32_t, const void *, size_t) {}
void Reg::ddma(uint32_t, uint32_t, uint32_t, unsigned) {}
bool Reg::alive() { return true; }
void La8822b::snapshot() {}
void La8822b::configure(const LaRingCfg &) {}
void La8822b::restore() {}
void Cpu8822b::halt() {}
void Cpu8822b::load(const uint8_t *, size_t) {}
void Cpu8822b::start() {}
void Cpu8822b::dmem_write(uint32_t, const void *, size_t) {}
void Cpu8822b::dmem_read(uint32_t, void *b, size_t n) { std::memset(b, 0, n); }
C2hRxPath::C2hRxPath(Reg &r) : _r(r) {}
C2hRxPath::~C2hRxPath() {}
void C2hRxPath::apply(bool, bool) {}
void C2hRxPath::restore() {}
uint32_t c2h_request(uint32_t a) { return a; }
} // namespace wsdr
