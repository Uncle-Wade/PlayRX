// Watchdog (Windows, header only): Play RX starts itself again when it crashes or freezes, so a picture never stays
// frozen or gone because the program stopped.
//
//  - A crash (an unhandled exception such as an access violation, std::terminate after an uncaught C++ exception,
//    abort()): this process starts a new Play RX with the same command line and ends.
//  - A freeze: the window + engine thread (main.cpp: its timers call beat() every 50-250 ms) has not moved for
//    kStallMs, or a watched thread (watch(): the low latency window's) reports a stall past its own limit. The same.
//  - The new Play RX waits for the old one to be gone (--after-restart <pid>, after_restart()) before it opens its
//    logs and the adapters, logs why it was started (PLAYRX_RESTART_WHY), and opens the low latency window again
//    on the same pilot, full screen if it was (the command line's --lowlat <n> [--lowlat-fs], extra_args()), and
//    the app window full screen if it was (--app-fs), both windows where they were (--app-pos, --lowlat-pos). Its window comes to the front (bring_to_front()): Windows
//    otherwise opened it behind the others, the old process being gone and the new one never used.
//  - At most kMaxRestarts within kRestartWindowS (PLAYRX_RESTARTS carries the count from one to the next): past
//    that a crash ends Play RX for good (a crash loop) and a freeze is left alone.
//
// Times are the unbiased interrupt time (mono_ms(): it stops while the computer sleeps), so a laptop waking up is
// not a freeze; a watchdog pass that itself came late (a sleep, or the whole system stalled) checks nothing.
// Sleep and wake are also caught three more ways, because a laptop in Modern Standby (most 11th-gen-and-later
// Intel ones) never "sleeps" by that clock: Windows freezes the program, then thaws it, and its windows can take a
// few seconds to draw again while the graphics and the screen come back (2026-12-12: the low latency window sat
// 4.1 s after a 50-minute standby and the watchdog restarted Play RX for nothing). So nothing is checked while the
// system is going to sleep or the screen is off, nor for kWakeQuietMs after it wakes or the screen comes on, nor
// after a pass where the wall clock (GetTickCount64, which counts time asleep) jumped. A real freeze is still
// caught once the quiet time is over.
// With a debugger attached a freeze is not acted on. PLAYRX_NO_WATCHDOG=1 turns it all off.
//
// The crash path does as little as it can in the crashed process: no logging (the log's lock may be the crashed
// thread's), only a fixed-size reason, an environment variable and CreateProcess, done on the watchdog's own thread
// (a stack overflow leaves the crashed thread none to speak of). The new process writes the log line.
#pragma once
#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>

#include <atomic>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace arx::watchdog {

constexpr int64_t kStallMs = 10000;      // the window + engine thread: no beat for this long is a freeze
constexpr int kMaxRestarts = 5;          // ... within kRestartWindowS
constexpr int64_t kRestartWindowS = 120;
constexpr int64_t kWakeQuietMs = 30000;  // no freeze checks for this long after a wake, or the screen coming on

// Milliseconds of the unbiased interrupt time: not counting time asleep or hibernating
inline int64_t mono_ms() {
  ULONGLONG t = 0;
  QueryUnbiasedInterruptTime(&t);  // 100 ns units
  return static_cast<int64_t>(t / 10000);
}

namespace detail {
struct State {
  std::atomic<int64_t> main_beat{0};
  std::mutex m;
  struct Watched {
    std::string name;
    std::function<int64_t()> stalled_ms;  // how long it has not moved (0: fine, or not running)
    int64_t limit_ms;
  };
  std::vector<Watched> watched;
  std::function<std::wstring()> extra_args;
  std::wstring exe, args;                 // this program and its command line, less the watchdog's own arguments
  HANDLE crash_event = nullptr;           // set by a crash handler: the watchdog thread starts the new process
  std::atomic<bool> started{false}, going{false};
  char why[300] = {};                     // the crash's reason (written before crash_event is set)
  std::atomic<bool> suspending{false}, screen_off{false};  // (power notifications)
  std::atomic<int64_t> quiet_until{0};    // mono_ms(): no freeze checks before this
  std::function<void(const char *)> note; // the app's log, for power events (set_note)
};
inline State &st() {
  static State s;
  return s;
}

// One argument quoted for CommandLineToArgvW
inline std::wstring quote(const std::wstring &a) {
  if (!a.empty() && a.find_first_of(L" \t\"") == std::wstring::npos) return a;
  std::wstring q = L"\"";
  for (size_t i = 0;; i++) {
    size_t bs = 0;
    while (i < a.size() && a[i] == L'\\') i++, bs++;
    if (i == a.size()) {
      q.append(bs * 2, L'\\');
      break;
    }
    if (a[i] == L'"') q.append(bs * 2 + 1, L'\\');
    else q.append(bs, L'\\');
    q.push_back(a[i]);
  }
  return q + L"\"";
}

inline std::wstring env(const wchar_t *name) {
  wchar_t b[512];
  const DWORD n = GetEnvironmentVariableW(name, b, 512);
  return n > 0 && n < 512 ? std::wstring(b, n) : std::wstring();
}

// Start a new Play RX and end this one. Returns only when the restart budget is spent (nothing started).
inline void relaunch(const char *why, bool crash) {
  State &s = st();
  if (s.going.exchange(true)) return;
  // the restart budget: "count first_s" over kRestartWindowS
  const int64_t now_s = static_cast<int64_t>(GetTickCount64() / 1000);
  long long count = 0, first = 0;
  const std::wstring r = env(L"PLAYRX_RESTARTS");
  if (!r.empty()) std::swscanf(r.c_str(), L"%lld %lld", &count, &first);
  if (r.empty() || now_s - first > kRestartWindowS || now_s < first) count = 0, first = now_s;
  if (count >= kMaxRestarts) {
    OutputDebugStringA("Play RX watchdog: restart budget spent, not starting again\n");
    if (!crash) s.going = false;  // a freeze: left alone (it may yet come back); checked again next pass
    return;
  }
  wchar_t rb[64];
  std::swprintf(rb, 64, L"%lld %lld", count + 1, first);
  SetEnvironmentVariableW(L"PLAYRX_RESTARTS", rb);
  wchar_t wb[400];
  size_t k = 0;
  for (; why[k] && k < 300; k++) wb[k] = static_cast<unsigned char>(why[k]);
  std::swprintf(wb + k, 400 - k, L" (restart %lld of at most %d in %lld s)", count + 1, kMaxRestarts,
                static_cast<long long>(kRestartWindowS));
  SetEnvironmentVariableW(L"PLAYRX_RESTART_WHY", wb);
  // test switches (main.cpp) are for this process only
  SetEnvironmentVariableW(L"PLAYRX_TEST_CRASH_S", nullptr);
  SetEnvironmentVariableW(L"PLAYRX_TEST_HANG_S", nullptr);
  SetEnvironmentVariableW(L"PLAYRX_TEST_THROW_S", nullptr);
  std::wstring cmd = quote(s.exe) + s.args;
  if (s.extra_args) cmd += s.extra_args();
  cmd += L" --after-restart " + std::to_wstring(GetCurrentProcessId());
  std::vector<wchar_t> buf(cmd.begin(), cmd.end());
  buf.push_back(0);
  STARTUPINFOW si{};
  si.cb = sizeof si;
  PROCESS_INFORMATION pi{};
  if (CreateProcessW(s.exe.c_str(), buf.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
    AllowSetForegroundWindow(pi.dwProcessId);  // (works when this one is in front: its window may then come forward)
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
  }
  TerminateProcess(GetCurrentProcess(), crash ? 3 : 4);
}

// A crash handler: hand the restart to the watchdog thread, give it a moment, then let the process end
inline void crashed(const char *why) {
  State &s = st();
  if (!s.started || !s.crash_event) return;
  std::snprintf(s.why, sizeof s.why, "%s", why);
  SetEvent(s.crash_event);
  Sleep(5000);  // the watchdog thread ends the process; if it cannot (its own lock held), the crash goes on
}

inline LONG WINAPI on_exception(EXCEPTION_POINTERS *e) {
  char b[160];
  std::snprintf(b, sizeof b, "Play RX crashed (exception 0x%08lX at %p)",
                e && e->ExceptionRecord ? e->ExceptionRecord->ExceptionCode : 0UL,
                e && e->ExceptionRecord ? e->ExceptionRecord->ExceptionAddress : nullptr);
  crashed(b);
  return EXCEPTION_EXECUTE_HANDLER;
}

inline void on_terminate() {
  char b[260] = "Play RX stopped on an uncaught exception";
  try {
    if (auto p = std::current_exception()) std::rethrow_exception(p);
  } catch (const std::exception &x) {
    std::snprintf(b, sizeof b, "Play RX stopped on an uncaught exception: %.200s", x.what());
  } catch (...) {
  }
  crashed(b);
  _exit(3);
}

inline void on_abort(int) {
  crashed("Play RX stopped (abort)");
  _exit(3);
}

inline void quiet_for(int64_t ms) {
  State &s = st();
  const int64_t until = mono_ms() + ms;
  if (s.quiet_until.load() < until) s.quiet_until = until;
}

inline void note(const char *m) {
  State &s = st();
  if (s.note) s.note(m);
}

// Power notifications on a callback (no window needed). Looked up at run time: Windows 8 and later.
struct NotifyParams {  // DEVICE_NOTIFY_SUBSCRIBE_PARAMETERS
  ULONG(CALLBACK *cb)(PVOID, ULONG, PVOID);
  PVOID ctx;
};
struct PowerSetting {  // POWERBROADCAST_SETTING
  GUID guid;
  DWORD len;
  UCHAR data[1];
};
constexpr ULONG kSuspend = 0x4, kResumeSuspend = 0x7, kResumeAutomatic = 0x12, kSettingChange = 0x8013;
const GUID kDisplayState = {0x6fe69556, 0x704a, 0x47a0, {0x8f, 0x24, 0xc2, 0x8d, 0x93, 0x6f, 0xda, 0x47}};  // GUID_CONSOLE_DISPLAY_STATE
const GUID kPowerSource = {0x5d3e9a59, 0xe9d5, 0x4b00, {0xa6, 0xbd, 0xff, 0x34, 0xff, 0x51, 0x65, 0x48}};  // GUID_ACDC_POWER_SOURCE

inline ULONG CALLBACK on_power(PVOID, ULONG type, PVOID setting) {
  State &s = st();
  if (type == kSuspend) {
    s.suspending = true;
    note("power: the computer is going to sleep");
  } else if (type == kResumeSuspend || type == kResumeAutomatic) {
    if (s.suspending.exchange(false) || type == kResumeAutomatic) note("power: the computer woke up");
    quiet_for(kWakeQuietMs);
  } else if (type == kSettingChange && setting) {
    const auto *ps = static_cast<const PowerSetting *>(setting);
    if (IsEqualGUID(ps->guid, kPowerSource) && ps->len >= sizeof(DWORD)) {  // (for the log: a laptop on battery
      DWORD v = 0;                                                          // runs its CPU and USB slower)
      std::memcpy(&v, ps->data, sizeof v);
      note(v == 0 ? "power: on the charger" : v == 1 ? "power: on battery" : "power: on a UPS");
    } else if (IsEqualGUID(ps->guid, kDisplayState) && ps->len >= sizeof(DWORD)) {
      DWORD v = 0;  // 0 off, 1 on, 2 dimmed
      std::memcpy(&v, ps->data, sizeof v);
      const bool off = v == 0;
      if (s.screen_off.exchange(off) != off) {
        note(off ? "power: the screen went off" : "power: the screen came on");
        if (!off) quiet_for(kWakeQuietMs);
      }
    }
  }
  return 0;
}

inline void watch_power() {
  static NotifyParams params{on_power, nullptr};
  constexpr DWORD kCallback = 2;  // DEVICE_NOTIFY_CALLBACK
  using RegSR = HANDLE(WINAPI *)(HANDLE, DWORD);
  if (auto reg = reinterpret_cast<RegSR>(reinterpret_cast<void *>(
          GetProcAddress(GetModuleHandleW(L"user32.dll"), "RegisterSuspendResumeNotification"))))
    reg(&params, kCallback);
  using RegPS = DWORD(WINAPI *)(const GUID *, DWORD, HANDLE, PVOID *);
  if (HMODULE pp = LoadLibraryW(L"powrprof.dll"))
    if (auto reg = reinterpret_cast<RegPS>(reinterpret_cast<void *>(GetProcAddress(pp, "PowerSettingRegisterNotification")))) {
      PVOID h = nullptr, h2 = nullptr;
      reg(&kDisplayState, kCallback, &params, &h);  // (each sends its state at once)
      reg(&kPowerSource, kCallback, &params, &h2);
    }
}

inline void loop() {
  State &s = st();
  int64_t last = mono_ms();
  ULONGLONG last_wall = GetTickCount64();
  watch_power();
  for (;;) {
    const bool crash = WaitForSingleObject(s.crash_event, 500) == WAIT_OBJECT_0;
    if (crash) {
      relaunch(s.why, true);
      return;  // (budget spent: the crash goes on)
    }
    const int64_t t = mono_ms();
    const ULONGLONG wall = GetTickCount64();
    // this pass came late (the system was stalled, asleep, or the program frozen by Modern Standby): check nothing,
    // and give everything kWakeQuietMs to get going again
    const bool late = t - last > 3000 || wall - last_wall > 3000;
    last = t, last_wall = wall;
    if (late) quiet_for(kWakeQuietMs);
    if (late || s.suspending || s.screen_off || t < s.quiet_until.load() || IsDebuggerPresent()) {
      if (s.main_beat.load()) s.main_beat = t;
      continue;
    }
    char why[300] = {};
    const int64_t mb = s.main_beat.load();
    if (mb && t - mb > kStallMs) {
      std::snprintf(why, sizeof why, "Play RX froze (its window and engine did not move for %.1f s)", (t - mb) / 1000.0);
    } else {
      std::lock_guard<std::mutex> l(s.m);
      for (const auto &w : s.watched)
        if (const int64_t ms = w.stalled_ms ? w.stalled_ms() : 0; ms > w.limit_ms) {
          std::snprintf(why, sizeof why, "Play RX froze (%s did not move for %.1f s)", w.name.c_str(), ms / 1000.0);
          break;
        }
    }
    if (why[0]) relaunch(why, false);
  }
}
} // namespace detail

// Put window h in front, after a restart. Windows lets a program take the foreground only in some cases (it was started
// by the program in front, or the user has just used it), and one started by a Play RX that crashed or froze is none
// of them: its window opened behind the others. So the window is made topmost and back again (the order of windows
// needs no such right: it comes out on top of every ordinary window), and the foreground is asked for with this
// thread's input joined to the foreground window's (the usual way past the lock). Call it on h's own thread.
// True: h is in front, with the keyboard.
inline bool bring_to_front(HWND h) {
  if (!h || !IsWindow(h)) return false;
  ShowWindow(h, IsIconic(h) ? SW_RESTORE : SW_SHOW);
  const HWND fg = GetForegroundWindow();
  const DWORD me = GetCurrentThreadId(), fg_thread = fg ? GetWindowThreadProcessId(fg, nullptr) : 0;
  const bool attached = fg_thread && fg_thread != me && AttachThreadInput(me, fg_thread, TRUE);
  SetWindowPos(h, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
  SetWindowPos(h, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
  BringWindowToTop(h);
  SetForegroundWindow(h);
  if (GetWindowThreadProcessId(h, nullptr) == me) SetFocus(h);
  if (attached) AttachThreadInput(me, fg_thread, FALSE);
  return GetForegroundWindow() == h;
}

// At the very start of main(): with --after-restart <pid>, wait (up to 8 s) for that Play RX to be gone, so that
// its adapters, port and log files are free. Returns why it was restarted ("" if it was not).
inline std::string after_restart(int argc, wchar_t **argv) {
  for (int i = 1; i + 1 < argc; i++)
    if (std::wstring(argv[i]) == L"--after-restart") {
      const DWORD pid = static_cast<DWORD>(std::wcstoul(argv[i + 1], nullptr, 10));
      if (HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid)) {
        WaitForSingleObject(h, 8000);
        CloseHandle(h);
      }
      Sleep(700);  // its WebView2 helper processes leave a moment after it (they hold the window's profile folder)
      const std::wstring w = detail::env(L"PLAYRX_RESTART_WHY");
      SetEnvironmentVariableW(L"PLAYRX_RESTART_WHY", nullptr);
      std::string why;
      for (wchar_t c : w) why.push_back(c < 128 ? static_cast<char>(c) : '?');
      return why.empty() ? "restarted" : why;
    }
  return "";
}

// Start watching (once the window and engine run). extra_args: arguments for the next Play RX, read when it is
// started (the low latency window's pilot and full screen).
inline void start(std::function<std::wstring()> extra_args) {
  detail::State &s = detail::st();
  if (s.started.exchange(true)) return;
  if (detail::env(L"PLAYRX_NO_WATCHDOG") == L"1") return;
  s.extra_args = std::move(extra_args);
  std::vector<wchar_t> exe(32768);
  const DWORD n = GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
  s.exe.assign(exe.data(), n);
  int argc = 0;
  if (LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc)) {
    for (int i = 1; i < argc; i++) {
      const std::wstring a = argv[i];
      if ((a == L"--after-restart" || a == L"--lowlat" || a == L"--app-pos" || a == L"--lowlat-pos") && i + 1 < argc) {
        i++;
        continue;
      }
      if (a == L"--lowlat-fs" || a == L"--app-fs") continue;
      s.args += L" " + detail::quote(a);
    }
    LocalFree(argv);
  }
  s.crash_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  SetUnhandledExceptionFilter(detail::on_exception);
  std::set_terminate(detail::on_terminate);
  std::signal(SIGABRT, detail::on_abort);
  std::thread(detail::loop).detach();
}

// Where power events go (the app's log); call before start()
inline void set_note(std::function<void(const char *)> f) { detail::st().note = std::move(f); }

// The window + engine thread is alive (its timers)
inline void beat() { detail::st().main_beat = mono_ms(); }

// Watch another thread: stalled_ms() says how long it has not moved (0 while fine or not running)
inline void watch(const std::string &name, std::function<int64_t()> stalled_ms, int64_t limit_ms) {
  detail::State &s = detail::st();
  std::lock_guard<std::mutex> l(s.m);
  s.watched.push_back({name, std::move(stalled_ms), limit_ms});
}

} // namespace arx::watchdog
#endif
