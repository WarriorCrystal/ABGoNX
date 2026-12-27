// ABGO runtime: guest memory, image loading, import binding, heap, call dispatch.
#define IMPORT_NAMES
#define RT_GMEM_DEFINE   // the one place g_mem is assigned (rt.h)
#include "rt.h"
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <pthread.h>
#include <sched.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#elif defined(__SWITCH__)
#include <switch.h>
#include <malloc.h>
#else
#include <sys/mman.h>
#endif

u8 *g_mem;

void rt_debug_ring(Ctx *c);
Ctx *rt_current(void);
static void fatal(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    fprintf(stderr, "[rt] FATAL: "); vfprintf(stderr, fmt, ap); fputc('\n', stderr);
    va_end(ap);
    Ctx *c = rt_current();
    if (c) {                                   // registers that point at text (file names, keys, messages)
        for (int r = 0; r <= 12; r++) {
            u32 a = R(c, r), n = 0;
            if (a < 0x10000 || a >= 0x30000000u) continue;
            while (n < 120 && MRD1(a + n) >= 0x20 && MRD1(a + n) < 0x7f) n++;
            if (n >= 4 && MRD1(a + n) == 0) fprintf(stderr, "  r%d -> \"%.*s\"\n", r, (int)n, (const char *)G(a));
        }
    }
    rt_debug_ring(c);
    fflush(stderr);
    abort();
}

// ---------------------------------------------------------------- guest address space
static void commit(u32 addr, u32 size) {
    u32 a = addr & ~0xffffu, e = (u32)(((u64)addr + size + 0xffff) & ~0xffffull);
#ifdef _WIN32
    if (!VirtualAlloc(g_mem + a, (SIZE_T)(e - a), MEM_COMMIT, PAGE_READWRITE)) fatal("commit %08x+%x failed", addr, size);
#elif defined(__SWITCH__)
    (void)a; (void)e;                          // the whole block is real memory already
    if ((u64)addr + size > GUEST_SIZE) fatal("guest address %08x+%x outside the %x byte block", addr, size, GUEST_SIZE);
#else
    if (mprotect(g_mem + a, e - a, PROT_READ | PROT_WRITE)) fatal("commit %08x+%x failed", addr, size);
#endif
}

static int reserve_space(void) {
#ifdef _WIN32
    g_mem = VirtualAlloc(NULL, 0x100000000ull, MEM_RESERVE, PAGE_NOACCESS);
#elif defined(__SWITCH__)
    // One block from the C heap (libnx gives the application's memory to the heap); heap pages start zeroed.
    g_mem = memalign(0x10000, GUEST_SIZE);
    if (!g_mem) { fprintf(stderr, "[rt] cannot allocate the %u MB guest block\n", GUEST_SIZE >> 20); return 0; }
    memset(g_mem, 0, 0x01000000u);              // image, imports: make sure (the heap is zeroed by the kernel)
    fprintf(stderr, "[rt] guest space at %p, %u MB\n", g_mem, GUEST_SIZE >> 20);
#else
    g_mem = mmap(NULL, 0x100000000ull, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (g_mem == MAP_FAILED) g_mem = NULL;
#endif
    return g_mem != NULL;
}

// ---------------------------------------------------------------- guest heap
// Segregated free lists on top of a bump region. Each block has an 8-byte header {size, magic}.
#ifdef __SWITCH__
#define HEAP_BASE 0x01000000u
#define HEAP_END  GUEST_SIZE
#else
#define HEAP_BASE 0x10000000u
#define HEAP_END  0xf0000000u
#endif
#define HDR 8u
#define MAGIC_USED 0xa110ca7eu
#define MAGIC_FREE 0xf4eeb10cu
static u32 heap_top = HEAP_BASE, heap_committed = HEAP_BASE;
static u32 free_small[129];          // sizes 16..2048 in 16-byte steps
static u32 free_large;               // first-fit list for bigger blocks (link stored at +HDR)

static u32 bump(u32 total) {
    u32 p = heap_top;
    if ((u64)p + total > HEAP_END) fatal("guest heap exhausted");
    heap_top += total;
    if (heap_top > heap_committed) {
        u32 grow = ((heap_top - heap_committed) + 0xffffff) & ~0xffffffu;   // 16 MB steps
        commit(heap_committed, grow);
        heap_committed += grow;
    }
    return p;
}

u32 g_malloc(u32 size) {
    u32 need = (size + 15) & ~15u;
    if (need == 0) need = 16;
    u32 blk;
    if (need <= 2048) {
        u32 *head = &free_small[need / 16];
        if (*head) { blk = *head; *head = MRD4(blk + HDR); }
        else blk = bump(need + HDR + 8) + 8;            // +8 keeps payload 16-byte aligned
    } else {
        u32 prev = 0, cur = free_large;
        blk = 0;
        while (cur) {
            u32 sz = MRD4(cur), next = MRD4(cur + HDR);
            if (sz >= need && sz <= need * 2) {
                if (prev) MWR4(prev + HDR, next); else free_large = next;
                blk = cur; need = sz; break;
            }
            prev = cur; cur = next;
        }
        if (!blk) blk = bump(need + HDR + 8) + 8;
    }
    MWR4(blk, need);
    MWR4(blk + 4, MAGIC_USED);
    return blk + HDR;
}

void g_free(u32 p) {
    if (!p) return;
    u32 blk = p - HDR, sz = MRD4(blk);
    if (MRD4(blk + 4) != MAGIC_USED) fatal("free of bad pointer %08x", p);
    MWR4(blk + 4, MAGIC_FREE);
    if (sz <= 2048) { MWR4(blk + HDR, free_small[sz / 16]); free_small[sz / 16] = blk; }
    else { MWR4(blk + HDR, free_large); free_large = blk; }
}

static u32 g_usable(u32 p) { return MRD4(p - HDR); }

u32 g_strdup_host(const char *s) {
    u32 n = (u32)strlen(s) + 1, p = g_malloc(n);
    memcpy(G(p), s, n);
    return p;
}

// ---------------------------------------------------------------- dispatch
// run-time overrides of indirect-call targets (debugging: wrap a virtual method without regenerating)
static struct { u32 addr; GuestFn fn; } g_override[8];
static int g_noverride;
void rt_override(u32 addr, GuestFn fn) { if (g_noverride < 8) { g_override[g_noverride].addr = addr & ~1u; g_override[g_noverride++].fn = fn; } }
static GuestFn lookup_slow(u32 addr) {
    for (int i = 0; i < g_noverride; i++) if (g_override[i].addr == addr) return g_override[i].fn;
    unsigned lo = 0, hi = g_functab_count;
    while (lo < hi) {
        unsigned mid = (lo + hi) / 2;
        if (g_functab[mid].addr < addr) lo = mid + 1; else hi = mid;
    }
    return lo < g_functab_count && g_functab[lo].addr == addr ? g_functab[lo].fn : NULL;
}
// Indirect calls (virtual methods, function pointers) look their target up in a hash table filled on first
// use: one or two probes instead of a binary search over every function. Overrides (debugging) must be set
// at start-up, before the first indirect call to their address.
#define FH_BITS 16
static struct FH { u32 addr; GuestFn fn; } g_fh[1u << FH_BITS];
static pthread_mutex_t g_fh_lock = PTHREAD_MUTEX_INITIALIZER;
GuestFn rt_lookup(u32 addr) {
    addr &= ~1u;
    if (ENV_ON("ABGO_SLOW_LOOKUP")) return lookup_slow(addr);
    for (u32 i = (addr * 2654435761u) >> (32 - FH_BITS), n = 0; n < 8; i = (i + 1) & ((1u << FH_BITS) - 1), n++) {
        u32 a = __atomic_load_n(&g_fh[i].addr, __ATOMIC_ACQUIRE);
        if (a == addr) return g_fh[i].fn;
        if (!a) break;
    }
    GuestFn f = lookup_slow(addr);
    if (!f || !addr) return f;
    pthread_mutex_lock(&g_fh_lock);           // threads outside the guest lock (audio) also call through here
    for (u32 i = (addr * 2654435761u) >> (32 - FH_BITS), n = 0; n < 8; i = (i + 1) & ((1u << FH_BITS) - 1), n++) {
        if (g_fh[i].addr == addr) break;
        if (!g_fh[i].addr) { g_fh[i].fn = f; __atomic_store_n(&g_fh[i].addr, addr, __ATOMIC_RELEASE); break; }
    }                                          // a full run of 8: not cached, still correct
    pthread_mutex_unlock(&g_fh_lock);
    return f;
}

typedef void (*ImportFn)(Ctx *c);
static int import_index(const char *name);
static ImportFn g_import_impl[IMP_COUNT];
static u32 g_import_addr[IMP_COUNT];

// per-context debug info (index kept in Ctx.depth): last import and its return address
typedef struct { Ctx *c; int imp; u32 lr; volatile int inside; volatile u64 calls;
                 struct { int imp; u32 lr, r0, r1; } ring[32]; } DbgInfo;
static DbgInfo g_dbg[256];
static int g_ndbg;

// lock handover state (see rt_gil_acquire)
static volatile int g_render_waiting, g_render_in_wait, g_render_timed, g_render_wq, g_gil_waiters;
static volatile u32 g_gil_gen;
static volatile u64 g_render_deadline, g_hold_since;
static _Thread_local int t_render, t_imp_depth, t_imp_tick;
static void gil_maybe_yield(void);
static u64 gil_now(void);
static u64 g_held_ns[2];                // time the lock was held: [0] by the render thread, [1] by the others
static int g_imp_timing = -1;
static u64 g_imp_ns[IMP_COUNT]; static u32 g_imp_n[IMP_COUNT];
void rt_import_time_report(u64 frames, u64 wall_ns) {   // the render thread's time since the last report
    static const char *const waits[] = {"glClear", "eglSwapBuffers", "pthread_cond_wait", "pthread_cond_timedwait",
        "sem_wait", "usleep", "nanosleep", "sleep", "ALooper_pollAll", "ALooper_pollOnce", NULL};
    u64 calls = 0, wait = 0;
    for (int i = 0; i < IMP_COUNT; i++) {
        if (!g_imp_ns[i]) continue;
        int w = 0; for (int k = 0; waits[k]; k++) if (!strcmp(g_import_names[i], waits[k])) w = 1;
        if (w) wait += g_imp_ns[i]; else calls += g_imp_ns[i];
    }
    if (frames && wall_ns > calls + wait)
        fprintf(stderr, "[hitch]   render thread per frame: game code %.1f ms, GL and system calls %.1f ms, waiting %.1f ms (vsync, lock)\n",
                (wall_ns - calls - wait) / 1e6 / frames, calls / 1e6 / frames, wait / 1e6 / frames);
    for (int k = 0; k < 6; k++) {
        int best = -1;
        for (int i = 0; i < IMP_COUNT; i++) if (g_imp_ns[i] && (best < 0 || g_imp_ns[i] > g_imp_ns[best])) best = i;
        if (best < 0 || g_imp_ns[best] < 5000000u) break;
        fprintf(stderr, "[hitch]   render thread in %s: %u calls, %.1f ms\n", g_import_names[best], g_imp_n[best], g_imp_ns[best] / 1e6);
        g_imp_ns[best] = 0;
    }
    memset(g_imp_ns, 0, sizeof g_imp_ns); memset(g_imp_n, 0, sizeof g_imp_n);
    // the guest threads run one at a time: this is the game's CPU time a frame, whichever core it ran on
    if (frames) fprintf(stderr, "[hitch]   game lock held per frame: render thread %.1f ms, other threads %.1f ms\n",
                        g_held_ns[0] / 1e6 / frames, g_held_ns[1] / 1e6 / frames);
    g_held_ns[0] = g_held_ns[1] = 0;
}
void rt_import(Ctx *c, int idx) {
    if (g_imp_timing < 0) g_imp_timing = getenv("ABGO_TRACE_HITCH") != NULL;
    if (!g_import_impl[idx]) fatal("import %s is not implemented (lr=%08x)", g_import_names[idx], R(c, 14));
    DbgInfo *d = &g_dbg[c->depth & 255];
    d->imp = idx; d->lr = R(c, 14); d->inside = 1;
    { int k = (int)(d->calls & 31); d->ring[k].imp = idx; d->ring[k].lr = R(c, 14); d->ring[k].r0 = R(c, 0); d->ring[k].r1 = R(c, 1); }
    d->calls++;
    static int trace = -1;
    if (trace < 0) trace = getenv("ABGO_TRACE_IMPORTS") != NULL;
    if (trace) fprintf(stderr, "[imp %u] %s(%08x, %08x, %08x) lr=%08x\n", c->depth, g_import_names[idx], R(c, 0), R(c, 1), R(c, 2), R(c, 14));
    // the handover check (gil_maybe_yield) reads the clock: only when it can matter, and on the render
    // thread only every 64th call (its limit is 50 ms)
    if (!t_imp_depth && (t_render ? g_gil_waiters > 0 && !(++t_imp_tick & 63) : g_render_waiting | g_render_timed))
        gil_maybe_yield();
    t_imp_depth++;
    static int slow = -1;
    if (slow < 0) slow = getenv("ABGO_TRACE_SLOW") != NULL;
    if (slow) {
        struct timespec a, b; clock_gettime(CLOCK_MONOTONIC, &a);
        g_import_impl[idx](c);
        clock_gettime(CLOCK_MONOTONIC, &b);
        double ms = (double)(b.tv_sec - a.tv_sec) * 1e3 + (double)(b.tv_nsec - a.tv_nsec) / 1e6;
        if (ms > 30) fprintf(stderr, "[perf] import %s took %.0f ms (lr=%08x, ctx %u)\n", g_import_names[idx], ms, d->lr, c->depth);
    } else if (t_render && g_imp_timing) {          // ABGO_TRACE_HITCH: where the render thread's time goes
        u64 t0 = gil_now(); g_import_impl[idx](c); g_imp_ns[idx] += gil_now() - t0; g_imp_n[idx]++;
    } else g_import_impl[idx](c);
    t_imp_depth--;
    d->inside = 0;
}

static void guest_backtrace(Ctx *c);
void rt_debug_dump(void) {
    for (int i = 0; i < g_ndbg; i++) {
        fprintf(stderr, "[rt] ctx %d: %llu imports, last %s from %08x%s\n", i, (unsigned long long)g_dbg[i].calls,
                g_dbg[i].calls ? g_import_names[g_dbg[i].imp] : "-", g_dbg[i].lr, g_dbg[i].inside ? " (inside)" : "");
        // a thread running guest code without calling out may be spinning: show where (racy, diagnostic only)
        if (g_dbg[i].calls && !g_dbg[i].inside && g_dbg[i].c) { guest_backtrace(g_dbg[i].c); rt_debug_ring(g_dbg[i].c); }
        else if (g_dbg[i].calls > 1000 && g_dbg[i].c && !strstr(g_import_names[g_dbg[i].imp], "wait")
                 && strcmp(g_import_names[g_dbg[i].imp], "eglSwapBuffers")) rt_debug_ring(g_dbg[i].c);   // busy in imports
    }
}
// heuristic backtrace: words on the guest stack that are return addresses (preceded by bl/blx)
static void guest_backtrace(Ctx *c) {
    u32 sp = RD4(c, REG_sp);
    fprintf(stderr, "[rt] guest backtrace (return addresses on the stack):\n  lr=%08x\n", R(c, 14));
    int n = 0;
    for (u32 a = sp; a < sp + 16384 && n < 32; a += 4) {
        u32 v = MRD4(a);
        if (v < 0x10004 || v >= 0x9f0000 || (v & 3)) continue;
        u32 w = MRD4(v - 4);
        if ((w & 0x0f000000) == 0x0b000000 || (w & 0xfe000000) == 0xfa000000 || (w & 0x0ffffff0) == 0x012fff30) {
            fprintf(stderr, "  %08x (sp+%x)\n", v, a - sp); n++;
        }
    }
}
void rt_backtrace(Ctx *c) { guest_backtrace(c); }
void rt_crash_report(void) { fprintf(stderr, "[rt] host crash in guest thread\n"); rt_debug_ring(rt_current()); fflush(stderr); }
void rt_debug_ring(Ctx *c) {
    if (!c) return;
    guest_backtrace(c);
    DbgInfo *d = &g_dbg[c->depth & 255];
    fprintf(stderr, "[rt] last imports of this thread (oldest first):\n");
    for (u64 i = d->calls > 32 ? d->calls - 32 : 0; i < d->calls; i++) {
        int k = (int)(i & 31);
        fprintf(stderr, "  %-28s r0=%08x r1=%08x lr=%08x\n", g_import_names[d->ring[k].imp], d->ring[k].r0, d->ring[k].r1, d->ring[k].lr);
    }
}
u64 rt_debug_calls(void) { u64 n = 0; for (int i = 0; i < g_ndbg; i++) n += g_dbg[i].calls; return n; }

static HostFn g_hostfn[HOSTFN_MAX];
static const char *g_hostfn_name[HOSTFN_MAX];
static unsigned g_hostfn_count;

u32 rt_hostfn(HostFn fn, const char *name) {
    for (unsigned i = 0; i < g_hostfn_count; i++) if (g_hostfn[i] == fn) return HOSTFN_BASE + 4 * i;
    if (g_hostfn_count == HOSTFN_MAX) fatal("too many host functions");
    g_hostfn[g_hostfn_count] = fn;
    g_hostfn_name[g_hostfn_count] = name;
    return HOSTFN_BASE + 4 * g_hostfn_count++;
}

// Linux ARM "kuser helpers": fixed addresses in the vector page that bionic code calls directly.
static _Thread_local u32 t_tls;     // guest TLS block for this thread (bionic slots)
static u32 guest_tls(void) { if (!t_tls) { t_tls = g_malloc(256); memset(G(t_tls), 0, 256); } return t_tls; }
static int kuser(Ctx *c, u32 addr) {
    switch (addr) {
    case 0xffff0fa0: return 1;                                          // __kuser_memory_barrier
    case 0xffff0fc0: {                                                  // __kuser_cmpxchg(old, new, ptr)
        u32 ptr = R(c, 2);
        int ok = MRD4(ptr) == R(c, 0);
        if (ok) MWR4(ptr, R(c, 1));
        SETR(c, 0, ok ? 0 : 1);
        WR1(c, REG_CY, ok);
        WR1(c, REG_ZR, ok);
        return 1;
    }
    case 0xffff0f60: {                                                  // __kuser_cmpxchg64(oldp, newp, ptr)
        u32 ptr = R(c, 2);
        int ok = MRD8(ptr) == MRD8(R(c, 0));
        if (ok) MWR8(ptr, MRD8(R(c, 1)));
        SETR(c, 0, ok ? 0 : 1);
        WR1(c, REG_CY, ok);
        return 1;
    }
    case 0xffff0fe0: SETR(c, 0, guest_tls()); return 1;              // __kuser_get_tls
    }
    return 0;
}

void rt_call(Ctx *c, u32 addr) {
    if (addr >= 0xffff0000u && kuser(c, addr)) return;
    if (addr >= IMPORT_BASE && addr < IMPORT_BASE + 4u * IMP_COUNT) { rt_import(c, (int)((addr - IMPORT_BASE) / 4)); return; }
    if (addr >= HOSTFN_BASE && addr < HOSTFN_BASE + 4u * g_hostfn_count) { g_hostfn[(addr - HOSTFN_BASE) / 4](c); return; }
    GuestFn f = rt_lookup(addr);
    if (!f) fatal("call to unknown address %08x (lr=%08x)", addr, R(c, 14));
    f(c);
}

// Indirect jump. A target that is a function start is a tail call. Otherwise it is a return written
// as a load into pc (e.g. "ldr pc,[sp],#4", which Ghidra marks as a jump): the C caller continues.
void rt_jump(Ctx *c, u32 addr) {
    if (addr == RETURN_MAGIC) return;
    if (addr >= 0xffff0000u || addr - HOSTFN_BASE < 0x200000u || rt_lookup(addr)) { rt_call(c, addr); return; }
    static int trace = -1;
    if (trace < 0) trace = getenv("ABGO_TRACE_RETJUMP") != NULL;
    if (trace) fprintf(stderr, "[rt] jump to %08x treated as return\n", addr);
}
int rt_sp_after_call(Ctx *c, u32 callee, u32 sp_before) {
    u32 sp = RD4(c, 0x54);
    if (c->unwind_pc) return 1;                                 // exception unwinding

    if (sp > sp_before && sp - sp_before <= 4096) return 1;     // callee popped our frame: return too
    fatal("function %08x returned with sp %08x, expected %08x (off by %d)", callee, sp, sp_before, (int)(sp - sp_before));
    return 0;
}
void rt_missing(Ctx *c, u32 addr) { (void)c; fatal("function %08x was not recompiled", addr); }
void rt_unimplemented(Ctx *c, const char *what) { (void)c; fatal("unimplemented p-code op %s", what); }
void rt_neon_unknown(Ctx *c, u32 w) { fatal("NEON instruction %08x not supported (lr=%08x)", w, R(c, 14)); }

// ---------------------------------------------------------------- threads
static pthread_mutex_t g_gil = PTHREAD_MUTEX_INITIALIZER;
static _Thread_local Ctx *t_ctx;
static pthread_cond_t g_sched = PTHREAD_COND_INITIALIZER;
#ifdef _WIN32
extern volatile unsigned long g_gil_owner_tid;
__declspec(dllimport) unsigned long __stdcall GetCurrentThreadId(void);
#define GIL_OWNER() (g_gil_owner_tid = GetCurrentThreadId())
#else
#define GIL_OWNER() ((void)0)
#endif
// Handing the lock over. Guest threads only give it up when they block (waits, sleeps, the frame swap,
// long reads), so a loading thread busy for a second froze the game's render thread for that second. Now,
// at an import call, a thread other than the render thread that has held the lock for 2 ms gives it up
// when the render thread wants it; the render thread gives it up after 50 ms if anyone is waiting.
static u64 gil_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (u64)t.tv_sec * 1000000000u + (u64)t.tv_nsec; }
static void got_gil(void) { g_gil_gen++; g_hold_since = gil_now(); GIL_OWNER(); }
static void gil_account(void) { if (g_imp_timing > 0) g_held_ns[!t_render] += gil_now() - g_hold_since; }   // before letting go
void rt_mark_render_thread(void) { t_render = 1; }
void rt_gil_acquire(void) {
    __atomic_add_fetch(&g_gil_waiters, 1, __ATOMIC_RELAXED);
    if (t_render) g_render_waiting = 1;
    pthread_mutex_lock(&g_gil);
    __atomic_sub_fetch(&g_gil_waiters, 1, __ATOMIC_RELAXED);
    if (t_render) g_render_waiting = 0;
    got_gil();
}
// Waiting. Guest mutexes, condition variables and semaphores wait on a queue chosen by their guest address
// (rt_gil_wait_on / rt_gil_wake): an unlock wakes only the threads waiting on that object, not every guest
// thread (the game has a dozen; on the console's slow cores each wake-up costs). Other waits (thread exit,
// events, pipes, timed polls) use the general queue: rt_gil_wait / rt_gil_broadcast.
#define WQ_N 128
static pthread_cond_t g_wq[WQ_N];
static int g_wq_waiting[WQ_N];                   // under the lock
static pthread_once_t g_wq_once = PTHREAD_ONCE_INIT;
static void wq_init(void) { for (int i = 0; i < WQ_N; i++) pthread_cond_init(&g_wq[i], NULL); }
static int wq_of(u32 key) { return (int)((key * 2654435761u) >> 25); }    // 0..127
static void gil_wait_cond(pthread_cond_t *cv, int wq, s64 timeout_ns) {
    if (t_render) {
        g_render_deadline = timeout_ns < 0 ? ~0ull : gil_now() + (u64)timeout_ns;
        g_render_wq = wq; g_render_timed = timeout_ns >= 0; g_render_in_wait = 1;
    }
    gil_account();
    if (timeout_ns < 0) pthread_cond_wait(cv, &g_gil);
    else {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        s64 ns = ts.tv_nsec + timeout_ns;
        ts.tv_sec += ns / 1000000000; ts.tv_nsec = ns % 1000000000;
        pthread_cond_timedwait(cv, &g_gil, &ts);
    }
    if (t_render) g_render_in_wait = g_render_timed = g_render_waiting = 0;
    got_gil();
}
void rt_gil_wait(s64 timeout_ns) { gil_wait_cond(&g_sched, -1, timeout_ns); }
void rt_gil_broadcast(void) {
    if (g_render_in_wait && g_render_wq < 0) g_render_waiting = 1;   // a woken render thread needs the lock to go on
    pthread_cond_broadcast(&g_sched);
}
void rt_gil_wait_on(u32 key, s64 timeout_ns) {
    pthread_once(&g_wq_once, wq_init);
    int q = wq_of(key);
    g_wq_waiting[q]++;
    gil_wait_cond(&g_wq[q], q, timeout_ns);
    g_wq_waiting[q]--;
}
void rt_gil_wake(u32 key) {
    if (ENV_ON("ABGO_WAKE_ALL")) {     // the old behaviour, for comparison: wake every waiting thread
        pthread_once(&g_wq_once, wq_init);
        for (int i = 0; i < WQ_N; i++) pthread_cond_broadcast(&g_wq[i]);
        rt_gil_broadcast(); return;
    }
    int q = wq_of(key);
    if (!g_wq_waiting[q]) return;
    if (g_render_in_wait && g_render_wq == q) g_render_waiting = 1;
    pthread_cond_broadcast(&g_wq[q]);
}
static void gil_maybe_yield(void) {
    u64 now = gil_now(), held = now - g_hold_since;
    int give;
    if (t_render) give = held > 50000000u && g_gil_waiters > 0;
    else give = held > 2000000u && (g_render_waiting || (g_render_timed && now >= g_render_deadline));
    if (!give) return;
    u32 gen = g_gil_gen;
    gil_account();
    pthread_mutex_unlock(&g_gil);
    while (g_gil_gen == gen && gil_now() - now < 1000000u) sched_yield();   // until someone takes it (1 ms at most)
    rt_gil_acquire();
}
void rt_gil_release(void) { gil_account(); pthread_mutex_unlock(&g_gil); }
Ctx *rt_current(void) { return t_ctx; }
void rt_set_current(Ctx *c) { t_ctx = c; }

Ctx *rt_new_ctx(u32 stack_size) {
    Ctx *c = calloc(1, sizeof(Ctx));
    int i = 0;
    while (i < g_ndbg && g_dbg[i].c) i++;               // reuse the entry of a thread that has ended
    if (i < 256) { if (i == g_ndbg) g_ndbg++; g_dbg[i].c = c; }
    c->depth = (u32)i;
    stack_size = (stack_size + 15) & ~15u;
    u32 stack = g_malloc(stack_size);
    WR4(c, REG_sp, stack + stack_size);
    return c;
}
void rt_free_ctx(Ctx *c, u32 stack) {
    if (c->depth < 256 && g_dbg[c->depth].c == c) memset(&g_dbg[c->depth], 0, sizeof g_dbg[0]);
    g_free(stack);
    free(c);
}

u32 rt_guest_call(Ctx *c, u32 addr, int nargs, const u32 *args) {
    // host callers keep using their own arguments afterwards: preserve r1-r3, r12, lr (r0 = result)
    u32 save[4] = {R(c, 1), R(c, 2), R(c, 3), R(c, 12)}, lr = RD4(c, REG_lr);
    u32 sp = RD4(c, REG_sp);
    int extra = nargs > 4 ? nargs - 4 : 0;
    u32 newsp = (sp - 4u * extra) & ~7u;
    for (int i = 0; i < extra; i++) MWR4(newsp + 4u * i, args[4 + i]);
    for (int i = 0; i < nargs && i < 4; i++) SETR(c, i, args[i]);
    WR4(c, REG_sp, newsp);
    WR4(c, REG_lr, RETURN_MAGIC);
    rt_call(c, addr);
    WR4(c, REG_sp, sp);
    u32 r = R(c, 0);
    SETR(c, 1, save[0]); SETR(c, 2, save[1]); SETR(c, 3, save[2]); SETR(c, 12, save[3]); WR4(c, REG_lr, lr);
    return r;
}

// ---------------------------------------------------------------- host imports
#define ARG(n) R(c, n)
#define RET(v) SETR(c, 0, (u32)(v))
static u32 stack_arg(Ctx *c, int n) { return MRD4(RD4(c, REG_sp) + 4u * (n - 4)); }
static float farg(Ctx *c, int n) { return F32(R(c, n)); }
static double darg(Ctx *c, int n) { return F64((u64)R(c, n) | (u64)R(c, n + 1) << 32); }
static void fret(Ctx *c, float f) { RET(B32(f)); }
static void dret(Ctx *c, double d) { u64 b = B64(d); SETR(c, 0, (u32)b); SETR(c, 1, (u32)(b >> 32)); }
static u32 g_errno_addr;

#define IMPL(name) static void imp_##name(Ctx *c)
IMPL(memcpy)  { memcpy(G(ARG(0)), G(ARG(1)), ARG(2)); }
IMPL(memmove) { memmove(G(ARG(0)), G(ARG(1)), ARG(2)); }
IMPL(memset)  { memset(G(ARG(0)), (int)ARG(1), ARG(2)); }
IMPL(memcmp)  { RET(memcmp(G(ARG(0)), G(ARG(1)), ARG(2))); }
IMPL(memchr)  { u8 *p = memchr(G(ARG(0)), (int)ARG(1), ARG(2)); RET(p ? (u32)(p - g_mem) : 0); }
IMPL(strlen)  { RET(strlen(G(ARG(0)))); }
IMPL(strnlen) { RET(strnlen(G(ARG(0)), ARG(1))); }
IMPL(strcmp)  { RET(strcmp(G(ARG(0)), G(ARG(1)))); }
IMPL(strncmp) { RET(strncmp(G(ARG(0)), G(ARG(1)), ARG(2))); }
IMPL(strcpy)  { strcpy(G(ARG(0)), G(ARG(1))); }
IMPL(strncpy) { strncpy(G(ARG(0)), G(ARG(1)), ARG(2)); }
IMPL(strcat)  { strcat(G(ARG(0)), G(ARG(1))); }
IMPL(strncat) { strncat(G(ARG(0)), G(ARG(1)), ARG(2)); }
IMPL(strchr)  { char *p = strchr(G(ARG(0)), (int)ARG(1)); RET(p ? (u32)((u8 *)p - g_mem) : 0); }
IMPL(strrchr) { char *p = strrchr(G(ARG(0)), (int)ARG(1)); RET(p ? (u32)((u8 *)p - g_mem) : 0); }
IMPL(strstr)  { char *p = strstr(G(ARG(0)), G(ARG(1))); RET(p ? (u32)((u8 *)p - g_mem) : 0); }
IMPL(strdup)  { RET(g_strdup_host(G(ARG(0)))); }
static void guest_backtrace(Ctx *c);
IMPL(malloc)  {
    if (ARG(0) >= 0x10000000u) {                // 256 MB: a corrupt size, not a real request
        fprintf(stderr, "[rt] malloc(%u) - suspicious size\n", ARG(0));
        guest_backtrace(c);
        for (int r = 4; r <= 11; r++) {
            u32 o = R(c, r);
            if (o < 0x10000 || o >= 0x30000000u) continue;      // image + guest heap only
            fprintf(stderr, "  r%d=%08x:", r, o);
            for (int k = 0; k < 12; k++) fprintf(stderr, " %08x", MRD4(o + 4 * k));
            fprintf(stderr, "\n");
        }
    }
    u32 p = g_malloc(ARG(0));
    if (p && ENV_ON("ABGO_ZERO_MALLOC")) memset(G(p), 0, ARG(0));
    RET(p);
}
IMPL(calloc)  { u32 n = ARG(0) * ARG(1), p = g_malloc(n); memset(G(p), 0, n); RET(p); }
IMPL(free)    { g_free(ARG(0)); }
IMPL(realloc) {
    u32 old = ARG(0), n = ARG(1);
    if (!old) { RET(g_malloc(n)); return; }
    if (!n) { g_free(old); RET(0); return; }
    u32 have = g_usable(old);
    if (have >= n) { RET(old); return; }
    u32 p = g_malloc(n);
    memcpy(G(p), G(old), have);
    g_free(old);
    RET(p);
}
IMPL(abort)   { fatal("guest called abort (lr=%08x)", R(c, 14)); }
IMPL(__stack_chk_fail) { fatal("guest stack smashing detected (lr=%08x)", R(c, 14)); }
IMPL(__cxa_atexit) { RET(0); }
IMPL(__cxa_finalize) { (void)c; }
IMPL(__errno) { RET(g_errno_addr); }
IMPL(__android_log_print) { fprintf(stderr, "[guest log %u] %s: %s\n", ARG(0), (char *)G(ARG(1)), (char *)G(ARG(2))); RET(0); }
// math (softfp: floats in r0, doubles in r0:r1)
#define F1(n, e) IMPL(n) { float x = farg(c, 0); fret(c, e); }
#define F2(n, e) IMPL(n) { float x = farg(c, 0), y = farg(c, 1); fret(c, e); }
#define D1(n, e) IMPL(n) { double x = darg(c, 0); dret(c, e); }
#define D2(n, e) IMPL(n) { double x = darg(c, 0), y = darg(c, 2); dret(c, e); }
F1(sinf, sinf(x)) F1(cosf, cosf(x)) F1(tanf, tanf(x)) F1(asinf, asinf(x)) F1(acosf, acosf(x)) F1(atanf, atanf(x))
F1(sqrtf, sqrtf(x)) F1(floorf, floorf(x)) F1(ceilf, ceilf(x)) F1(expf, expf(x)) F1(logf, logf(x))
F2(atan2f, atan2f(x, y)) F2(powf, powf(x, y)) F2(fmodf, fmodf(x, y))
D1(sin, sin(x)) D1(cos, cos(x)) D1(tan, tan(x)) D1(acos, acos(x)) D1(sqrt, sqrt(x)) D1(floor, floor(x))
D1(ceil, ceil(x)) D1(log, log(x)) D1(log10, log10(x))
D2(atan2, atan2(x, y)) D2(pow, pow(x, y)) D2(fmod, fmod(x, y))
IMPL(__isinf) { RET(isinf(darg(c, 0))); }

void rt_bind_import(const char *name, HostFn fn) {
    int i = import_index(name);
    if (i >= 0) g_import_impl[i] = fn;
}
static u32 data_import(const char *name);
u32 rt_import_addr(const char *name) { u32 d = data_import(name); if (d) return d; int i = import_index(name); return i < 0 ? 0 : g_import_addr[i]; }
void rt_set_errno(int e) { MWR4(g_errno_addr, (u32)e); }

static void bind_impls(void) {
#define B(n) g_import_impl[IMP_##n] = imp_##n;
    B(memcpy) B(memmove) B(memset) B(memcmp) B(memchr) B(strlen) B(strnlen) B(strcmp) B(strncmp) B(strcpy)
    B(strncpy) B(strcat) B(strncat) B(strchr) B(strrchr) B(strstr) B(strdup) B(malloc) B(calloc) B(free)
    B(realloc) B(abort) B(__stack_chk_fail) B(__cxa_atexit) B(__cxa_finalize) B(__errno) B(__android_log_print)
    B(sinf) B(cosf) B(tanf) B(asinf) B(acosf) B(atanf) B(sqrtf) B(floorf) B(ceilf) B(expf) B(logf) B(atan2f)
    B(powf) B(fmodf) B(sin) B(cos) B(tan) B(acos) B(sqrt) B(floor) B(ceil) B(log) B(log10) B(atan2) B(pow)
    B(fmod) B(__isinf)
#undef B
}

// Imports that are data objects, with the guest storage they need.
static const struct { const char *name; u32 size; } k_data_imports[] = {
    {"__sF", 84 * 3}, {"_ctype_", 260}, {"_tolower_tab_", 520}, {"_toupper_tab_", 520},
    {"__stack_chk_guard", 4}, {"SL_IID_PLAY", 4}, {"SL_IID_ANDROIDSIMPLEBUFFERQUEUE", 4},
    {"SL_IID_PLAYBACKRATE", 4}, {"SL_IID_VOLUME", 4}, {"SL_IID_ENGINE", 4}, {"SL_IID_SEEK", 4},
};

static int import_index(const char *name) {
    for (int i = 0; i < IMP_COUNT; i++) if (!strcmp(g_import_names[i], name)) return i;
    return -1;
}

// Data imports have their own storage, whether or not Ghidra listed them as externals.
#define N_DATA_IMPORTS (sizeof k_data_imports / sizeof *k_data_imports)
static u32 g_data_addr[N_DATA_IMPORTS];
static u32 data_import(const char *name) {
    for (size_t k = 0; k < N_DATA_IMPORTS; k++) if (!strcmp(k_data_imports[k].name, name)) return g_data_addr[k];
    return 0;
}

static void setup_data_imports(void) {
    for (size_t k = 0; k < N_DATA_IMPORTS; k++) {
        u32 p = g_malloc(k_data_imports[k].size + 16);
        memset(G(p), 0, k_data_imports[k].size + 16);
        g_data_addr[k] = p;
        int i = import_index(k_data_imports[k].name);
        if (i >= 0) g_import_addr[i] = p;
    }
    // bionic ctype tables. Each import is a *pointer variable* (const char *_ctype_, const short
    // *_tolower_tab_/_toupper_tab_) pointing at a table whose entry 0 is EOF; character c is entry 1 + c.

    if (data_import("_tolower_tab_")) {
        u32 t = g_malloc(2 * 257);
        MWR2(t, 0xffff);
        for (int ch = 0; ch < 256; ch++) MWR2(t + 2 + 2 * ch, (u16)((ch >= 'A' && ch <= 'Z') ? ch + 32 : ch));
        MWR4(data_import("_tolower_tab_"), t);
    }
    if (data_import("_toupper_tab_")) {
        u32 t = g_malloc(2 * 257);
        MWR2(t, 0xffff);
        for (int ch = 0; ch < 256; ch++) MWR2(t + 2 + 2 * ch, (u16)((ch >= 'a' && ch <= 'z') ? ch - 32 : ch));
        MWR4(data_import("_toupper_tab_"), t);
    }
    if (data_import("_ctype_")) {           // bits: U=1 L=2 N=4 S=8 P=0x10 C=0x20 X=0x40 B=0x80
        u32 t = g_malloc(257);
        memset(G(t), 0, 257);
        for (int ch = 0; ch < 128; ch++) {
            u8 v = 0;
            if (ch >= 'A' && ch <= 'Z') v |= 1;
            if (ch >= 'a' && ch <= 'z') v |= 2;
            if (ch >= '0' && ch <= '9') v |= 4;
            if (ch == ' ' || (ch >= 9 && ch <= 13)) v |= 8;
            if (ch > 32 && ch < 127 && !(v & 7)) v |= 0x10;
            if (ch < 32 || ch == 127) v |= 0x20;
            if ((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F')) v |= 0x40;
            if (ch == ' ') v |= 0x80;
            MWR1(t + 1 + ch, v);
        }
        MWR4(data_import("_ctype_"), t);
    }
    MWR4(data_import("__stack_chk_guard"), 0x5ca1ab1eu);

}

// _Unwind_Ptr __gnu_Unwind_Find_exidx(_Unwind_Ptr pc, int *count): the one image's .ARM.exidx
static u32 g_exidx, g_exidx_count;
static void imp_find_exidx(Ctx *c) {
    if (R(c, 1)) MWR4(R(c, 1), g_exidx_count);
    WR4(c, REG_r0, g_exidx);
}

static void load_exidx(const char *image_path) {
    char path[1024];
    snprintf(path, sizeof path, "%s", image_path);
    char *slash = strrchr(path, '/'), *bs = strrchr(path, '\\');
    if (bs > slash) slash = bs;
    snprintf(slash ? slash + 1 : path, sizeof path - (size_t)(slash ? slash + 1 - path : 0), "image_map.txt");
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[256];
    unsigned start, size;
    while (fgets(line, sizeof line, f))
        if (strstr(line, ".ARM.exidx") && sscanf(line, "%x %x", &start, &size) == 2) { g_exidx = start; g_exidx_count = size / 8; }
    fclose(f);
}

int rt_init(const char *image_path, const char *imports_path) {
    if (!reserve_space()) { fprintf(stderr, "[rt] cannot reserve 4 GB of address space\n"); return 0; }
    FILE *f = fopen(image_path, "rb");
    if (!f) { fprintf(stderr, "[rt] cannot open %s\n", image_path); return 0; }
    u32 hdr[2];
    while (fread(hdr, 4, 2, f) == 2) {
        commit(hdr[0], hdr[1]);
        if (fread(g_mem + hdr[0], 1, hdr[1], f) != hdr[1]) { fclose(f); fprintf(stderr, "[rt] short image\n"); return 0; }
    }
    fclose(f);
    commit(IMPORT_BASE, 0x100000);
    commit(0, 0x1000);                          // page 0 readable: some code probes null+offset
    bind_impls();
    load_exidx(image_path);
    rt_bind_import("__gnu_Unwind_Find_exidx", imp_find_exidx);
    for (int i = 0; i < IMP_COUNT; i++) g_import_addr[i] = IMPORT_BASE + 4u * (u32)i;
    g_errno_addr = g_malloc(16);
    setup_data_imports();

    f = fopen(imports_path, "r");
    if (!f) { fprintf(stderr, "[rt] cannot open %s\n", imports_path); return 0; }
    char line[512], name[400];
    unsigned slot, type, addend;
    int bound = 0;
    while (fgets(line, sizeof line, f)) {
        if (sscanf(line, "%x %u %x %399s", &slot, &type, &addend, name) != 4) continue;
        u32 base = data_import(name);
        if (!base) {
            int i = import_index(name);
            if (i < 0) { fprintf(stderr, "[rt] unknown import %s\n", name); continue; }
            base = g_import_addr[i];
        }
        u32 v = base + (type == 2 ? addend : 0);
        MWR4(slot, v);
        bound++;
    }
    fclose(f);
    fprintf(stderr, "[rt] image loaded, %d import slots bound\n", bound);
    return 1;
}
