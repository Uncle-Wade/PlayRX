// A stand-in for <windows.h> with just what stderr_log.h's reader uses, so reader_test.cpp runs on Linux and macOS:
// ReadFile hands out the test's chunks (at most n bytes each call, as the real one), WriteFile collects the output,
// GetLocalTime is fixed at 20:01:46.227.
#pragma once
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
typedef void *HANDLE;
typedef unsigned long DWORD;
typedef unsigned short WORD;
typedef int BOOL;
struct SYSTEMTIME {
  WORD wYear, wMonth, wDayOfWeek, wDay, wHour, wMinute, wSecond, wMilliseconds;
};
#define THREAD_PRIORITY_ABOVE_NORMAL 1
#define INVALID_HANDLE_VALUE ((HANDLE)-1)
#define GENERIC_WRITE 0
#define FILE_SHARE_READ 0
#define FILE_SHARE_WRITE 0
#define CREATE_ALWAYS 0
#define FILE_ATTRIBUTE_NORMAL 0
#define STD_ERROR_HANDLE 0
inline std::vector<std::string> g_chunks;
inline size_t g_next = 0;
inline std::string g_out;
inline BOOL ReadFile(HANDLE, void *b, DWORD n, DWORD *got, void *) {
  if (g_next >= g_chunks.size()) {
    *got = 0;
    return 0;
  }
  std::string &c = g_chunks[g_next];
  const size_t k = c.size() < n ? c.size() : n;
  std::memcpy(b, c.data(), k);
  *got = static_cast<DWORD>(k);
  c.erase(0, k);
  if (c.empty()) g_next++;
  return 1;
}
inline BOOL WriteFile(HANDLE, const void *b, DWORD n, DWORD *w, void *) {
  g_out.append(static_cast<const char *>(b), n);
  *w = n;
  return 1;
}
inline void GetLocalTime(SYSTEMTIME *t) { *t = {2026, 12, 4, 10, 20, 1, 46, 227}; }
inline BOOL SetThreadPriority(HANDLE, int) { return 1; }
inline HANDLE GetCurrentThread() { return nullptr; }
inline BOOL CloseHandle(HANDLE) { return 1; }
// start() is compiled but not run here (windows_test.cpp runs it on Windows)
inline HANDLE CreateFileW(...) { return nullptr; }
inline BOOL CreatePipe(...) { return 0; }
inline BOOL SetStdHandle(...) { return 1; }
