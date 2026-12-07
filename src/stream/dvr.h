// DVR: a pilot's picture recorded to an MP4 file (H.264), the picture exactly as Play RX shows it.
//
// What it costs the live picture: the decoding thread only copies each finished picture into the recorder's
// queue (a memcpy, never a wait: if the recorder has fallen 8 pictures behind, that picture is skipped and
// counted). Everything else is on the recorder's own thread, below the decoding in priority: Media Foundation's Sink Writer, which turns the BGRX
// picture into the encoder's YUV and encodes it on the PC's video hardware where it has some (Intel Quick Sync,
// NVIDIA NVENC, AMD VCE: MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS), and writes the MP4. The picture is not scaled:
// its pixels go in as decoded (720 x 484 NTSC, 720 x 576 PAL) with the pixel shape that shows them 4:3, or 16:9 for
// a 16:9 camera, stored in the file (players stretch it out). Each picture's time is its arrival on a 59.94 (PAL 50)
// a second grid, so a skipped picture makes the one before it last longer rather than speeding the video up.
//
// The file is fragmented MP4 where Windows can write it (Windows 10 and later): it stays playable up to the last
// second written if the PC dies or the app is ended mid-recording. Files go to Videos\Play RX DVR.
// Windows only (dvr_win.cpp); elsewhere supported() is false and nothing records.
#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace arx {

class Dvr {
public:
  static constexpr int kSlots = 8;

  Dvr();
  ~Dvr();
  static bool supported();
  std::string folder();  // where the files go (made when the first recording starts)

  // Start or stop recording slot n; name: what the file is called after (pilot and channel). kbps: H.264 bitrate.
  bool start(int slot, const std::string &name, int kbps, std::string &err);
  void stop(int slot);
  void stop_all();
  bool recording(int slot) const;

  // From the decoding threads: slot n's finished picture (B, G, R, x). Nothing when slot n is not recording.
  // wide: a 16:9 camera's picture (squeezed into the 4:3 frame).
  void frame(int slot, const uint8_t *bgrx, int w, int h, bool wide);

  std::string status_json();

private:
  struct Pic;
  struct Rec;
  std::unique_ptr<Rec> _rec[kSlots + 1];
  std::atomic<bool> _on[kSlots + 1]{};
  std::mutex _m;  // start / stop
  void run(Rec &r);
};

}  // namespace arx
