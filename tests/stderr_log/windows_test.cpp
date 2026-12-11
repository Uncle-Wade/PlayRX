// stderr_log.h for real, on Windows: stderr into the pipe and out to a file, each line stamped. Every way the radio
// libraries write is tried (fprintf in one go and in pieces, std::cerr, WriteFile on STD_ERROR_HANDLE) and a burst
// of 2000 lines, which must all arrive whole, stamped and in order. The results are printed to stdout (stderr is
// the thing under test).
#include "stderr_log.h"

#include <cstdio>
#include <fstream>
#include <iostream>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

namespace {
int fails = 0;
void check(bool ok, const std::string &what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) fails++;
}

std::vector<std::string> read_lines(const std::wstring &path) {
  std::vector<std::string> v;
  FILE *f = _wfopen(path.c_str(), L"rb");  // (shared: the logger still has it open)
  if (!f) return v;
  std::string all;
  char b[65536];
  for (size_t n; (n = std::fread(b, 1, sizeof b, f)) > 0;) all.append(b, n);
  std::fclose(f);
  size_t at = 0;
  for (size_t e; (e = all.find("\r\n", at)) != std::string::npos; at = e + 2) v.push_back(all.substr(at, e - at));
  if (at < all.size()) v.push_back(all.substr(at) + "<no CR LF at the end>");
  return v;
}
} // namespace

int main() {
  // the file: beside this program (in the build folder), made anew each run
  wchar_t exe[MAX_PATH];
  std::wstring path(exe, GetModuleFileNameW(nullptr, exe, MAX_PATH));
  path = path.substr(0, path.find_last_of(L"\\/") + 1) + L"stderr_log_test_output.txt";
  const bool started = arx::stderr_log::start(path);
  check(started, "start()");
  if (!started) return 1;

  std::fprintf(stderr, "1 fprintf(stderr)\n");
  std::fprintf(stderr, "2 a line written ");
  std::fprintf(stderr, "in three ");
  std::fprintf(stderr, "pieces\n");
  std::cerr << "3 std::cerr" << std::endl;
  const char raw[] = "4 WriteFile(GetStdHandle(STD_ERROR_HANDLE))\r\n";
  DWORD w = 0;
  WriteFile(GetStdHandle(STD_ERROR_HANDLE), raw, sizeof raw - 1, &w, nullptr);
  constexpr int kBurst = 2000;
  for (int i = 1; i <= kBurst; i++) std::fprintf(stderr, "5 burst line %d of %d\n", i, kBurst);
  std::fprintf(stderr, "6 last line\n");

  // the reader thread writes them out: wait for the last one (at most 10 s)
  std::vector<std::string> lines;
  for (int t = 0; t < 100; t++) {
    lines = read_lines(path);
    if (!lines.empty() && lines.back().find("6 last line") != std::string::npos) break;
    Sleep(100);
  }
  const std::regex stamp(R"(^\d\d:\d\d:\d\d\.\d\d\d (.*)$)");
  std::vector<std::string> text;
  int unstamped = 0;
  for (const auto &l : lines) {
    std::smatch m;
    if (std::regex_match(l, m, stamp)) text.push_back(m[1]);
    else unstamped++;
  }
  check(lines.size() == static_cast<size_t>(4 + kBurst + 1),
        "every line arrived (" + std::to_string(lines.size()) + " of " + std::to_string(4 + kBurst + 1) + ")");
  check(unstamped == 0, "every line stamped HH:MM:SS.mmm (" + std::to_string(unstamped) + " not)");
  check(text.size() > 3 && text[0] == "1 fprintf(stderr)", "fprintf(stderr)");
  check(text.size() > 3 && text[1] == "2 a line written in three pieces", "a line written in pieces comes out whole");
  check(text.size() > 3 && text[2] == "3 std::cerr", "std::cerr");
  check(text.size() > 3 && text[3] == "4 WriteFile(GetStdHandle(STD_ERROR_HANDLE))", "WriteFile on STD_ERROR_HANDLE");
  bool order = text.size() >= static_cast<size_t>(4 + kBurst);
  for (int i = 1; order && i <= kBurst; i++)
    order = text[3 + i] == "5 burst line " + std::to_string(i) + " of " + std::to_string(kBurst);
  check(order, "a burst of 2000 lines, whole and in order");
  check(!text.empty() && text.back() == "6 last line", "the last line");
  if (fails) std::printf("the file: %ls\n", path.c_str());
  std::printf("%s\n", fails ? "FAILED" : "all passed");
  std::fflush(stdout);
  return fails ? 1 : 0;
}
