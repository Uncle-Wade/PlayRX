// The watchdog (src/platform/watchdog.h) for real, on Windows. Copies of this program crash, freeze or throw on
// purpose; the watchdog must start each one again with why and the arguments the next copy needs (the low latency
// window's --lowlat ..., --after-restart <pid>). A copy that runs fine past the freeze limit must be left alone, and a
// crash past the restart budget must not come back. The cases run side by side: about 20 s in all.
//   watchdog_tests                 every case
//   watchdog_tests child <mode>    one copy (the cases start these): crash, hang, throw or fine
// A restarted copy writes what it was given to the file named in PLAYRX_WD_TEST_OUT and ends.
#include "watchdog.h"

#include <cstdio>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {
std::wstring self() {
  std::vector<wchar_t> b(32768);
  return std::wstring(b.data(), GetModuleFileNameW(nullptr, b.data(), static_cast<DWORD>(b.size())));
}

std::wstring env(const wchar_t *name) {
  wchar_t b[1024];
  const DWORD n = GetEnvironmentVariableW(name, b, 1024);
  return n > 0 && n < 1024 ? std::wstring(b, n) : std::wstring();
}

// one copy, as Play RX runs: the watchdog on, beats from the "engine", then what the mode says
int child(const std::wstring &mode) {
  arx::watchdog::start([] { return std::wstring(L" --lowlat 2 --lowlat-fs"); });
  for (int i = 0; i < 6; i++) {
    arx::watchdog::beat();
    Sleep(250);
  }
  if (mode == L"hang")
    for (;;) Sleep(1000);
  if (mode == L"crash") {
    volatile int *p = nullptr;
    *p = 1;
  }
  if (mode == L"throw") {
    std::thread([] { throw std::runtime_error("test exception"); }).detach();
    for (;;) {
      arx::watchdog::beat();
      Sleep(200);
    }
  }
  if (mode == L"fine") {  // beating for 12 s, past the 10 s freeze limit
    for (int i = 0; i < 48; i++) {
      arx::watchdog::beat();
      Sleep(250);
    }
    return 7;
  }
  return 0;
}

struct Case {
  const char *name;
  const wchar_t *mode;
  bool budget_spent;       // PLAYRX_RESTARTS says 5 restarts already, just now
  const char *want_why;    // a restart with this in its reason; nullptr: no restart
  DWORD want_exit;         // the first copy's exit code (0: not checked)
  std::wstring out;        // where the restarted copy writes
  HANDLE proc = nullptr;
  DWORD exit = 0;
  bool exited = false;
};

std::string read_file(const std::wstring &path) {
  std::string s;
  if (FILE *f = _wfopen(path.c_str(), L"rb")) {
    char b[4096];
    for (size_t n; (n = std::fread(b, 1, sizeof b, f)) > 0;) s.append(b, n);
    std::fclose(f);
  }
  return s;
}

int run_all() {
  const std::wstring exe = self();
  std::vector<Case> cases = {
      {"a crash (a bad pointer)", L"crash", false, "Play RX crashed (exception 0x", 3, {}},
      {"a freeze (no beat for 10 s)", L"hang", false, "Play RX froze (its window and engine did not move for", 4, {}},
      {"an exception nothing catches", L"throw", false, "uncaught exception: test exception", 3, {}},
      {"running fine past the freeze limit: left alone", L"fine", false, nullptr, 7, {}},
      {"a crash with the restart budget spent: not started again", L"crash", true, nullptr, 0, {}},
  };
  wchar_t tmp[MAX_PATH];
  GetTempPathW(MAX_PATH, tmp);
  const int64_t now_s = static_cast<int64_t>(GetTickCount64() / 1000);
  for (size_t i = 0; i < cases.size(); i++) {
    Case &c = cases[i];
    c.out = std::wstring(tmp) + L"playrx-watchdog-test-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
            std::to_wstring(i) + L".txt";
    DeleteFileW(c.out.c_str());
    // (each copy gets its own environment: these are copied into it at CreateProcess)
    SetEnvironmentVariableW(L"PLAYRX_WD_TEST_OUT", c.out.c_str());
    SetEnvironmentVariableW(L"PLAYRX_RESTART_WHY", nullptr);
    SetEnvironmentVariableW(L"PLAYRX_NO_WATCHDOG", nullptr);
    SetEnvironmentVariableW(L"PLAYRX_RESTARTS", c.budget_spent ? (L"5 " + std::to_wstring(now_s)).c_str() : nullptr);
    std::wstring cmd = L"\"" + exe + L"\" child " + c.mode;
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(0);
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), buf.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
      std::printf("FAIL %s: could not start a copy (error %lu)\n", c.name, GetLastError());
      return 1;
    }
    CloseHandle(pi.hThread);
    c.proc = pi.hProcess;
  }
  SetEnvironmentVariableW(L"PLAYRX_RESTARTS", nullptr);

  // every first copy ends within 25 s (a freeze: 10 s, then the watchdog's next pass)
  const ULONGLONG t0 = GetTickCount64();
  for (Case &c : cases) {
    const ULONGLONG spent = GetTickCount64() - t0;
    const DWORD left = spent < 25000 ? static_cast<DWORD>(25000 - spent) : 0;
    c.exited = WaitForSingleObject(c.proc, left) == WAIT_OBJECT_0;
    if (!c.exited) TerminateProcess(c.proc, 99);
    GetExitCodeProcess(c.proc, &c.exit);
    CloseHandle(c.proc);
  }
  // a restarted copy waits for the old one to be gone, then 0.7 s, then writes: give them all 5 s more
  Sleep(5000);

  int fails = 0;
  for (const Case &c : cases) {
    const std::string got = read_file(c.out);
    std::string problem;
    if (!c.exited) problem = "the first copy did not end by itself within 25 s";
    else if (c.want_exit && c.exit != c.want_exit)
      problem = "the first copy ended with " + std::to_string(c.exit) + ", not " + std::to_string(c.want_exit);
    else if (!c.want_why && !got.empty()) problem = "it was started again: " + got;
    else if (c.want_why && got.empty()) problem = "it was not started again";
    else if (c.want_why && got.find(c.want_why) == std::string::npos) problem = "the reason is wrong: " + got;
    else if (c.want_why && got.find("(restart 1 of at most 5 in 120 s)") == std::string::npos)
      problem = "the restart count is missing: " + got;
    else if (c.want_why && got.find("--lowlat 2 --lowlat-fs --after-restart ") == std::string::npos)
      problem = "the next copy's arguments are wrong: " + got;
    std::printf("%s %s\n", problem.empty() ? "ok  " : "FAIL", c.name);
    if (!problem.empty()) {
      std::printf("     %s\n", problem.c_str());
      fails++;
    }
    DeleteFileW(c.out.c_str());
  }
  std::printf("%s\n", fails ? "FAILED" : "all passed");
  return fails ? 1 : 0;
}
} // namespace

int main() {
  int argc = 0;
  wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  const std::string why = arx::watchdog::after_restart(argc, argv);
  if (!why.empty()) {  // a restarted copy: what it was given, for the case to check
    if (FILE *f = _wfopen(env(L"PLAYRX_WD_TEST_OUT").c_str(), L"wb")) {
      std::fprintf(f, "why: %s\nargs:", why.c_str());
      for (int i = 1; i < argc; i++) std::fprintf(f, " %ls", argv[i]);
      std::fprintf(f, "\n");
      std::fclose(f);
    }
    return 0;
  }
  if (argc >= 3 && std::wstring(argv[1]) == L"child") return child(argv[2]);
  return run_all();
}
