// stderr_log.h's reader (src/platform/stderr_log.h): how it cuts what comes through the pipe into lines and stamps
// them, with the pipe's reads split anywhere. Runs on Linux and macOS: fake/ stands in for <windows.h> and <io.h>
// (CMake puts it after the system's headers, so only those two come from it). windows_test.cpp runs the real thing.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>
#include <vector>
// (the C++ library's headers are in, without _WIN32; stderr_log.h's Windows part comes in with it)
#define _WIN32 1
#include "stderr_log.h"
#undef _WIN32

namespace {
int fails = 0;
void check(const char *name, std::vector<std::string> chunks, const std::string &want) {
  g_chunks = std::move(chunks);
  g_next = 0;
  g_out.clear();
  arx::stderr_log::detail::reader(nullptr, nullptr);
  const bool ok = g_out == want;
  std::cout << (ok ? "ok   " : "FAIL ") << name << "\n";
  if (!ok) {
    std::cout << "  got:  [" << g_out << "]\n  want: [" << want << "]\n";
    fails++;
  }
}
} // namespace

int main() {
  const std::string T = "20:01:46.227 ";
  check("one line", {"stream: bank 5 dropped\n"}, T + "stream: bank 5 dropped\r\n");
  check("the line's first letter kept (the stamp's closing 0 once landed on it)", {"devourer [I] x\n"},
        T + "devourer [I] x\r\n");
  check("CR LF in, one CR LF out", {"a\r\nb\r\n"}, T + "a\r\n" + T + "b\r\n");
  check("a line split across reads", {"str", "eam: ba", "nk 7\nnext li", "ne\n"},
        T + "stream: bank 7\r\n" + T + "next line\r\n");
  check("an empty line", {"x\n\ny\n"}, T + "x\r\n" + T + "\r\n" + T + "y\r\n");
  check("no newline at the end (written when the pipe closes)", {"tail"}, T + "tail\r\n");
  const std::string longl(5000, 'z');
  check("a 5000-byte line: 2048 + 2048 + 904", {longl + "\n"},
        T + std::string(2048, 'z') + "\r\n" + T + std::string(2048, 'z') + "\r\n" + T + std::string(904, 'z') + "\r\n");
  const std::string exact(2048, 'q');
  check("exactly 2048 then a newline: the line, then an empty one", {exact + "\n"}, T + exact + "\r\n" + T + "\r\n");
  std::cout << (fails ? "FAILED\n" : "all passed\n");
  return fails ? 1 : 0;
}
