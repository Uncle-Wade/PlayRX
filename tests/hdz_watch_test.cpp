// Play RX's HDZero watch (src/radio/hdz_watch.h: fpvDROID's HdzWatch, changed) fed kepyur's synthetic HDZero
// transmitter (third_party/kepyur native/tools/hdz_tx.h) as the adapter's banks, after fpvDROID's
// native/tests/hdz_watch_tests.cpp (github.com/Auburn/fpvDROID v1.0.1, 1b3fa9a, GPL-2.0): pictures on one antenna, both
// combined and the better one; banks lost on the way stood in for; a VTX in the narrow band found; low latency's lines;
// the OSD drawn with the goggles' font. ctest -L playrx. -v: the numbers.
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <thread>
#include <vector>

#include "hdz_tx.h"
#include "hdz_watch.h"
#include "osd_draw.h"
#include "stream88xx.h"

using namespace kp;

static int g_checks = 0, g_failed = 0;
static bool g_verbose = false;
#define CHECK(c)                                                                  \
  do {                                                                            \
    g_checks++;                                                                   \
    if (!(c)) {                                                                   \
      g_failed++;                                                                 \
      std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c);  \
    }                                                                             \
  } while (0)

constexpr size_t kBank = wsdr::Stream8822b::kBankSamples;
constexpr double kOffsetHz = 1e6;
using Banks = std::vector<std::vector<uint8_t>>;

// The transmitter on both antennas (B at 0.8 of A) as the adapter's banks: path A's 12-bit I and Q in the low 24 bits,
// path B's in the next 24.
static Banks banks_of_the_vtx(const hdz::Mode &mode, double seconds) {
  hdztx::Options o;
  o.mode = &mode;
  o.offset_hz = kOffsetHz;
  o.snr_db = 30;
  o.b_gain = 0.8;
  hdztx::Transmitter tx(o);
  std::vector<int16_t> a(2 * kBank), b(2 * kBank);
  Banks out;
  const auto field = [](int16_t v) { return static_cast<uint64_t>(v / 16) & 0xFFF; };
  for (size_t done = 0; done < static_cast<size_t>(seconds * hdztx::kFs); done += kBank) {
    tx.next(a.data(), b.data(), kBank);
    std::vector<uint8_t> bank(8 * kBank);
    for (size_t i = 0; i < kBank; i++) {
      const uint64_t w = field(a[2 * i]) | field(a[2 * i + 1]) << 12 | field(b[2 * i]) << 24 | field(b[2 * i + 1]) << 36;
      std::memcpy(bank.data() + 8 * i, &w, 8);
    }
    out.push_back(std::move(bank));
  }
  return out;
}

// The banks into a watch at the adapter's pace, waiting while it is behind (so that a slow test computer loses none to
// a full queue). left_out: banks lost on the way, the bank after them told how many (as the radio's BankOrder does).
// Returns the level readings' last (the gain's stretch, HdzLevel).
static double play(HdzWatch &watch, const Banks &banks, const std::function<bool(size_t)> &left_out = nullptr) {
  using Clock = std::chrono::steady_clock;
  HdzLevel level;
  double last = 0;
  const auto t0 = Clock::now();
  Clock::duration waited{};
  uint64_t missing = 0;
  for (size_t n = 0; n < banks.size(); n++) {
    std::this_thread::sleep_until(t0 + waited + std::chrono::duration<double>(double(n) * kBank / hdztx::kFs));
    const auto tw = Clock::now();
    for (;;) {
      const HdzWatch::Queued q = watch.queued();
      if ((q.blocks < 64 && q.batches < 64 && q.frames == 0) || Clock::now() - tw > std::chrono::seconds(2)) break;
      std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    waited += Clock::now() - tw;
    if (left_out && left_out(n)) {
      missing++;
      continue;
    }
    const double now = std::chrono::duration<double>(Clock::now().time_since_epoch()).count();
    level.add(watch.bank(banks[n], now, missing));
    missing = 0;
    if (const auto r = level.stretch(40e6)) last = r->rms();
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(150));  // what is still on its way through the threads
  return last;
}

// The test card's first bar (75 % grey) at row 100, column 60 of a whole picture of the mode's size
static bool card(const Frame &f, const hdz::Mode &m) {
  return f.width == m.w && f.height == m.h && std::abs(f.data[(100 * m.w + 60) * 4] - 191) <= 8;
}

static void pictures(HdzWatch::Antennas ant, const char *name) {
  constexpr double kPlay = 0.4;
  const hdz::Mode &m = hdz::k720p60;
  const Banks banks = banks_of_the_vtx(m, kPlay);
  std::atomic<bool> lowlat{false};
  std::atomic<int> frames{0}, wrong{0};
  HdzWatch::Status st;
  double level;
  {
    HdzWatch watch({kOffsetHz, ant, hdz::Band::Wide, true, "test"}, [&](const Frame &f) {
      frames++;
      if (!card(f, m)) wrong++;
    }, nullptr, lowlat);
    level = play(watch, banks);
    st = watch.status();
  }
  const int sent = static_cast<int>(kPlay * m.fps());
  if (g_verbose)
    std::printf("%s: %d pictures of %d (%d not the card), level %.0f, %s %s, snr %.1f / %.1f dB, active %d, dropped "
                "%llu %llu %llu\n", name, frames.load(), sent, wrong.load(), level, st.fe.locked ? "locked" : "unlocked",
                st.mode_name(), st.snr_db[0], st.snr_db[1], st.active, (unsigned long long)st.dropped_fe,
                (unsigned long long)st.dropped_eq, (unsigned long long)st.dropped_decode);
  CHECK(frames >= sent - 6);  // (the lock, and the first frames that settle the mode)
  CHECK(wrong == 0);
  CHECK(level > 120 && level < 180);  // the transmitter's 150, the stronger antenna's
  CHECK(st.fe.mode == &m && std::string(st.mode_name()) == "720p60" && !st.undecoded);
  CHECK(st.antennas == ant);
  CHECK(st.active == (ant == HdzWatch::Antennas::Best ? 0 : -1));  // A is the stronger
  if (st.fe.locked) {
    CHECK(st.snr_db[0] > 20);
    CHECK(ant == HdzWatch::Antennas::Off ? st.snr_db[1] == 0 : st.snr_db[1] > 15);
  }
}

// A bank in every 37 lost from the first 0.1 s on, about two a frame: stood in for, every picture after the lock comes,
// the test card each time; left out (Setup::fill_lost false, Play RX before), each costs the frame under way.
static void through_lost_banks() {
  constexpr double kPlay = 0.5;
  const hdz::Mode &m = hdz::k720p60;
  const Banks banks = banks_of_the_vtx(m, kPlay);
  const auto left_out = [](size_t seq) { return seq * kBank > 0.1 * hdztx::kFs && seq % 37 == 17; };
  int got[2] = {}, wrong = 0;
  uint64_t filled = 0;
  std::atomic<bool> lowlat{false};
  for (int fill = 1; fill >= 0; fill--) {
    std::atomic<int> frames{0}, bad{0};
    {
      HdzWatch watch({kOffsetHz, HdzWatch::Antennas::Off, hdz::Band::Wide, fill == 1, "test"}, [&](const Frame &f) {
        frames++;
        if (!card(f, m)) bad++;
      }, nullptr, lowlat);
      play(watch, banks, left_out);
      if (fill) filled = watch.status().filled;
    }
    got[fill] = frames, wrong += fill ? bad.load() : 0;
  }
  const int sent = static_cast<int>(kPlay * m.fps());
  if (g_verbose)
    std::printf("a bank in 37 lost: %d pictures of %d stood in for (%llu banks, %d not the card), %d left out\n", got[1],
                sent, (unsigned long long)filled, wrong, got[0]);
  CHECK(got[1] >= sent - 6);
  CHECK(got[1] >= got[0] + sent / 4);
  CHECK(wrong == 0);
  CHECK(filled > 0);
}

// A VTX in 540p60 (the narrow band) watched as the wide band: the watch never locks, and says the band its samples show
// (the radio then makes it again); watched as the narrow band, its pictures.
static void the_narrow_band() {
  const hdz::Mode &m = hdz::k540p60;
  const Banks banks = banks_of_the_vtx(m, 0.6);
  std::atomic<bool> lowlat{false};
  hdz::Band seen;
  {
    HdzWatch watch({kOffsetHz, HdzWatch::Antennas::Off, hdz::Band::Wide, true, "test"}, nullptr, nullptr, lowlat);
    play(watch, banks);
    seen = watch.band();
  }
  std::atomic<int> frames{0}, wrong{0};
  {
    HdzWatch watch({kOffsetHz, HdzWatch::Antennas::Off, hdz::Band::Narrow, true, "test"}, [&](const Frame &f) {
      frames++;
      if (!card(f, m)) wrong++;
    }, nullptr, lowlat);
    play(watch, banks);
  }
  const int sent = static_cast<int>(0.6 * m.fps());
  if (g_verbose)
    std::printf("540p60: band seen %s, %d pictures of %d (%d not the card) in the narrow band\n", hdz::band_name(seen),
                frames.load(), sent, wrong.load());
  CHECK(seen == hdz::Band::Narrow);
  CHECK(frames >= sent - 6);
  CHECK(wrong == 0);
}

// Low latency: every line of each picture to the LineSink (two fields of half the lines), the whole picture still to
// the FrameSink.
static void low_latency_lines() {
  const hdz::Mode &m = hdz::k720p60;
  const Banks banks = banks_of_the_vtx(m, 0.3);
  std::atomic<bool> lowlat{true};
  std::atomic<int> frames{0};
  std::atomic<long> lines{0}, odd{0};
  {
    HdzWatch watch({kOffsetHz, HdzWatch::Antennas::Off, hdz::Band::Wide, true, "test"},
                   [&](const Frame &) { frames++; },
                   [&](const Line &l) {
                     lines++;
                     if (l.width != m.w || l.active != m.h / 2 || l.row < 0 || l.row >= m.h / 2 || l.t_s <= 0) odd++;
                   },
                   lowlat);
    play(watch, banks);
  }
  if (g_verbose) std::printf("low latency: %d pictures, %ld lines (%ld odd)\n", frames.load(), lines.load(), odd.load());
  CHECK(frames > 0);
  CHECK(lines >= long(frames) * m.h);  // (strips of a frame begun before the first whole one too)
  CHECK(odd == 0);
}

// The OSD: with the goggles' font, a character's cell drawn where the goggles have it and nothing else touched;
// without a font, nothing.
static void the_osd(const char *font) {
  OsdPainter p;
  hdz::Osd osd;
  osd.cols = 50, osd.rows = 18;
  osd.cell[2][10] = 'A';
  const int w = 960, h = 720;
  std::vector<uint8_t> pic(size_t(w) * h * 4, 0x40), before = pic;
  p.draw(osd, pic.data(), w, h, 0, h);
  CHECK(pic == before);  // no font
  const bool loaded = p.load_bmp(font);
  CHECK(loaded && p.has_font());
  if (!loaded) return;
  p.draw(osd, pic.data(), w, h, 0, h);
  // the cell: x from (20 + 10 x 24) x 0.75, y from 40 + 2 x 36, 18 x 36 px
  const int x0 = int((20 + 10 * 24) * 0.75f), y0 = 40 + 2 * 36;
  int changed = 0, outside = 0;
  for (int y = 0; y < h; y++)
    for (int x = 0; x < w; x++) {
      const bool diff = std::memcmp(&pic[(size_t(y) * w + x) * 4], &before[(size_t(y) * w + x) * 4], 4) != 0;
      const bool in = x >= x0 && x < x0 + 18 && y >= y0 && y < y0 + 36;
      changed += diff && in, outside += diff && !in;
    }
  if (g_verbose) std::printf("osd: %d pixels of the cell drawn, %d outside it\n", changed, outside);
  CHECK(changed > 30);
  CHECK(outside == 0);
}

int main(int argc, char **argv) {
  const char *font = nullptr;
  for (int i = 1; i < argc; i++) {
    if (std::string(argv[i]) == "-v") g_verbose = true;
    else font = argv[i];
  }
  pictures(HdzWatch::Antennas::Off, "one antenna");
  pictures(HdzWatch::Antennas::Combine, "combined");
  pictures(HdzWatch::Antennas::Best, "best");
  through_lost_banks();
  the_narrow_band();
  low_latency_lines();
  if (font) the_osd(font);
  std::printf("hdz_watch_test: %d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
