// Host OS differences for the platform layer: Windows CRT names vs POSIX (Linux, Switch, Android).
#pragma once
#include <fcntl.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <io.h>
#include <direct.h>
#define h_mkdir(p) _mkdir(p)
#else
#include <unistd.h>
#include <strings.h>
#ifndef O_BINARY
#define O_BINARY 0
#endif
#define _fileno fileno
#define _open open
#define _close close
#define _read read
#define _write write
#define _lseek lseek
#define _tell(fd) lseek(fd, 0, SEEK_CUR)
#define _chsize ftruncate
#define _rmdir rmdir
#define _unlink unlink
#define _access access
#define _fdopen fdopen
#define _stricmp strcasecmp
#define _strnicmp strncasecmp
#define _stat64 stat
#define _fstat64 fstat
#define _S_IFDIR S_IFDIR
#define h_mkdir(p) mkdir(p, 0755)
#endif

// Monotonic time since boot, in ns. On Switch, newlib's CLOCK_MONOTONIC is wall-clock time (~1.8e9 s), which
// the game (Android: uptime) would turn into floats with 128 s of precision; use the system tick instead.
#include <stdint.h>
#include <time.h>
#ifdef __SWITCH__
#include <switch.h>
static inline uint64_t host_mono_ns(void) { return armTicksToNs(armGetSystemTick()); }
#else
static inline uint64_t host_mono_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec; }
#endif

// Horizon does not time-slice threads of equal priority, and libnx starts every thread on the process's default
// core: a busy thread would starve the others there. Spread them over the three application cores (0-2),
// letting the kernel move them among those. core < 0: round robin. No-op elsewhere.
#ifdef __SWITCH__
static inline void host_thread_core(int core) {
    static volatile int next;
    if (core < 0) core = __atomic_fetch_add(&next, 1, __ATOMIC_RELAXED) % 3;
    svcSetThreadCoreMask(threadGetCurHandle(), core, 0x7);
}
#else
static inline void host_thread_core(int core) { (void)core; }
#endif
