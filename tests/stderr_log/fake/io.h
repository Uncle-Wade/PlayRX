// A stand-in for Windows' <io.h> (and the two <fcntl.h> flags it goes with) for reader_test.cpp: start() compiles
// against these but is not run.
#pragma once
#include <cstdint>
#include <cstdio>
#define _O_WRONLY 1
#define _O_BINARY 2
inline int _open_osfhandle(intptr_t, int) { return -1; }
inline int _fileno(FILE *) { return 2; }
inline int _dup2(int, int) { return 0; }
inline int _close(int) { return 0; }
inline intptr_t _get_osfhandle(int) { return 0; }
inline FILE *_wfreopen(const wchar_t *, const wchar_t *, FILE *) { return nullptr; }
