// stderr into a file, each line with the local time in front (Windows, header only).
//
// The radio libraries (wifi-sdr, devourer, libusb) write to stderr from many places, without times, and that
// was the only record of why a stream failed or why an adapter took 10 s to open. So stderr goes into a pipe, and
// a thread of its own reads the pipe and writes each line to the file with the time in front, as log.txt has it
// ("20:01:46.227 ..."). The C runtime's stderr and the process's STD_ERROR_HANDLE both go to the pipe.
//
// The thread only reads, stamps and writes (WriteFile, no C runtime locks shared with anyone, nothing allocated):
// a writer to stderr can only wait when the pipe's 1 MiB is full, which takes far more than the libraries ever
// write (a few kB a minute, ~6 kB for an adapter's bring-up) while the thread is behind on a slow disk. Lines are
// written whole, as they end; one longer than the line buffer is written in pieces. At a crash the lines still in
// the pipe are lost (the thread goes with the process); log.txt has the app's own lines either way.
#pragma once
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <thread>

namespace arx::stderr_log {

namespace detail {
inline void reader(HANDLE rd, HANDLE file) {
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);  // (keeps the pipe empty)
  char in[4096];
  char out[16 + 2048 + 2];  // "HH:MM:SS.mmm " + the line + "\r\n"
  constexpr size_t kStamp = 13, kLine = 2048;
  size_t n = 0;  // bytes of the line so far, after the stamp
  const auto flush = [&] {
    SYSTEMTIME t;
    GetLocalTime(&t);
    char stamp[kStamp + 1];  // (its own buffer: snprintf's closing 0 would land on the line's first byte in out)
    std::snprintf(stamp, sizeof stamp, "%02u:%02u:%02u.%03u ", t.wHour % 100u, t.wMinute % 100u, t.wSecond % 100u,
                  t.wMilliseconds % 1000u);
    std::memcpy(out, stamp, kStamp);
    out[kStamp + n] = '\r';
    out[kStamp + n + 1] = '\n';
    DWORD w = 0;
    WriteFile(file, out, static_cast<DWORD>(kStamp + n + 2), &w, nullptr);
    n = 0;
  };
  for (;;) {
    DWORD got = 0;
    if (!ReadFile(rd, in, sizeof in, &got, nullptr) || got == 0) break;  // (every write end closed: never, in use)
    for (DWORD i = 0; i < got; i++) {
      const char c = in[i];
      if (c == '\r') continue;
      if (c == '\n') {
        flush();
        continue;
      }
      out[kStamp + n++] = c;
      if (n == kLine) flush();
    }
  }
  if (n) flush();
  CloseHandle(rd);
  CloseHandle(file);
}
} // namespace detail

// stderr into `path` (made anew), each line stamped. False: it could not be set up (stderr is left as it was).
inline bool start(const std::wstring &path) {
  HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return false;
  HANDLE rd = nullptr, wr = nullptr;
  if (!CreatePipe(&rd, &wr, nullptr, 1u << 20)) {
    CloseHandle(file);
    return false;
  }
  const int fd = _open_osfhandle(reinterpret_cast<intptr_t>(wr), _O_WRONLY | _O_BINARY);
  if (fd < 0) {
    CloseHandle(wr);
    CloseHandle(rd);
    CloseHandle(file);
    return false;
  }
  // a GUI program's stderr may have no descriptor: give it one (NUL), then put the pipe under it
  if (_fileno(stderr) < 0 && !_wfreopen(L"NUL", L"w", stderr)) {
    _close(fd);
    CloseHandle(rd);
    CloseHandle(file);
    return false;
  }
  if (_dup2(fd, _fileno(stderr)) != 0) {
    _close(fd);
    CloseHandle(rd);
    CloseHandle(file);
    return false;
  }
  _close(fd);  // (stderr's descriptor holds its own copy of the pipe's write end)
  std::setvbuf(stderr, nullptr, _IONBF, 0);
  SetStdHandle(STD_ERROR_HANDLE, reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(stderr))));
  std::thread(detail::reader, rd, file).detach();
  return true;
}

} // namespace arx::stderr_log
#endif
