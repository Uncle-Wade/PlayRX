// AnalogRX low latency mode (Windows): one pilot's picture in its own Direct3D 11 window, drawn line by line.
//
// The usual path waits for a whole field, converts it, and sends it to the app window as a picture (a frame or
// more of delay before anything shows). Here every line goes into the window's picture the moment the decoder has
// drawn it (kp::LineSink), and the window presents many times per field with tearing allowed: the screen shows the
// newest lines as soon as it scans them out. Full screen (F11 / double-click) lets Windows hand the window straight
// to the display (no compositor frame in between): the lowest latency.
//
// Recording (the DVR) without leaving it: R, or the record button at the top right, which shows when the mouse moves
// (full screen too) and stays as a red dot while the slot records. The window only asks (take_record_request()); the
// app starts or stops the recording and says how it stands (set_recording()).
//
// One window, for one slot at a time. line() is called from the decoder threads; everything else from any thread.
#pragma once
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "video.h"

namespace arx {

class LowLatWindow {
public:
  LowLatWindow() = default;
  ~LowLatWindow();
  LowLatWindow(const LowLatWindow &) = delete;
  LowLatWindow &operator=(const LowLatWindow &) = delete;

  // Show slot n (opens the window if it is closed). n = 0: close it.
  void show(int n, const std::string &title);
  void set_title(const std::string &title);  // "Pilot 1 · R4": the window's caption
  int slot() const { return _slot.load(std::memory_order_relaxed); }  // 0 = closed (also after the user closes it)
  void line(int n, const kp::Line &l);  // a decoder thread: a line of slot n's picture
  void clear();                         // the picture to black (a new channel, no signal)
  void set_wide(bool w) { _wide = w; }  // a 16:9 camera: its picture un-squeezed, black bars above and below
  // Sharp scaling (Settings -> Picture): the picture scaled up to the window bicubic (Catmull-Rom) instead of
  // bilinear. Only the rows that changed are scaled again, so it costs about the same as bilinear. Any thread.
  void set_sharp_scaling(bool on) { _hq = on; }
  // Picture size (Settings -> Picture, or A in the window): 0 fit (its own shape, as big as fits, bars where the
  // window's shape differs), 1 stretch (the whole window, the shape follows it), 2 zoom (the whole window, its shape
  // kept: the edges that don't fit are cut off). Any thread.
  void set_scale(int s) { _scale = s; }
  // No tearing (Settings -> Picture, or V in the window): only finished pictures go to the screen, each shown whole
  // at the screen's next refresh (a present per picture instead of up to ~2000 a second), so there is no seam
  // between the new picture and the one before. Off: every few lines straight to the screen, tearing allowed (lowest
  // delay; where the new lines meet the old ones rolls slowly up or down the screen, as the camera's 59.94 pictures a
  // second and the screen's ~60 refreshes drift past each other). Any thread.
  void set_vsync(bool on) { _vsync = on; }
  // A / V in the window: true once each (the app moves its setting on and saves it)
  bool take_scale_request() { return _scale_req.exchange(false); }
  bool take_vsync_request() { return _vsync_req.exchange(false); }
  // the DVR: true once after R or the record button (the app toggles recording of slot()); whether slot() records
  bool take_record_request() { return _rec_req.exchange(false); }
  void set_recording(bool on) { _recording = on; }
  // Play RX (the watchdog, watchdog.h): how long the window's thread has not been round its loop (0: fine, or the
  // window not open); whether it is full screen; full screen asked for (a restart puts the pilot back where they were)
  int64_t stalled_ms() const;
  bool fullscreen() const { return _fs; }
  void request_fullscreen() { _want_fs = true; }
  void request_front() { _want_front = true; }  // brought in front of every other window (watchdog::bring_to_front)
  // where the window is when not full screen (screen pixels), noted by its thread as it goes (false: not open); and
  // where to open it (before show(): a restart puts it where the old one was, if that is still on a screen)
  bool place(int &x, int &y, int &w, int &h) const {
    if (!_pok) return false;
    x = _px, y = _py, w = _pw, h = _ph;
    return true;
  }
  void open_at(int x, int y, int w, int h) { _ax = x, _ay = y, _aw = w, _ah = h, _aset = true; }

  struct Stats {
    bool tearing = false;     // the display takes presents mid-scan (DXGI tearing support)
    bool direct = false;      // full screen: no compositor in the way
    bool vsync = false;       // No tearing: a present per screen refresh
    float hz = 0;             // the screen's refresh rate (No tearing: measured; 0 = not known)
    float presents_s = 0;     // presents per second
    float lines_s = 0;        // picture lines per second arriving
    // in the app: from a line's samples arriving over USB to the present that first shows it (the oldest line
    // waiting at each present), over the last second; 0 = no lines. Not counted: USB transfer, the display's scan.
    float age_ms = 0, age_max_ms = 0;
    std::string error;        // the window could not start ("" = fine)
  };
  Stats stats();

private:
  void run();  // the window's thread

  std::atomic<int> _slot{0};
  std::atomic<bool> _wide{false};
  std::atomic<bool> _hq{false};  // set_sharp_scaling()
  std::atomic<int> _scale{0};    // set_scale()
  std::atomic<bool> _vsync{false}, _scale_req{false}, _vsync_req{false};
  std::atomic<bool> _rec_req{false}, _recording{false};
  std::atomic<int64_t> _beat{0};               // watchdog::mono_ms() of the window thread's last pass round its loop
  std::atomic<bool> _fs{false}, _want_fs{false}, _want_front{false};
  std::atomic<int> _px{0}, _py{0}, _pw{0}, _ph{0}, _ax{0}, _ay{0}, _aw{0}, _ah{0};  // place(), open_at()
  std::atomic<bool> _pok{false}, _aset{false};
  std::thread _th;
  std::atomic<bool> _quit{false}, _running{false};
  void *_hwnd = nullptr;  // HWND (the window thread's)
  void *_event = nullptr; // HANDLE: lines are waiting

  // each field's newest lines (RGBA, W x active), written by line(); the window thread builds the picture from them
  // (each line in its own place, the line between it and the one above filled along edges: smooth lines)
  std::mutex _m;
  std::vector<uint8_t> _fld[2];
  std::vector<uint32_t> _stamp[2];  // the pass of its field each row came in with
  uint32_t _pass[2] = {1, 1};
  int _lastf = -1, _lastk = 0;
  struct Pend {
    int f, k;
    double t;  // Line::t_s
  };
  std::vector<Pend> _pend;  // lines in since the last frame
  // No tearing: _pend[0, _cut) are the lines up to the end of the newest finished picture (the rest wait for theirs);
  // whether the field coming in has finished (its last line in), and finished pictures so far
  size_t _cut = 0;
  bool _done = false;
  uint64_t _finished = 0;
  int _w = 0, _h = 0;
  bool _resized = false, _clear_req = false;
  uint32_t _since_signal = 0;
  std::string _title, _err;
  bool _title_dirty = false;
  uint64_t _lines = 0;
  Stats _st;
};

}  // namespace arx
