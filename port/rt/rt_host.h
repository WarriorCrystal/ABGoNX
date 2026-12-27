// Host-side runtime API: loader, guest heap, threads, host callbacks. (Not needed by generated code.)
#pragma once
#include <stdlib.h>
// An environment switch (ABGO_TRACE_...), looked up once: getenv scans the whole environment under a lock,
// far too slow for code that runs thousands of times a frame.
#define ENV_ON(name) __extension__({ static int env_on_ = -1; if (env_on_ < 0) env_on_ = getenv(name) != NULL; env_on_; })
#include "rt.h"

#ifdef __SWITCH__
// Switch: the guest space is one block of real memory (homebrew cannot map memory on demand), so everything
// sits low: the image (below 0xb00000), host callbacks, imports, then the heap from 16 MB to GUEST_SIZE.
#define IMPORT_BASE 0x00f00000u
#define HOSTFN_BASE 0x00e00000u
#define GUEST_SIZE  0x60000000u                  // 1.5 GB
#else
#define IMPORT_BASE 0xfff00000u                  // import i is "located" at IMPORT_BASE + 4*i
#define HOSTFN_BASE 0xffe00000u                  // host callbacks (JNI tables, OpenSL vtables...)
#endif
#define HOSTFN_MAX  4096
#define RETURN_MAGIC 0xffffff00u                 // lr value meaning "return to host"

typedef void (*HostFn)(Ctx *c);
u32 rt_hostfn(HostFn fn, const char *name);      // guest address that calls fn when the guest calls it

// One guest thread runs at a time (keeps ldrex/strex sequences atomic). Host code that blocks
// (mutex/cond waits, sleeps, reads) releases it around the blocking call.
void rt_gil_acquire(void);
void rt_gil_release(void);
void rt_mark_render_thread(void);          // this thread runs the game loop: others hand it the lock (rt.c)
void rt_gil_wait(s64 timeout_ns);               // release the lock until rt_gil_broadcast or timeout (-1: none)
void rt_gil_broadcast(void);
void rt_gil_wait_on(u32 key, s64 timeout_ns);   // the same, on the queue of a guest object (mutex, semaphore...)
void rt_gil_wake(u32 key);                      // wake the threads waiting on that object
void rt_bind_import(const char *name, HostFn fn); // host implementation for an imported function
void rt_set_errno(int e);
u32 rt_import_addr(const char *name);             // guest address bound to an import (data imports)
Ctx *rt_current(void);                           // this thread's guest context
void rt_set_current(Ctx *c);

int rt_init(const char *image_path, const char *imports_path);
u32 rt_guest_call(Ctx *c, u32 addr, int nargs, const u32 *args);
Ctx *rt_new_ctx(u32 stack_size);
void rt_free_ctx(Ctx *c, u32 stack);      // stack = the block rt_new_ctx allocated (its lowest address)
u32 g_malloc(u32 size);
void g_free(u32 p);
u32 g_strdup_host(const char *s);
void rt_debug_dump(void);                       // print each thread's last import
u64 rt_debug_calls(void);
void rt_crash_report(void);                      // print the current guest thread's state
void rt_backtrace(Ctx *c);                      // heuristic guest backtrace to stderr
void profile_start(void);                       // ABGO_PROFILE: sample stalls (host/profile.c)
void profile_frame(void);
