// test bench: an InOrderReader that hands out the fake chip's packets (fakechip.h)
#pragma once
#include <libusb.h>
#include <cstdint>
#include <deque>
#include <vector>
namespace fake {
struct Pkt { std::vector<uint8_t> b; int status = 0; };
extern std::deque<Pkt> queue;   // what the chip sends from now on
extern void (*refill)();        // called when the queue runs dry (makes more banks), may leave it empty
extern unsigned starts;         // InOrderReader::start() calls (stream starts)
}
namespace wsdr {
class InOrderReader {
public:
  InOrderReader(libusb_device_handle *, libusb_context *, int depth, int = 16384) : _depth(depth) {}
  void start() { fake::starts++; }
  void drain(unsigned) {}
  size_t ready() { return fake::queue.size(); }
  size_t depth() const { return _depth; }
  void stop() {}
  struct Done { const uint8_t *data; int len; int status; };
  bool next(Done &d, unsigned) {
    if (fake::queue.empty() && fake::refill) fake::refill();
    if (fake::queue.empty()) return false;
    _cur = fake::queue.front();
    fake::queue.pop_front();
    d = {_cur.b.data(), static_cast<int>(_cur.b.size()), _cur.status};
    return true;
  }
  void release() {}
private:
  fake::Pkt _cur;
  size_t _depth;
};
} // namespace wsdr
