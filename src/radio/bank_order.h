// Play RX: fpvDROID's native/radio/bank_order.h (github.com/Auburn/fpvDROID v1.0.1, 1b3fa9a, GPL-2.0; Jordan Peck), unchanged.
// fpvDROID radio: whether a bank of the stream follows on from the one taken before it.
#pragma once
#include <cstdint>

namespace kp {

// The stream numbers its banks within a run (wsdr::BankMeta: seq) and counts its runs (gen): a restart begins the
// numbers again, and banks lost on the way (the chip's own skips, a full queue) leave a hole in them. What each bank
// taken is to the one taken before it, for whoever must not join samples across a break: a watch's decoder, a scan
// step's capture, the stream test's count.
class BankOrder {
public:
  struct Step {
    bool restarted;    // another run of the stream than the bank before, or no bank before
    uint64_t missing;  // banks of its run lost between the two (0 with restarted; a number that went back: very many)
    bool follows() const { return !restarted && missing == 0; }
  };
  // The bank numbered seq of run gen is taken: what it is to the one before.
  Step next(uint64_t seq, uint32_t gen) {
    const Step s = !_any || gen != _gen ? Step{true, 0} : Step{false, seq - _seq - 1};
    _any = true, _seq = seq, _gen = gen;
    return s;
  }
  // No bank before the next one: it begins anew.
  void reset() { _any = false; }

private:
  bool _any = false;
  uint64_t _seq = 0;
  uint32_t _gen = 0;
};

}  // namespace kp
