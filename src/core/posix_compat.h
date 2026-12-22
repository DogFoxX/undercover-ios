#pragma once
// Lets the core build on Windows for desktop tests; iOS uses real POSIX.
#ifdef _WIN32
#define _CRT_SECURE_NO_WARNINGS
#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <windows.h>
#undef min
#undef max
typedef long long ssize_t;
#define O_RDONLY (_O_RDONLY | _O_BINARY)
#define open _open
#define close _close
#define unlink _unlink
#define ftello _ftelli64
#define stat _stat64
#define fstat _fstat64
#define strcasecmp _stricmp
#define strncasecmp _strnicmp
inline ssize_t pread(int fd, void* buf, size_t n, long long off) {
  HANDLE h = (HANDLE)_get_osfhandle(fd);
  OVERLAPPED ov{};
  ov.Offset = (DWORD)off;
  ov.OffsetHigh = (DWORD)(off >> 32);
  DWORD got = 0;
  if (!ReadFile(h, buf, (DWORD)(n > 0x40000000 ? 0x40000000 : n), &got, &ov)) return -1;
  return (ssize_t)got;
}
inline struct tm* localtime_r(const time_t* t, struct tm* out) { return localtime_s(out, t) == 0 ? out : nullptr; }
#define off_t long long
#else
#include <fcntl.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
