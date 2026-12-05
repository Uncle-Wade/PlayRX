// Windows power management for live video (header only; nothing on other systems).
//
//  - keep_awake(true) while any receiver is watching video: the PC neither sleeps nor turns its screen off, on battery
//    as on the charger (a power request: system and display required, as a video player makes). Closing the lid or
//    pressing the power button still does what Windows is set to do for them.
//  - Power throttling ("EcoQoS", Windows 10 1709 and later): Windows runs a process it judges unimportant, such as one
//    whose window is in the background, at a lower clock, on battery above all; the radio's threads then fall behind
//    the stream and the picture breaks up. high_qos_thread() takes the calling thread out of it for good (the USB,
//    DSP and decoding threads), and keep_awake() the whole process while video is on (and gives Windows its say back
//    after).
//
// The calls are looked up at run time (kernel32), so the program still starts on a Windows without them, and the
// types are this file's own, so it builds whatever Windows version the headers are set for.
#pragma once
#ifdef _WIN32
#include <windows.h>

namespace arx::power {
namespace detail {
struct ThrottlingState {  // PROCESS_POWER_THROTTLING_STATE / THREAD_POWER_THROTTLING_STATE
  ULONG Version, ControlMask, StateMask;
};
constexpr int kThreadPowerThrottling = 3;   // THREAD_INFORMATION_CLASS
constexpr int kProcessPowerThrottling = 4;  // PROCESS_INFORMATION_CLASS
constexpr ULONG kExecutionSpeed = 0x1, kIgnoreTimerResolution = 0x4;
struct ReasonContext {  // REASON_CONTEXT, simple string
  ULONG Version;
  DWORD Flags;
  union {
    struct {
      HMODULE module;
      ULONG id, count;
      LPWSTR *strings;
    } detailed;
    LPWSTR simple;
  } reason;
};
constexpr int kDisplayRequired = 0, kSystemRequired = 1;  // POWER_REQUEST_TYPE
using SetInfo = BOOL(WINAPI *)(HANDLE, int, LPVOID, DWORD);
using CreateRequest = HANDLE(WINAPI *)(ReasonContext *);
using SetRequest = BOOL(WINAPI *)(HANDLE, int);
template <class F> inline F k32(const char *name) {
  return reinterpret_cast<F>(reinterpret_cast<void *>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), name)));
}
}  // namespace detail

// The calling thread: never throttled.
inline void high_qos_thread() {
  static const auto set = detail::k32<detail::SetInfo>("SetThreadInformation");
  if (!set) return;
  detail::ThrottlingState s{1, detail::kExecutionSpeed, 0};
  set(GetCurrentThread(), detail::kThreadPowerThrottling, &s, sizeof s);
}

// While on: no sleep, no screen off, the process not throttled. Call from one thread (the app's tick), as often as
// liked: only a change does anything.
inline void keep_awake(bool on) {
  static bool now = false;
  static HANDLE req = nullptr;
  if (on == now) return;
  now = on;
  static const auto create = detail::k32<detail::CreateRequest>("PowerCreateRequest");
  static const auto set = detail::k32<detail::SetRequest>("PowerSetRequest");
  static const auto clear = detail::k32<detail::SetRequest>("PowerClearRequest");
  if (!req && create) {
    static wchar_t why[] = L"Play RX is showing live video";
    detail::ReasonContext rc{};
    rc.Version = 0;  // POWER_REQUEST_CONTEXT_VERSION
    rc.Flags = 0x1;  // POWER_REQUEST_CONTEXT_SIMPLE_STRING
    rc.reason.simple = why;
    req = create(&rc);
    if (req == INVALID_HANDLE_VALUE) req = nullptr;
  }
  if (req && set && clear) {
    for (int t : {detail::kSystemRequired, detail::kDisplayRequired}) on ? set(req, t) : clear(req, t);
  }
  // (as well: the older way, held by the calling thread)
  SetThreadExecutionState(on ? ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED : ES_CONTINUOUS);
  static const auto info = detail::k32<detail::SetInfo>("SetProcessInformation");
  if (info) {
    detail::ThrottlingState s{1, on ? detail::kExecutionSpeed | detail::kIgnoreTimerResolution : 0, 0};
    info(GetCurrentProcess(), detail::kProcessPowerThrottling, &s, sizeof s);
  }
}
}  // namespace arx::power
#else
namespace arx::power {
inline void high_qos_thread() {}
inline void keep_awake(bool) {}
}  // namespace arx::power
#endif
