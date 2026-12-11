// Test bench for Play RX's 8812BU stream (wifi-sdr src/stream88xx.cpp with Play RX's patches): the real bank loop,
// fed by a fake chip whose banks can be made late, short, overwritten, trailer-less or skipped, and whose control
// transfers can be refused or time out. Each case checks how many banks reach the caller and whether the run ends.
#include <atomic>
#include <cstdio>
#include <cstring>
#include <functional>
#include <set>
#include <initializer_list>
#include <string>
#include "stream88xx.h"
#include "bulkin88xx.h"

namespace fake {
extern std::function<int(uint16_t, bool)> ctrl_fail;
}
using namespace wsdr;

namespace {
constexpr size_t kChunk = Stream8822b::kChunk, kPayload = Stream8822b::kTrailerPayload;

// What the fake chip does to one bank
struct Fault {
  bool late = false;          // ships 6 ms late (a host pause): "part 0 started ... after due"
  bool lost_trailer = false;  // the trailer never comes: the next bank's packets follow its 4th data part
  bool lost_whole = false;    // the bank's packets never come at all (with the trailer before it lost)
  bool short_early = false;   // the trailer after 3 data parts (a8.00.80.80: bit 7 of byte 2 set)
  int overwrite = -1;         // this data part's descriptor overwritten by the ADC (00 .. 10)
  int chip_skip = 0;          // the chip skipped this many banks before this one (seq jump, counted)
  bool stale_taken = false;   // the parts' stamps never written (Wade's 8812BU)
};

std::function<Fault(uint32_t)> g_fault;
int g_rate_sel = 1; // 1: 40 MS/s, 2: 20 MS/s (the bench runs every case at both)
uint32_t g_seq = 0, g_skipped = 0, g_total = 0;
std::atomic<bool> g_stop{false};

std::vector<uint8_t> desc(size_t payload) {
  std::vector<uint8_t> d(24, 0);
  d[0] = payload & 0xFF;
  d[1] = (payload >> 8) & 0x3F;
  d[3] = 0x80;
  d[11] = 0x10;
  return d;
}

fake::Pkt data_pkt(uint32_t seq, int part, bool overwritten) {
  fake::Pkt p;
  p.b = desc(kChunk);
  if (overwritten)
    std::fill(p.b.begin(), p.b.begin() + 11, 0);
  p.b.resize(24 + kChunk);
  for (size_t i = 24; i < p.b.size(); i++)
    p.b[i] = static_cast<uint8_t>((seq * 7 + part * 13 + i) & 0xFF);
  return p;
}

fake::Pkt trailer_pkt(uint32_t seq, const Fault &f, bool early_bit) {
  fake::Pkt p;
  p.b = desc(kPayload);
  if (early_bit)
    p.b[2] |= 0x80;
  p.b.resize(24 + kPayload);
  TrailerStamps ts{};
  const uint32_t period5 = 512u << g_rate_sel; // a bank's period in 5 MHz ticks
  ts.seq = seq;
  ts.target5 = 5000000u + seq * period5;
  ts.start5 = ts.target5 + (f.late ? 30000 : 2);
  ts.end5 = ts.start5 + 805;
  for (int k = 0; k < 4; k++)
    ts.taken5[k] = f.stale_taken ? 0x80000000u : ts.start5 + static_cast<uint32_t>(200 * (k + 1));
  ts.skipped = g_skipped;
  std::memcpy(p.b.data() + 24 + Stream8822b::kPrefix, &ts, sizeof ts);
  return p;
}

// Queue the next bank (or stop when all are sent)
void refill() {
  if (g_seq >= g_total) {
    g_stop = true;
    return;
  }
  Fault f = g_fault ? g_fault(g_seq) : Fault{};
  if (f.chip_skip) {
    g_seq += static_cast<uint32_t>(f.chip_skip);
    g_skipped += static_cast<uint32_t>(f.chip_skip);
  }
  const uint32_t seq = g_seq++;
  if (f.lost_whole)
    return;
  const int parts = f.short_early ? 3 : 4;
  for (int k = 0; k < parts; k++)
    fake::queue.push_back(data_pkt(seq, k, k == f.overwrite));
  if (!f.lost_trailer)
    fake::queue.push_back(trailer_pkt(seq, f, f.short_early));
}

struct Result {
  uint64_t delivered = 0;
  std::string error;
  unsigned mid_drops = 0, gain_retries = 0;
};

Result run(uint32_t banks, std::function<Fault(uint32_t)> fault, int live_igi = -1,
           std::function<int(uint16_t, bool)> ctrl = nullptr) {
  fake::queue.clear();
  fake::refill = refill;
  fake::ctrl_fail = ctrl;
  g_fault = fault;
  g_seq = g_skipped = 0;
  g_total = banks;
  g_stop = false;
  Session s;
  StreamCfg c;
  c.la.rate_sel = g_rate_sel;
  c.la.igi = 40;
  c.depth = 768;
  std::atomic<int> igi{live_igi};
  std::atomic<uint32_t> retries{0};
  if (live_igi >= 0)
    c.live_igi = &igi;
  c.gain_retries = &retries;
  Result r;
  StreamStats st = Stream8822b(s, c).run([&](const uint8_t *, const BankInfo &) { r.delivered++; return true; }, &g_stop);
  r.error = st.error;
  r.mid_drops = st.mid_drops;
  r.gain_retries = retries.load();
  return r;
}

int g_fails = 0;
void check(const char *name, bool ok, const Result &r) {
  std::printf("%-58s %s  (delivered %llu, dropped %u, gain retries %u%s%s)\n", name, ok ? "ok  " : "FAIL",
              static_cast<unsigned long long>(r.delivered), r.mid_drops, r.gain_retries,
              r.error.empty() ? "" : ", ended: ", r.error.c_str());
  if (!ok)
    g_fails++;
}
} // namespace

int run_all() {
  const uint32_t N = 6000; // ~1.2 s at 40 MS/s, ~2.5 s at 20
  Result r;

  r = run(N, nullptr);
  check("clean stream", r.error.empty() && r.delivered == N, r);

  r = run(N, [](uint32_t) { Fault f; f.stale_taken = true; return f; });
  check("parts' stamps never written (0012)", r.error.empty() && r.delivered == N, r);

  r = run(N, [](uint32_t s) { Fault f; f.late = s >= 1000 && s < 1120; return f; });
  check("a host pause: 120 late banks in a row (0013; 24 ms at 40 MS/s, 49 at 20)", r.error.empty() && r.delivered == N - 120, r);

  r = run(N, [](uint32_t s) { Fault f; f.late = s >= 100 && s % 40 < 6; return f; });
  check("6 late banks in every 40, all run long (0013)", r.error.empty() && r.mid_drops > 0, r);

  r = run(N, [](uint32_t s) { Fault f; f.late = s >= 1000 && s < 1800; return f; });
  check("800 late banks in a row: past a quarter of 0.5 s, ends", !r.error.empty(), r);

  r = run(N, [](uint32_t s) { Fault f; f.lost_trailer = s > 10 && s % 500 == 0; return f; });
  check("one trailer lost in 500 (0014)", r.error.empty() && r.delivered >= N - 2 * (N / 500), r);

  r = run(N, [](uint32_t s) { Fault f; f.lost_trailer = s == 2000; f.lost_whole = s == 2001; return f; });
  check("a trailer and the whole next bank lost (0014)", r.error.empty() && r.delivered >= N - 4, r);

  r = run(N, [](uint32_t s) { Fault f; f.lost_trailer = s == 2; return f; });
  check("a trailer lost at the start of the run (0014)", r.error.empty() && r.delivered >= N - 3, r);

  r = run(N, [](uint32_t s) { Fault f; f.short_early = s % 700 == 300; return f; });
  check("trailer a part early, byte 2 bit 7 set (0010)", r.error.empty() && r.delivered == N - (N - 300 + 699) / 700, r);

  r = run(N, [](uint32_t s) { Fault f; f.overwrite = s % 300 == 150 ? static_cast<int>(s % 4) : -1; return f; });
  check("a data part's descriptor overwritten now and then", r.error.empty() && r.delivered == N - N / 300, r);

  r = run(N, [](uint32_t s) { Fault f; f.chip_skip = s == 3000 ? 3 : 0; return f; });
  check("the chip skips 3 banks it was too late for", r.error.empty() && r.delivered == N - 3, r);

  r = run(N, [](uint32_t s) { Fault f; f.lost_trailer = s >= 1000 && s < 3000; return f; });
  check("every trailer lost for 2000 banks: ends", !r.error.empty(), r);

  // live gain: 30 dB pinned at the start (igi 40), then asked for another; transfers to the IGI registers fail
  int pipes = 5;
  r = run(N, nullptr, 50, [&](uint16_t a, bool w) { return w && (a == 0x0C50 || a == 0x0E50) && pipes-- > 0 ? LIBUSB_ERROR_PIPE : 0; });
  check("live gain: 5 transfers refused (PIPE), sent again (0016)", r.error.empty() && r.gain_retries == 5 && r.delivered == N, r);

  bool once = true;
  r = run(N, nullptr, 50, [&](uint16_t a, bool w) {
    if (w && a == 0x0C50 && once) { once = false; return static_cast<int>(LIBUSB_ERROR_TIMEOUT); }
    return 0;
  });
  check("live gain: a timeout ends the run, no 16 retries (0016)", !r.error.empty() && r.gain_retries == 0, r);

  return 0;
}

int main() {
  for (int rs : {1, 2}) {
    g_rate_sel = rs;
    std::printf("=== %d MS/s\n", 80 >> rs);
    run_all();
  }
  std::printf("\n%s: %d failed\n", g_fails ? "FAILED" : "all passed", g_fails);
  return g_fails ? 1 : 0;
}
