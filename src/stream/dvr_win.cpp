// DVR on Windows: see dvr.h. Media Foundation's Sink Writer: BGRX pictures in, H.264 in (fragmented) MP4 out.
#include "dvr.h"

#include <windows.h>
#include <codecapi.h>
#include <strmif.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <objbase.h>
#include <shlobj.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <ctime>
#include <filesystem>
#include <numeric>
#include <sstream>

#include "log.h"
#include "perf.h"

namespace arx {
namespace {
using clk = std::chrono::steady_clock;
namespace fs = std::filesystem;

// GUIDs spelt out here: not every MinGW has them in its headers or its libuuid
const GUID kHwTransforms = {0xa634a91c, 0x822b, 0x41b9, {0xa4, 0x94, 0x4d, 0xe4, 0x64, 0x36, 0x12, 0xb0}};  // MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS
const GUID kNoThrottling = {0x08b845d8, 0x2b74, 0x4afe, {0x9d, 0x53, 0xbe, 0x16, 0xd2, 0xd5, 0xae, 0x4f}};  // MF_SINK_WRITER_DISABLE_THROTTLING
const GUID kContainerType = {0x150ff23f, 0x4abc, 0x478b, {0xac, 0x4f, 0xe1, 0x91, 0x6f, 0xba, 0x1c, 0xca}};  // MF_TRANSCODE_CONTAINERTYPE
const GUID kFmp4 = {0x9ba876f1, 0x419f, 0x4b77, {0xa1, 0xe0, 0x35, 0x95, 0x9d, 0x9d, 0x40, 0x04}};  // MFTranscodeContainerType_FMPEG4
const GUID kMp4 = {0xdc6cd05d, 0xb9d0, 0x40ef, {0xbd, 0x35, 0xfa, 0x62, 0x2c, 0x1a, 0xb2, 0x8a}};  // MFTranscodeContainerType_MPEG4
const GUID kRateMode = {STATIC_CODECAPI_AVEncCommonRateControlMode};
const IID kIID_ICodecAPI = {0x901db4c7, 0x31ce, 0x41a2, {0x85, 0xdc, 0x8f, 0xa0, 0xbf, 0x41, 0xb8, 0xda}};
const GUID kVideos = {0x18989b1d, 0x99b5, 0x455b, {0x84, 0x1c, 0xab, 0x7c, 0x74, 0xe4, 0xdd, 0xfc}};  // FOLDERID_Videos

template <class T> void release(T *&p) {
  if (p) p->Release();
  p = nullptr;
}
std::string hr_text(const char *what, HRESULT hr) {
  char b[96];
  std::snprintf(b, sizeof b, "%s failed (0x%08lx)", what, static_cast<unsigned long>(hr));
  return b;
}
std::string jq(const std::string &s) {
  std::string o = "\"";
  for (char c : s) {
    if (c == '"' || c == '\\') o += '\\', o += c;
    else if (static_cast<unsigned char>(c) < 0x20) o += ' ';
    else o += c;
  }
  return o + "\"";
}
std::wstring widen(const std::string &s) {
  if (s.empty()) return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  std::wstring w(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
  return w;
}
// a name fit for a file: no \ / : * ? " < > |, nor control characters
std::string file_safe(const std::string &s) {
  std::string o;
  for (char c : s) o += (static_cast<unsigned char>(c) < 0x20 || std::strchr("\\/:*?\"<>|", c)) ? ' ' : c;
  while (!o.empty() && (o.back() == ' ' || o.back() == '.')) o.pop_back();
  return o;
}
std::string u8(const fs::path &p) {
  const auto s = p.u8string();
  return std::string(s.begin(), s.end());
}
fs::path videos_dir() {
  PWSTR p = nullptr;
  fs::path d;
  if (SUCCEEDED(SHGetKnownFolderPath(kVideos, 0, nullptr, &p)) && p) d = fs::path(p);
  if (p) CoTaskMemFree(p);
  if (d.empty()) {
    const char *up = std::getenv("USERPROFILE");
    d = fs::path(up ? up : ".") / "Videos";
  }
  return d / L"Play RX DVR";
}
}  // namespace

struct Dvr::Pic {
  std::vector<uint8_t> px;
  int w = 0, h = 0;
  bool wide = false;
  clk::time_point at;
};

struct Dvr::Rec {
  static constexpr size_t kQueue = 8;  // pictures the recorder may fall behind by (~130 ms) before any is skipped
  static constexpr size_t kQueueOpening = 40;  // ... while the file and the encoder are being set up (~250 ms)
  int slot = 0;
  std::mutex m;
  std::condition_variable cv;
  // pictures from the decoder waiting for the recorder, and spare buffers (under m; only pointers move under it)
  std::deque<std::unique_ptr<Pic>> queue, spare;
  bool stop = false, opened = false;
  std::thread t;
  // the recording (set by start, under m)
  std::string name;
  int kbps = 16000;
  // status (under m)
  std::string state = "off", file, error;
  double secs = 0;
  uint64_t bytes = 0, frames = 0;
  std::atomic<uint64_t> skipped{0};  // pictures the recorder never got to (also counted without the lock)
};

Dvr::Dvr() {
  for (int i = 1; i <= kSlots; i++) {
    _rec[i] = std::make_unique<Rec>();
    _rec[i]->slot = i;
  }
}

Dvr::~Dvr() { stop_all(); }

bool Dvr::supported() { return true; }

std::string Dvr::folder() { return u8(videos_dir()); }

bool Dvr::recording(int slot) const { return slot >= 1 && slot <= kSlots && _on[slot].load(std::memory_order_relaxed); }

bool Dvr::start(int slot, const std::string &name, int kbps, std::string &err) {
  if (slot < 1 || slot > kSlots) return err = "no such slot", false;
  std::lock_guard<std::mutex> g(_m);
  if (_on[slot]) return true;
  Rec &r = *_rec[slot];
  if (r.t.joinable()) r.t.join();  // (one that ended by itself: an error)
  {
    std::lock_guard<std::mutex> l(r.m);
    r.name = name;
    r.kbps = std::clamp(kbps, 2000, 50000);
    r.stop = false, r.opened = false;
    while (!r.queue.empty()) r.spare.push_back(std::move(r.queue.front())), r.queue.pop_front();
    r.state = "waiting", r.error.clear(), r.file.clear();
    r.secs = 0, r.bytes = 0, r.frames = 0;
    r.skipped = 0;
  }
  _on[slot] = true;
  r.t = std::thread([this, &r] { run(r); });
  return true;
}

void Dvr::stop(int slot) {
  if (slot < 1 || slot > kSlots) return;
  std::lock_guard<std::mutex> g(_m);
  Rec &r = *_rec[slot];
  _on[slot] = false;
  {
    std::lock_guard<std::mutex> l(r.m);
    r.stop = true;
  }
  r.cv.notify_all();
  if (r.t.joinable()) r.t.join();
}

void Dvr::stop_all() {
  for (int i = 1; i <= kSlots; i++) stop(i);
}

void Dvr::frame(int slot, const uint8_t *bgrx, int w, int h, bool wide) {
  if (slot < 1 || slot > kSlots || !_on[slot].load(std::memory_order_relaxed) || w < 16 || h < 16) return;
  Rec &r = *_rec[slot];
  const auto at = clk::now();
  std::unique_ptr<Pic> p;
  {
    std::lock_guard<std::mutex> l(r.m);  // (held only to move a pointer, here and in the recorder: never a real wait)
    if (r.queue.size() >= (r.opened ? Rec::kQueue : Rec::kQueueOpening)) {  // the recorder is that far behind: this picture is skipped (counted)
      r.skipped++;
      return;
    }
    if (!r.spare.empty()) p = std::move(r.spare.back()), r.spare.pop_back();
  }
  if (!p) p = std::make_unique<Pic>();  // (the first few pictures only: buffers are kept for reuse)
  p->px.assign(bgrx, bgrx + static_cast<size_t>(w) * h * 4);  // the copy itself outside the lock
  p->w = w, p->h = h, p->wide = wide, p->at = at;
  {
    std::lock_guard<std::mutex> l(r.m);
    r.queue.push_back(std::move(p));
  }
  r.cv.notify_one();
}

std::string Dvr::status_json() {
  std::ostringstream s;
  s << "{\"supported\":true,\"folder\":" << jq(folder()) << ",\"slots\":[";
  for (int i = 1; i <= kSlots; i++) {
    Rec &r = *_rec[i];
    std::lock_guard<std::mutex> l(r.m);
    char b[160];
    std::snprintf(b, sizeof b, "{\"slot\":%d,\"on\":%s,\"secs\":%.1f,\"mb\":%.1f,\"frames\":%llu,\"skipped\":%llu,", i,
                  _on[i] ? "true" : "false", r.secs, r.bytes / 1e6, static_cast<unsigned long long>(r.frames),
                  static_cast<unsigned long long>(r.skipped.load()));
    s << (i > 1 ? "," : "") << b << "\"state\":" << jq(r.state) << ",\"file\":" << jq(r.file) << ",\"error\":" << jq(r.error) << "}";
  }
  s << "]}";
  return s.str();
}

// The recorder's thread: a file opened for the first picture's size and shape (a new one if they change: PAL / NTSC,
// a 16:9 camera), every picture handed to the Sink Writer, the file finished when told to stop.
void Dvr::run(Rec &r) {
  arx::perf::name_thread("slot " + std::to_string(r.slot) + " DVR");
  const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
  const bool mf = SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_LITE));
  auto set = [&](const char *st, const std::string &err = {}) {
    std::lock_guard<std::mutex> l(r.m);
    r.state = st;
    if (!err.empty()) r.error = err;
  };
  std::string name;
  int kbps;
  {
    std::lock_guard<std::mutex> l(r.m);
    name = r.name, kbps = r.kbps;
  }
  // below the decoding, radio and USB threads: when the PC is short of time it's the recording that waits (its
  // queue takes up the slack), never the live picture. Not tied to any core: Windows puts it wherever there's room.
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
  std::unique_ptr<Pic> cur;
  std::vector<uint8_t> pic;
  int pw = 0, ph = 0;
  bool pwide = false;
  clk::time_point pat;
  // the next picture (false: told to stop, and nothing left waiting: what's queued is still written)
  auto take = [&]() -> bool {
    std::unique_lock<std::mutex> l(r.m);
    if (cur) r.spare.push_back(std::move(cur));
    r.cv.wait(l, [&] { return r.stop || !r.queue.empty(); });
    if (r.queue.empty()) return false;
    cur = std::move(r.queue.front());
    r.queue.pop_front();
    l.unlock();
    pic.swap(cur->px);
    pw = cur->w, ph = cur->h, pwide = cur->wide, pat = cur->at;
    return true;
  };

  IMFSinkWriter *wr = nullptr;
  DWORD stream = 0;
  bool nv12 = false, vbr = false;
  int fw = 0, fh = 0;  // the file's picture size (even)
  bool fwide = false;
  fs::path path;
  clk::time_point t0;
  int64_t last_n = -1, dur = 0;  // the picture grid (100 ns): last picture's place on it, one picture's length
  int part = 0;
  const std::string stamp = [] {
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
    localtime_s(&tm, &t);
    char b[32];
    std::strftime(b, sizeof b, "%Y-%m-%d %H-%M-%S", &tm);
    return std::string(b);
  }();
  std::vector<uint8_t> conv;  // (NV12 input only: the picture converted here)

  IMFSample *held = nullptr;  // the last picture, waiting for the next to give its length
  int64_t held_n = 0;
  auto put = [&](int64_t next_n) -> HRESULT {
    if (!held) return S_OK;
    HRESULT e = held->SetSampleDuration((next_n - held_n) * dur);
    if (SUCCEEDED(e)) e = wr->WriteSample(stream, held);
    release(held);
    return e;
  };
  auto finish = [&]() {
    if (!wr) return;
    put(held_n + 1);
    const HRESULT hr = wr->Finalize();
    release(wr);
    std::error_code ec;
    const uint64_t b = fs::file_size(path, ec);
    {
      std::lock_guard<std::mutex> l(r.m);
      if (!ec) r.bytes = b;
    }
    KP_LOGI("dvr: pilot %d: %s finished%s", r.slot, u8(path.filename()).c_str(),
            FAILED(hr) ? (" (" + hr_text("finishing it", hr) + ")").c_str() : "");
  };

  auto open = [&](int w, int h, bool wide) -> bool {
    fw = w & ~1, fh = h & ~1, fwide = wide;
    const bool pal = fh >= 540;
    const UINT32 rn = pal ? 50 : 60000, rd = pal ? 1 : 1001;
    dur = static_cast<int64_t>(std::llround(1e7 * rd / rn));
    std::error_code ec;
    const fs::path dir = videos_dir();
    fs::create_directories(dir, ec);
    part++;
    std::string fn = stamp + " " + file_safe(name);
    if (part > 1) fn += " part " + std::to_string(part);
    path = dir / widen(fn + ".mp4");
    // container: fragmented MP4 (playable up to the last fragment if the recording never gets finished), or plain MP4
    const GUID *container = &kFmp4;
    auto make_writer = [&]() -> HRESULT {
      HRESULT e = E_FAIL;
      for (const GUID *ct : {container, &kMp4}) {
        IMFAttributes *a = nullptr;
        e = MFCreateAttributes(&a, 3);
        if (SUCCEEDED(e)) {
          a->SetUINT32(kHwTransforms, TRUE);
          a->SetUINT32(kNoThrottling, TRUE);
          a->SetGUID(kContainerType, *ct);
          e = MFCreateSinkWriterFromURL(path.wstring().c_str(), nullptr, a, &wr);
        }
        release(a);
        if (SUCCEEDED(e)) {
          container = ct;
          return e;
        }
        release(wr);
      }
      return e;
    };
    HRESULT hr = make_writer();
    if (FAILED(hr)) return set("error", hr_text(("creating " + u8(path)).c_str(), hr)), false;
    // the pixel shape that shows these pixels 4:3 (16:9)
    UINT32 parn = static_cast<UINT32>((wide ? 16 : 4) * fh), pard = static_cast<UINT32>((wide ? 9 : 3) * fw);
    const UINT32 g = std::gcd(parn, pard);
    parn /= g, pard /= g;
    auto video_type = [&](const GUID &sub, IMFMediaType *&t) -> HRESULT {
      HRESULT e = MFCreateMediaType(&t);
      if (SUCCEEDED(e)) e = t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
      if (SUCCEEDED(e)) e = t->SetGUID(MF_MT_SUBTYPE, sub);
      if (SUCCEEDED(e)) e = MFSetAttributeSize(t, MF_MT_FRAME_SIZE, fw, fh);
      if (SUCCEEDED(e)) e = MFSetAttributeRatio(t, MF_MT_FRAME_RATE, rn, rd);
      if (SUCCEEDED(e)) e = MFSetAttributeRatio(t, MF_MT_PIXEL_ASPECT_RATIO, parn, pard);
      if (SUCCEEDED(e)) e = t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
      return e;
    };
    bool ok = false;
    vbr = false;
    for (int profile : {static_cast<int>(eAVEncH264VProfile_High), static_cast<int>(eAVEncH264VProfile_Main), 0}) {
      IMFMediaType *out = nullptr;
      hr = video_type(MFVideoFormat_H264, out);
      if (SUCCEEDED(hr)) hr = out->SetUINT32(MF_MT_AVG_BITRATE, static_cast<UINT32>(kbps) * 1000);
      if (SUCCEEDED(hr) && profile) hr = out->SetUINT32(MF_MT_MPEG2_PROFILE, profile);
      if (SUCCEEDED(hr)) hr = wr->AddStream(out, &stream);
      release(out);
      if (FAILED(hr)) break;
      // the input: BGRX as it is (the Sink Writer converts to the encoder's YUV), or NV12 converted here
      for (const GUID *sub : {&MFVideoFormat_RGB32, &MFVideoFormat_NV12}) {
        IMFMediaType *in = nullptr;
        hr = video_type(*sub, in);
        if (SUCCEEDED(hr) && sub == &MFVideoFormat_RGB32) hr = in->SetUINT32(MF_MT_DEFAULT_STRIDE, static_cast<UINT32>(fw * 4));
        if (SUCCEEDED(hr)) hr = wr->SetInputMediaType(stream, in, nullptr);
        release(in);
        if (SUCCEEDED(hr)) {
          nv12 = sub == &MFVideoFormat_NV12;
          ok = true;
          break;
        }
      }
      if (ok) break;
      // this profile is not to be had: a new writer for the next (AddStream can't be taken back)
      release(wr);
      if (FAILED(make_writer())) break;
    }
    if (ok) {
      // variable bitrate where the encoder has it: the kbit/s is the average, a plain picture costs less, a noisy one
      // more (the default, constant bitrate, pads simple pictures out to the full rate)
      ICodecAPI *api = nullptr;
      if (SUCCEEDED(wr->GetServiceForStream(stream, GUID_NULL, kIID_ICodecAPI, reinterpret_cast<void **>(&api))) && api) {
        VARIANT v;
        VariantInit(&v);
        v.vt = VT_UI4, v.ulVal = eAVEncCommonRateControlMode_UnconstrainedVBR;
        vbr = SUCCEEDED(api->SetValue(&kRateMode, &v));
        release(api);
      }
      hr = wr->BeginWriting();
    }
    if (!ok || FAILED(hr)) {
      release(wr);
      std::error_code e2;
      fs::remove(path, e2);
      return set("error", hr_text("setting up the H.264 encoder", hr)), false;
    }
    t0 = pat, last_n = -1;
    {
      std::lock_guard<std::mutex> l(r.m);
      r.file = u8(path);
      r.state = "recording";
      r.opened = true;
    }
    KP_LOGI("dvr: pilot %d recording %dx%d %s %s at %d kbit/s %s%s%s to %s", r.slot, fw, fh, pal ? "50" : "59.94",
            wide ? "16:9" : "4:3", kbps, vbr ? "average" : "constant", nv12 ? ", NV12 in" : "", container == &kFmp4 ? ", fragmented" : "", u8(path).c_str());
    return true;
  };

  // BGRX -> NV12, BT.601 limited range (only where the Sink Writer won't take BGRX)
  auto to_nv12 = [&](const uint8_t *src, int sw) {
    conv.resize(static_cast<size_t>(fw) * fh * 3 / 2);
    uint8_t *y = conv.data(), *uv = y + static_cast<size_t>(fw) * fh;
    for (int row = 0; row < fh; row++) {
      const uint8_t *s = src + static_cast<size_t>(row) * sw * 4;
      uint8_t *yr = y + static_cast<size_t>(row) * fw;
      for (int c = 0; c < fw; c++, s += 4) yr[c] = static_cast<uint8_t>((66 * s[2] + 129 * s[1] + 25 * s[0] + 128 + 4096) >> 8);
    }
    for (int row = 0; row < fh; row += 2) {
      const uint8_t *s0 = src + static_cast<size_t>(row) * sw * 4, *s1 = s0 + static_cast<size_t>(sw) * 4;
      uint8_t *o = uv + static_cast<size_t>(row / 2) * fw;
      for (int c = 0; c < fw; c += 2, s0 += 8, s1 += 8) {
        const int b = s0[0] + s0[4] + s1[0] + s1[4], g = s0[1] + s0[5] + s1[1] + s1[5], rr = s0[2] + s0[6] + s1[2] + s1[6];
        o[c] = static_cast<uint8_t>(std::clamp(((-38 * rr - 74 * g + 112 * b) / 4 + 128) / 256 + 128, 0, 255));
        o[c + 1] = static_cast<uint8_t>(std::clamp(((112 * rr - 94 * g - 18 * b) / 4 + 128) / 256 + 128, 0, 255));
      }
    }
  };

  auto stat_t = clk::now(), log_t = stat_t;
  clk::duration work{};
  uint64_t work_n = 0, log_sk = 0;
  while (take()) {
    if (wr && ((pw & ~1) != fw || (ph & ~1) != fh || pwide != fwide)) finish();  // a new size or shape: a new file
    if (!wr && !open(pw, ph, pwide)) break;
    // its place on the picture grid: its arrival, but never on or before the last one's
    int64_t n = std::llround(std::chrono::duration<double>(pat - t0).count() * 1e7 / dur);
    if (n <= last_n) n = last_n + 1;
    last_n = n;
    const auto work0 = clk::now();
    const DWORD len = nv12 ? static_cast<DWORD>(fw) * fh * 3 / 2 : static_cast<DWORD>(fw) * fh * 4;
    IMFMediaBuffer *buf = nullptr;
    IMFSample *smp = nullptr;
    HRESULT hr = MFCreateMemoryBuffer(len, &buf);
    if (SUCCEEDED(hr)) {
      BYTE *p = nullptr;
      hr = buf->Lock(&p, nullptr, nullptr);
      if (SUCCEEDED(hr)) {
        if (nv12) {
          to_nv12(pic.data(), pw);
          std::memcpy(p, conv.data(), len);
        } else if (fw == pw) {
          std::memcpy(p, pic.data(), len);
        } else {
          for (int row = 0; row < fh; row++) std::memcpy(p + static_cast<size_t>(row) * fw * 4, pic.data() + static_cast<size_t>(row) * pw * 4, static_cast<size_t>(fw) * 4);
        }
        buf->Unlock();
        buf->SetCurrentLength(len);
      }
    }
    if (SUCCEEDED(hr)) hr = MFCreateSample(&smp);
    if (SUCCEEDED(hr)) hr = smp->AddBuffer(buf);
    if (SUCCEEDED(hr)) hr = smp->SetSampleTime(n * dur);
    release(buf);
    // written one picture late: its length is only known once the next one comes (a skipped picture makes the
    // one before it last two, so the file keeps time; the MP4 muxer goes by lengths, not times)
    if (SUCCEEDED(hr)) hr = put(n);
    if (SUCCEEDED(hr)) held = smp, held_n = n, smp = nullptr;
    release(smp);
    if (FAILED(hr)) {
      KP_LOGW("dvr: pilot %d: %s", r.slot, hr_text("writing a picture", hr).c_str());
      set("error", hr == HRESULT_FROM_WIN32(ERROR_DISK_FULL) ? "the disk is full" : hr_text("writing a picture", hr));
      break;
    }
    {
      std::lock_guard<std::mutex> l(r.m);
      r.frames++;
      r.secs = (n + 1) * dur / 1e7;
    }
    work += clk::now() - work0;
    work_n++;
    if (clk::now() - log_t >= std::chrono::seconds(10)) {  // how it's keeping up, for the log
      const uint64_t sk = r.skipped.load();
      KP_LOGI("dvr: pilot %d: %.1f pictures/s written, %.1f ms each, %llu skipped", r.slot,
              work_n / std::chrono::duration<double>(clk::now() - log_t).count(),
              work_n ? std::chrono::duration<double, std::milli>(work).count() / work_n : 0.0,
              static_cast<unsigned long long>(sk - log_sk));
      log_t = clk::now(), log_sk = sk, work = {}, work_n = 0;
    }
    if (clk::now() - stat_t >= std::chrono::seconds(1)) {
      stat_t = clk::now();
      std::error_code ec;
      const uint64_t b = fs::file_size(path, ec);
      if (!ec) {
        std::lock_guard<std::mutex> l(r.m);
        r.bytes = b;
      }
    }
  }
  finish();
  {
    std::lock_guard<std::mutex> l(r.m);
    if (r.state != "error") r.state = "off";
  }
  _on[r.slot] = false;  // (ended by itself on an error: shown as not recording)
  if (mf) MFShutdown();
  if (com) CoUninitialize();
}

}  // namespace arx
