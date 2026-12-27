// POSIX / bionic imports for the recompiled engine: threads, locks, time, files, misc.
// All guest code runs under the global guest lock (rt_gil_*); anything that blocks waits with rt_gil_wait.
// Guest structures follow 32-bit bionic (Android) layouts.
#include "posix.h"
#include "compat.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <dirent.h>
#include <unistd.h>
#include <pthread.h>
#include <setjmp.h>
#ifdef _WIN32
#include <windows.h>
#include <direct.h>
#include <io.h>
#endif

#define B_ENOENT 2
#define B_EBADF 9
#define B_EAGAIN 11
#define B_EBUSY 16
#define B_EEXIST 17
#define B_EINVAL 22
#define B_ENOSYS 38
#define B_ENETUNREACH 101
#define B_ETIMEDOUT 110

#define ARG(n) R(c, n)
#define RET(v) SETR(c, 0, (u32)(v))
#define IMPL(name) static void imp_##name(Ctx *c)
static u32 sarg(Ctx *c, int n) { return MRD4(RD4(c, REG_sp) + 4u * (u32)(n - 4)); }   // stack argument n (n >= 4)
static const char *gs(u32 p) { return p ? (const char *)G(p) : NULL; }

// ---------------------------------------------------------------- small hash map: guest address -> state
typedef struct { u32 key; u32 a, b, c; } Slot;
#define MAP_SIZE 65536
static Slot g_map[MAP_SIZE];
static Slot *map_get(u32 key, int create, int *created) {
    u32 h = (key * 2654435761u) & (MAP_SIZE - 1);
    for (u32 i = 0; i < MAP_SIZE; i++, h = (h + 1) & (MAP_SIZE - 1)) {
        if (g_map[h].key == key) { if (created) *created = 0; return &g_map[h]; }
        if (!g_map[h].key) {
            if (!create) return NULL;
            g_map[h].key = key; g_map[h].a = g_map[h].b = g_map[h].c = 0;
            if (created) *created = 1;
            return &g_map[h];
        }
    }
    fprintf(stderr, "[posix] address map full\n"); abort();
}

// ---------------------------------------------------------------- threads
static _Thread_local u32 t_tid;
static u32 g_next_tid = 1;
u32 posix_tid(void) { if (!t_tid) t_tid = g_next_tid++; return t_tid; }

typedef struct { u32 tid, start, arg, retval; int done, live; u32 stack; Ctx *ctx; pthread_t host; jmp_buf exit_jmp; } GThread;
static GThread *g_threads[1024];
static _Thread_local GThread *t_self;

static void *thread_main(void *p) {
    GThread *t = p;
    host_thread_core(-1);
    rt_gil_acquire();
    t_tid = t->tid; t_self = t;
    rt_set_current(t->ctx);
    if (t->start == 0x48179c && !getenv("ABGO_NO_HANDOVER")) rt_mark_render_thread();   // android_app_entry: the game's main loop
    if (!setjmp(t->exit_jmp)) t->retval = rt_guest_call(t->ctx, t->start, 1, &t->arg);
    t->done = 1;
    rt_gil_broadcast();
    rt_gil_release();
    return NULL;
}

// Frees what ended threads held (host thread and stack, guest stack, context). The host threads are joined here
// instead of detached because libnx has no pthread_detach: there, each ended thread would keep its 8 MB stack and
// its place in the process's thread limit until creating one more fails (the game starts threads all the time, e.g.
// for every login attempt). Called with the GIL held; a thread that is "done" doesn't take the GIL again.
static void reap_threads(void) {
    for (int i = 0; i < 1024; i++) {
        GThread *t = g_threads[i];
        if (!t || !t->live || !t->done) continue;
        pthread_join(t->host, NULL);
        rt_free_ctx(t->ctx, t->stack);
        t->ctx = NULL; t->live = 0;                    // the entry stays for a guest pthread_join
    }
}

IMPL(pthread_create) {      // (pthread_t *thread, const pthread_attr_t *attr, start, arg)
    u32 stack = 1u << 20;
    if (ARG(1) && MRD4(ARG(1) + 8)) stack = MRD4(ARG(1) + 8);
    if (stack < (256u << 10)) stack = 256u << 10;
    stack = (stack + 15) & ~15u;
    reap_threads();
    for (int i = 0; i < 1024 && g_threads[g_next_tid & 1023] && g_threads[g_next_tid & 1023]->live; i++) g_next_tid++;
    GThread *t = calloc(1, sizeof *t);
    t->tid = g_next_tid++; t->start = ARG(2); t->arg = ARG(3);
    t->ctx = rt_new_ctx(stack);
    t->stack = RD4(t->ctx, REG_sp) - stack;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, 8u << 20);          // host stack: recompiled frames are big
    int err = pthread_create(&t->host, &at, thread_main, t);     // (it waits for the GIL, held here)
    pthread_attr_destroy(&at);
    if (err) {
        fprintf(stderr, "[posix] creating thread %u failed (%d)\n", t->tid, err);
        rt_free_ctx(t->ctx, t->stack); free(t);
        RET(B_EAGAIN); return;
    }
    t->live = 1;
    free(g_threads[t->tid & 1023]);                    // an ended thread, 1024 ids ago
    g_threads[t->tid & 1023] = t;
    MWR4(ARG(0), t->tid);
    fprintf(stderr, "[posix] thread %u started at %08x\n", t->tid, t->start);
    RET(0);
}
IMPL(pthread_join) {
    GThread *t = g_threads[ARG(0) & 1023];
    if (!t || t->tid != ARG(0)) { RET(B_EINVAL); return; }
    while (!t->done) rt_gil_wait(-1);
    if (ARG(1)) MWR4(ARG(1), t->retval);
    RET(0);
}
IMPL(pthread_exit) {
    if (!t_self) { fprintf(stderr, "[posix] pthread_exit on the main thread\n"); exit(0); }
    t_self->retval = ARG(0);
    longjmp(t_self->exit_jmp, 1);
}
IMPL(pthread_self) { RET(posix_tid()); }
IMPL(pthread_detach) { RET(0); }
IMPL(ret0) { RET(0); }
IMPL(pthread_attr_init) { memset(G(ARG(0)), 0, 24); MWR4(ARG(0) + 8, 1u << 20); RET(0); }
IMPL(pthread_attr_setstacksize) { MWR4(ARG(0) + 8, ARG(1)); RET(0); }
IMPL(pthread_getschedparam) { if (ARG(1)) MWR4(ARG(1), 0); if (ARG(2)) MWR4(ARG(2), 0); RET(0); }

// thread-local keys
#define MAX_KEYS 256
static u32 g_next_key = 1;
static _Thread_local u32 t_keys[MAX_KEYS];
IMPL(pthread_key_create) { if (g_next_key >= MAX_KEYS) { RET(B_EAGAIN); return; } MWR4(ARG(0), g_next_key++); RET(0); }
IMPL(pthread_getspecific) { RET(ARG(0) < MAX_KEYS ? t_keys[ARG(0)] : 0); }
IMPL(pthread_setspecific) { if (ARG(0) < MAX_KEYS) t_keys[ARG(0)] = ARG(1); RET(0); }
IMPL(pthread_once) {
    u32 once = ARG(0), fn = ARG(1);
    if (MRD4(once) == 0) { MWR4(once, 1); rt_guest_call(c, fn, 0, NULL); MWR4(once, 2); rt_gil_broadcast(); }
    else while (MRD4(once) == 1) rt_gil_wait(1000000);
    RET(0);
}

// mutexes: a = owner tid, b = lock count, c = type (1 recursive)
static Slot *mutex(u32 m) {
    int created;
    Slot *s = map_get(m, 1, &created);
    if (created) { u32 v = MRD4(m); s->c = (v & 0xc000) == 0x4000 ? 1 : 0; }
    return s;
}
IMPL(pthread_mutexattr_init) { MWR4(ARG(0), 0); RET(0); }
IMPL(pthread_mutexattr_settype) { MWR4(ARG(0), ARG(1)); RET(0); }
IMPL(pthread_mutex_init) { Slot *s = mutex(ARG(0)); s->a = s->b = 0; s->c = ARG(1) ? (MRD4(ARG(1)) == 1) : 0; RET(0); }
IMPL(pthread_mutex_lock) {
    Slot *s = mutex(ARG(0));
    u32 me = posix_tid();
    if (s->a == me) { s->b++; RET(0); return; }      // recursive (also tolerate normal-type relock)
    while (s->a) { rt_gil_wait_on(ARG(0), -1); s = mutex(ARG(0)); }
    s->a = me; s->b = 1;
    RET(0);
}
IMPL(pthread_mutex_trylock) {
    Slot *s = mutex(ARG(0));
    u32 me = posix_tid();
    if (s->a == me) { s->b++; RET(0); return; }
    if (s->a) { RET(B_EBUSY); return; }
    s->a = me; s->b = 1;
    RET(0);
}
IMPL(pthread_mutex_unlock) {
    Slot *s = mutex(ARG(0));
    if (s->b > 1) s->b--;
    else { s->a = 0; s->b = 0; rt_gil_wake(ARG(0)); }
    RET(0);
}

// condition variables: a = wake sequence
static s64 abs_timeout_ns(u32 ts, int monotonic) {     // guest absolute timespec -> relative ns
    s64 t = (s64)(s32)MRD4(ts) * 1000000000 + (s32)MRD4(ts + 4);
    s64 n;                                              // "now" on the clock the guest read (see clock_gettime)
    if (monotonic) n = (s64)host_mono_ns();
    else { struct timespec now; clock_gettime(CLOCK_REALTIME, &now); n = (s64)now.tv_sec * 1000000000 + now.tv_nsec; }
    return t > n ? t - n : 0;
}
static int cond_wait(Ctx *c, u32 cv, u32 m, s64 timeout) {
    Slot *s = map_get(cv, 1, NULL);
    u32 seq = s->a;
    Slot *ms = mutex(m);
    u32 count = ms->b, me = posix_tid();
    ms->a = 0; ms->b = 0;
    rt_gil_wake(m);
    struct timespec t0; clock_gettime(CLOCK_MONOTONIC, &t0);
    int timed_out = 0;
    while (map_get(cv, 1, NULL)->a == seq) {
        if (timeout < 0) rt_gil_wait_on(cv, -1);
        else {
            struct timespec t1; clock_gettime(CLOCK_MONOTONIC, &t1);
            s64 el = (s64)(t1.tv_sec - t0.tv_sec) * 1000000000 + (t1.tv_nsec - t0.tv_nsec);
            if (el >= timeout) { timed_out = 1; break; }
            rt_gil_wait_on(cv, timeout - el);
        }
    }
    while ((ms = mutex(m))->a) rt_gil_wait_on(m, -1);
    ms->a = me; ms->b = count;
    (void)c;
    return timed_out ? B_ETIMEDOUT : 0;
}
IMPL(pthread_cond_wait) { RET(cond_wait(c, ARG(0), ARG(1), -1)); }
IMPL(pthread_cond_timedwait) { RET(cond_wait(c, ARG(0), ARG(1), abs_timeout_ns(ARG(2), 0))); }
IMPL(pthread_cond_timedwait_monotonic) { RET(cond_wait(c, ARG(0), ARG(1), abs_timeout_ns(ARG(2), 1))); }
IMPL(pthread_cond_signal) { map_get(ARG(0), 1, NULL)->a++; rt_gil_wake(ARG(0)); RET(0); }

// semaphores: a = count
IMPL(sem_init) { map_get(ARG(0), 1, NULL)->a = ARG(2); RET(0); }
IMPL(sem_post) { map_get(ARG(0), 1, NULL)->a++; rt_gil_wake(ARG(0)); RET(0); }
IMPL(sem_wait) { Slot *s; while (!(s = map_get(ARG(0), 1, NULL))->a) rt_gil_wait_on(ARG(0), -1); s->a--; RET(0); }
IMPL(sem_timedwait) {
    s64 left = abs_timeout_ns(ARG(1), 0);
    struct timespec t0; clock_gettime(CLOCK_MONOTONIC, &t0);
    Slot *s;
    while (!(s = map_get(ARG(0), 1, NULL))->a) {
        struct timespec t1; clock_gettime(CLOCK_MONOTONIC, &t1);
        s64 el = (s64)(t1.tv_sec - t0.tv_sec) * 1000000000 + (t1.tv_nsec - t0.tv_nsec);
        if (el >= left) { rt_set_errno(B_ETIMEDOUT); RET(-1); return; }
        rt_gil_wait_on(ARG(0), left - el);
    }
    s->a--; RET(0);
}

IMPL(sched_yield) { rt_gil_release(); sched_yield(); rt_gil_acquire(); RET(0); }
static void sleep_ns(s64 ns) {
    rt_gil_release();
#ifdef _WIN32
    Sleep((DWORD)((ns + 999999) / 1000000));
#else
    struct timespec ts = {ns / 1000000000, ns % 1000000000}; nanosleep(&ts, NULL);
#endif
    rt_gil_acquire();
}
IMPL(usleep) { sleep_ns((s64)ARG(0) * 1000); RET(0); }
IMPL(nanosleep) { sleep_ns((s64)(s32)MRD4(ARG(0)) * 1000000000 + (s32)MRD4(ARG(0) + 4)); if (ARG(1)) { MWR4(ARG(1), 0); MWR4(ARG(1) + 4, 0); } RET(0); }

// ---------------------------------------------------------------- time
IMPL(clock_gettime) {     // bionic ids: 0 realtime; 1 monotonic, 2/3 cpu time, 4 monotonic raw, ...: all uptime here
    if (ARG(0) == 0) {
        struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
        MWR4(ARG(1), (u32)ts.tv_sec); MWR4(ARG(1) + 4, (u32)ts.tv_nsec); RET(0); return;
    }
    u64 ns = host_mono_ns();
    MWR4(ARG(1), (u32)(ns / 1000000000u)); MWR4(ARG(1) + 4, (u32)(ns % 1000000000u)); RET(0);
}
IMPL(gettimeofday) {
    struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
    if (ARG(0)) { MWR4(ARG(0), (u32)ts.tv_sec); MWR4(ARG(0) + 4, (u32)(ts.tv_nsec / 1000)); }
    if (ARG(1)) { MWR4(ARG(1), 0); MWR4(ARG(1) + 4, 0); }
    RET(0);
}
IMPL(time) { u32 t = (u32)time(NULL); if (ARG(0)) MWR4(ARG(0), t); RET(t); }
static u64 g_clock_base;
IMPL(clock) {      // bionic CLOCKS_PER_SEC = 1000000; process time approximated by time since the first call
    u64 ns = host_mono_ns(); if (!g_clock_base) g_clock_base = ns;
    RET((u32)((ns - g_clock_base) / 1000));
}
IMPL(difftime) { double d = (double)(s32)ARG(0) - (double)(s32)ARG(1); u64 b = B64(d); SETR(c, 0, (u32)b); SETR(c, 1, (u32)(b >> 32)); }
// struct tm (bionic): 9 ints, long tm_gmtoff, const char *tm_zone
static u32 g_tm_static, g_tz_name;
static void put_tm(u32 g, const struct tm *t) {
    int v[9] = {t->tm_sec, t->tm_min, t->tm_hour, t->tm_mday, t->tm_mon, t->tm_year, t->tm_wday, t->tm_yday, t->tm_isdst};
    for (int i = 0; i < 9; i++) MWR4(g + 4 * i, (u32)v[i]);
    MWR4(g + 36, 0);
    if (!g_tz_name) g_tz_name = g_strdup_host("UTC");
    MWR4(g + 40, g_tz_name);
}
static void get_tm(u32 g, struct tm *t) {
    memset(t, 0, sizeof *t);
    t->tm_sec = (s32)MRD4(g); t->tm_min = (s32)MRD4(g + 4); t->tm_hour = (s32)MRD4(g + 8); t->tm_mday = (s32)MRD4(g + 12);
    t->tm_mon = (s32)MRD4(g + 16); t->tm_year = (s32)MRD4(g + 20); t->tm_wday = (s32)MRD4(g + 24); t->tm_yday = (s32)MRD4(g + 28);
    t->tm_isdst = (s32)MRD4(g + 32);
}
static void conv_time(Ctx *c, int local, u32 out) {
    time_t t = (time_t)(s32)MRD4(ARG(0));
    struct tm tm;
#ifdef _WIN32
    if (local) localtime_s(&tm, &t); else gmtime_s(&tm, &t);
#else
    if (local) localtime_r(&t, &tm); else gmtime_r(&t, &tm);
#endif
    if (!out) { if (!g_tm_static) g_tm_static = g_malloc(44); out = g_tm_static; }
    put_tm(out, &tm);
    RET(out);
}
IMPL(gmtime) { conv_time(c, 0, 0); }
IMPL(localtime) { conv_time(c, 1, 0); }
IMPL(gmtime_r) { conv_time(c, 0, ARG(1)); }
IMPL(localtime_r) { conv_time(c, 1, ARG(1)); }
IMPL(strftime) { struct tm t; get_tm(ARG(3), &t); RET(strftime(G(ARG(0)), ARG(1), gs(ARG(2)), &t)); }

// ---------------------------------------------------------------- process, environment, misc
IMPL(getenv) { RET(0); }
IMPL(sysconf) { RET(ARG(0) == 39 || ARG(0) == 40 ? 4096 : 4); }    // _SC_PAGESIZE; CPU counts
IMPL(system_property_get) { MWR1(ARG(1), 0); RET(0); }
IMPL(getpid) { RET(1000); }
IMPL(getuid) { RET(10000); }
IMPL(exit) { fprintf(stderr, "[posix] guest exit(%d)\n", (int)ARG(0)); fflush(NULL); exit((int)ARG(0)); }
IMPL(assert2) { fprintf(stderr, "[posix] assertion failed: %s:%u %s: %s\n", gs(ARG(0)), ARG(1), gs(ARG(2)), gs(ARG(3))); abort(); }
IMPL(retm1_enosys) { rt_set_errno(B_ENOSYS); RET(-1); }
IMPL(retm1_net) { rt_set_errno(B_ENETUNREACH); RET(-1); }
IMPL(getaddrinfo) { RET(-2); }                                          // EAI_NONAME: offline
IMPL(gethostbyname) { RET(0); }
static u64 g_rand48 = 0x1234abcd330eull;
IMPL(srand48) { g_rand48 = ((u64)ARG(0) << 16) | 0x330e; }
IMPL(lrand48) { g_rand48 = (g_rand48 * 0x5deece66dull + 0xb) & 0xffffffffffffull; RET((u32)(g_rand48 >> 17)); }
static u32 g_c_locale;
IMPL(setlocale) { if (!g_c_locale) g_c_locale = g_strdup_host("C"); RET(g_c_locale); }
IMPL(strerror) { static u32 s; if (!s) s = g_strdup_host("error"); RET(s); }
IMPL(dlopen) { fprintf(stderr, "[posix] dlopen(%s)\n", gs(ARG(0)) ? gs(ARG(0)) : "NULL"); RET(0x7777); }
IMPL(dlsym) { fprintf(stderr, "[posix] dlsym(%s) -> NULL\n", gs(ARG(1))); RET(0); }
IMPL(dladdr) { RET(0); }
IMPL(setjmp) { RET(0); }               // longjmp back into a recompiled frame is not supported yet
IMPL(longjmp) { fprintf(stderr, "[posix] longjmp called (error path, lr=%08x)\n", R(c, 14)); abort(); }
IMPL(syscall) { fprintf(stderr, "[posix] syscall(%u)\n", ARG(0)); rt_set_errno(B_ENOSYS); RET(-1); }

// ---------------------------------------------------------------- libc string/number helpers
IMPL(atoi) { RET(atoi(gs(ARG(0)))); }
IMPL(strtol) { char *e; long v = strtol(gs(ARG(0)), &e, (int)ARG(2)); if (ARG(1)) MWR4(ARG(1), ARG(0) + (u32)(e - (char *)G(ARG(0)))); RET(v); }
IMPL(strtoul) { char *e; unsigned long v = strtoul(gs(ARG(0)), &e, (int)ARG(2)); if (ARG(1)) MWR4(ARG(1), ARG(0) + (u32)(e - (char *)G(ARG(0)))); RET(v); }
IMPL(strtoll) { char *e; long long v = strtoll(gs(ARG(0)), &e, (int)ARG(2)); if (ARG(1)) MWR4(ARG(1), ARG(0) + (u32)(e - (char *)G(ARG(0)))); SETR(c, 0, (u32)v); SETR(c, 1, (u32)((u64)v >> 32)); }
IMPL(strtod) { char *e; double v = strtod(gs(ARG(0)), &e); if (ARG(1)) MWR4(ARG(1), ARG(0) + (u32)(e - (char *)G(ARG(0)))); u64 b = B64(v); SETR(c, 0, (u32)b); SETR(c, 1, (u32)(b >> 32)); }
IMPL(strcasecmp) { RET(_stricmp(gs(ARG(0)), gs(ARG(1)))); }
IMPL(strncasecmp) { RET(_strnicmp(gs(ARG(0)), gs(ARG(1)), ARG(2))); }
IMPL(strcspn) { RET(strcspn(gs(ARG(0)), gs(ARG(1)))); }
IMPL(strcoll) { RET(strcmp(gs(ARG(0)), gs(ARG(1)))); }
IMPL(strxfrm) { u32 n = (u32)strlen(gs(ARG(1))); if (ARG(2) > n) memcpy(G(ARG(0)), G(ARG(1)), n + 1); RET(n); }
static u32 g_strtok_save;
IMPL(strtok) {
    u32 s = ARG(0) ? ARG(0) : g_strtok_save;
    const char *d = gs(ARG(1));
    if (!s) { RET(0); return; }
    s += (u32)strspn(gs(s), d);
    if (!MRD1(s)) { g_strtok_save = 0; RET(0); return; }
    u32 e = s + (u32)strcspn(gs(s), d);
    if (MRD1(e)) { MWR1(e, 0); g_strtok_save = e + 1; } else g_strtok_save = 0;
    RET(s);
}
IMPL(memmem) {
    const u8 *h = G(ARG(0)), *n = G(ARG(2)); u32 hl = ARG(1), nl = ARG(3);
    if (!nl) { RET(ARG(0)); return; }
    for (u32 i = 0; i + nl <= hl; i++) if (!memcmp(h + i, n, nl)) { RET(ARG(0) + i); return; }
    RET(0);
}
// qsort/bsearch call the guest comparator
static int gcmp(Ctx *c, u32 fn, u32 a, u32 b) { return (s32)rt_guest_call(c, fn, 2, (u32[]){a, b}); }
IMPL(qsort) {
    u32 base = ARG(0), n = ARG(1), sz = ARG(2), fn = ARG(3);
    u8 *tmp = malloc(sz);
    for (u32 i = 1; i < n; i++) {               // insertion sort (stable, n is small in practice)
        u32 j = i;
        memcpy(tmp, G(base + i * sz), sz);
        u32 t = g_malloc(sz); memcpy(G(t), tmp, sz);
        while (j > 0 && gcmp(c, fn, base + (j - 1) * sz, t) > 0) { memmove(G(base + j * sz), G(base + (j - 1) * sz), sz); j--; }
        memcpy(G(base + j * sz), G(t), sz);
        g_free(t);
    }
    free(tmp);
}
IMPL(bsearch) {
    u32 key = ARG(0), base = ARG(1), n = ARG(2), sz = ARG(3), fn = sarg(c, 4);
    u32 lo = 0, hi = n;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2; int r = gcmp(c, fn, key, base + mid * sz);
        if (!r) { RET(base + mid * sz); return; }
        if (r < 0) hi = mid; else lo = mid + 1;
    }
    RET(0);
}
// wide chars (wchar_t is 4 bytes on Android)
IMPL(wcslen) { u32 p = ARG(0), n = 0; while (MRD4(p + 4 * n)) n++; RET(n); }
IMPL(wmemcpy) { memcpy(G(ARG(0)), G(ARG(1)), 4 * ARG(2)); RET(ARG(0)); }
IMPL(wmemmove) { memmove(G(ARG(0)), G(ARG(1)), 4 * ARG(2)); RET(ARG(0)); }
IMPL(wmemset) { for (u32 i = 0; i < ARG(2); i++) MWR4(ARG(0) + 4 * i, ARG(1)); RET(ARG(0)); }
IMPL(wmemcmp) { for (u32 i = 0; i < ARG(2); i++) { s32 a = (s32)MRD4(ARG(0) + 4 * i), b = (s32)MRD4(ARG(1) + 4 * i); if (a != b) { RET(a < b ? -1 : 1); return; } } RET(0); }
IMPL(wmemchr) { for (u32 i = 0; i < ARG(2); i++) if (MRD4(ARG(0) + 4 * i) == ARG(1)) { RET(ARG(0) + 4 * i); return; } RET(0); }
IMPL(towlower) { u32 ch = ARG(0); RET(ch < 128 && ch >= 'A' && ch <= 'Z' ? ch + 32 : ch); }
IMPL(towupper) { u32 ch = ARG(0); RET(ch < 128 && ch >= 'a' && ch <= 'z' ? ch - 32 : ch); }
IMPL(btowc) { RET(ARG(0) < 128 ? ARG(0) : 0xffffffffu); }
IMPL(wctob) { RET(ARG(0) < 128 ? ARG(0) : 0xffffffffu); }
IMPL(wctype) { RET(1); }
IMPL(iswctype) { RET(ARG(0) < 128 && ARG(0) > ' '); }
IMPL(mbrtowc) { if (!ARG(1)) { RET(0); return; } u8 b = MRD1(ARG(1)); if (ARG(0)) MWR4(ARG(0), b); RET(b ? 1 : 0); }
IMPL(wcrtomb) { if (ARG(0)) MWR1(ARG(0), (u8)ARG(1)); RET(1); }
IMPL(wcscoll) { u32 a = ARG(0), b = ARG(1); for (;; a += 4, b += 4) { u32 x = MRD4(a), y = MRD4(b); if (x != y || !x) { RET(x < y ? -1 : x > y); return; } } }
IMPL(wcsxfrm) { u32 n = 0; while (MRD4(ARG(1) + 4 * n)) n++; if (ARG(2) > n) memcpy(G(ARG(0)), G(ARG(1)), 4 * n + 4); RET(n); }

// ---------------------------------------------------------------- files: paths live under <root>/
static char g_root[512] = "fs";
void posix_set_root(const char *root) { snprintf(g_root, sizeof g_root, "%s", root); }
static int g_trace_files = -1;
void trace_file(const char *op, const char *gp, const char *hp, int ok) {
    if (g_trace_files < 0) g_trace_files = getenv("ABGO_TRACE_FILES") != NULL;
    if (g_trace_files) fprintf(stderr, "[file] %s %s -> %s%s\n", op, gp, hp, ok ? "" : "  (FAILED)");
}
void posix_host_path(const char *gp, char *out, size_t n) {
    if (!gp) gp = "";
    if (gp[0] == '/') snprintf(out, n, "%s%s", g_root, gp);
    else snprintf(out, n, "%s/%s", g_root, gp);
}
static char g_lower[512];
void posix_set_lower(const char *root) { snprintf(g_lower, sizeof g_lower, "%s", root ? root : ""); }
static void lower_path(const char *gp, char *out, size_t n) {
    if (!gp) gp = "";
    snprintf(out, n, gp[0] == '/' ? "%s%s" : "%s/%s", g_lower, gp);
}
// What the upper (writable) layer holds, kept in memory when there is a lower layer: on the console the upper
// layer is on the SD card, where each lookup is slow, and the game checks thousands of paths while loading,
// nearly all of them in the read-only lower layer. Built by walking the upper layer once; every file and
// directory the game creates, renames or deletes goes through this file or cstdio.c, which keep it current.
static struct { char **slot; u32 cap, used; int built; pthread_mutex_t mu; } g_up = { .mu = PTHREAD_MUTEX_INITIALIZER };
static char *const UP_GONE = (char *)1;
static void up_key(const char *p, char *k, size_t n) {   // "a//b/./c/" -> "a/b/c"
    size_t j = 0;
    for (size_t i = 0; p[i] && j + 1 < n; i++) {
        if (p[i] == '/' && j && k[j - 1] == '/') continue;
        if (p[i] == '.' && j && k[j - 1] == '/' && (p[i + 1] == '/' || !p[i + 1])) { i += p[i + 1] == '/'; continue; }
        k[j++] = p[i];
    }
    while (j > 1 && k[j - 1] == '/') j--;
    k[j] = 0;
}
static u32 up_hash(const char *k) { u32 h = 2166136261u; while (*k) h = (h ^ (u8)*k++) * 16777619u; return h; }
static char **up_find(const char *k, int for_insert) {
    char **tomb = NULL;
    for (u32 i = up_hash(k) & (g_up.cap - 1);; i = (i + 1) & (g_up.cap - 1)) {
        char *e = g_up.slot[i];
        if (!e) return for_insert && tomb ? tomb : for_insert ? &g_up.slot[i] : NULL;
        if (e == UP_GONE) { if (!tomb) tomb = &g_up.slot[i]; continue; }
        if (!strcmp(e, k)) return &g_up.slot[i];
    }
}
static void up_put(const char *k) {
    if ((g_up.used + 1) * 2 > g_up.cap) {                // grow (and drop tombstones)
        char **old = g_up.slot; u32 oc = g_up.cap;
        g_up.cap = oc ? oc * 2 : 4096; g_up.slot = calloc(g_up.cap, sizeof *g_up.slot); g_up.used = 0;
        for (u32 i = 0; i < oc; i++) if (old[i] && old[i] != UP_GONE) { *up_find(old[i], 1) = old[i]; g_up.used++; }
        free(old);
    }
    char **e = up_find(k, 1);
    if (*e && *e != UP_GONE) return;
    *e = strdup(k); g_up.used++;
}
static void up_walk(const char *dir) {
    up_put(dir);
    DIR *d = opendir(dir); if (!d) return;
    struct dirent *de; char p[1024];
    while ((de = readdir(d))) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        snprintf(p, sizeof p, "%s/%s", dir, de->d_name);
#ifdef DT_DIR
        if (de->d_type != DT_UNKNOWN) { if (de->d_type == DT_DIR) up_walk(p); else up_put(p); continue; }   // no stat per file
#endif
        struct stat st;
        if (stat(p, &st) == 0 && (st.st_mode & S_IFDIR)) up_walk(p); else up_put(p);
    }
    closedir(d);
}
static void up_build(void) {           // with g_up.mu held
    if (g_up.built) return;
    g_up.built = 1;
    u64 t0 = host_mono_ns();
    char k[1024]; up_key(g_root, k, sizeof k); up_walk(k);
    fprintf(stderr, "[posix] upper layer index: %u paths in %.0f ms\n", g_up.used, (host_mono_ns() - t0) / 1e6);
}
static int up_has(const char *host_path) {
    char k[1024]; up_key(host_path, k, sizeof k);
    pthread_mutex_lock(&g_up.mu); up_build();
    int r = up_find(k, 0) != NULL;
    pthread_mutex_unlock(&g_up.mu);
    return r;
}
void posix_upper_added(const char *host_path) {       // a file or directory was created in the upper layer
    if (!g_lower[0]) return;
    char k[1024]; up_key(host_path, k, sizeof k);
    pthread_mutex_lock(&g_up.mu); up_build();
    up_put(k);
    for (char *s = k + 1; *s; s++) if (*s == '/') { *s = 0; up_put(k); *s = '/'; }   // and its parents
    pthread_mutex_unlock(&g_up.mu);
}
static void upper_removed(const char *host_path) {
    if (!g_lower[0]) return;
    char k[1024]; up_key(host_path, k, sizeof k);
    pthread_mutex_lock(&g_up.mu); up_build();
    char **e = up_find(k, 0);
    if (e) { free(*e); *e = UP_GONE; }
    pthread_mutex_unlock(&g_up.mu);
}
static void upper_forget_all(void) {
    pthread_mutex_lock(&g_up.mu);
    for (u32 i = 0; i < g_up.cap; i++) if (g_up.slot[i] && g_up.slot[i] != UP_GONE) free(g_up.slot[i]);
    free(g_up.slot); g_up.slot = NULL; g_up.cap = g_up.used = 0; g_up.built = 0;
    pthread_mutex_unlock(&g_up.mu);
}
void posix_read_path(const char *gp, char *out, size_t n) {
    posix_host_path(gp, out, n);
    if (!g_lower[0]) return;
    if (up_has(out)) return;
    char lo[1024]; lower_path(gp, lo, sizeof lo);
    struct stat st;
    if (stat(lo, &st) == 0) snprintf(out, n, "%s", lo);
}
void posix_copy_up(const char *gp) {
    if (!g_lower[0]) return;
    char up[1024], lo[1024]; struct stat st;
    posix_host_path(gp, up, sizeof up);
    if (up_has(up)) return;
    lower_path(gp, lo, sizeof lo);
    if (stat(lo, &st) || (st.st_mode & S_IFDIR)) return;
    FILE *a = fopen(lo, "rb"); if (!a) return;
    posix_mkdirs_for(up);
    FILE *b = fopen(up, "wb");
    if (b) { char buf[65536]; size_t k; while ((k = fread(buf, 1, sizeof buf, a)) > 0) fwrite(buf, 1, k, b); fclose(b); posix_upper_added(up); }
    fclose(a);
}
void posix_mkdirs_for(const char *p) {                  // create parent directories of a host path
    char tmp[1024]; snprintf(tmp, sizeof tmp, "%s", p);
    for (char *s = tmp + 1; *s; s++) if (*s == '/') { *s = 0; h_mkdir(tmp); *s = '/'; }
}
static int map_open_flags(u32 f) {
    int r = (f & 3) == 0 ? O_RDONLY : (f & 3) == 1 ? O_WRONLY : O_RDWR;
    if (f & 0100) r |= O_CREAT;
    if (f & 0200) r |= O_EXCL;
    if (f & 01000) r |= O_TRUNC;
    if (f & 02000) r |= O_APPEND;
    return r | O_BINARY;
}
static void set_errno_from_host(void) { rt_set_errno(errno == ENOENT ? B_ENOENT : errno == EEXIST ? B_EEXIST : B_EINVAL); }

// in-memory pipes (android_native_app_glue's command pipe): fds >= PIPE_FD
#define PIPE_FD 0x4000
typedef struct { u8 buf[4096]; u32 r, w; } VPipe;
static VPipe g_pipes[16];
static int g_npipes;
int posix_pipe_readable(int fd) { if (fd < PIPE_FD) return 0; VPipe *p = &g_pipes[(fd - PIPE_FD) / 2]; return p->r != p->w; }
IMPL(pipe) {
    if (g_npipes == 16) { RET(-1); return; }
    int i = g_npipes++;
    MWR4(ARG(0), PIPE_FD + 2 * i);            // read end
    MWR4(ARG(0) + 4, PIPE_FD + 2 * i + 1);    // write end
    RET(0);
}

IMPL(open) {
    char p[1024];
    if ((ARG(1) & 3) == 0 && !(ARG(1) & 0100)) {   // O_RDONLY: look up and open without the engine lock
        char gpath[1024]; snprintf(gpath, sizeof gpath, "%s", gs(ARG(0)));
        rt_gil_release();
        posix_read_path(gpath, p, sizeof p);
        int fd = _open(p, map_open_flags(ARG(1)), 0666);
        rt_gil_acquire();
        trace_file("open", gpath, p, fd >= 0);
        posix_note_fd(fd, p);
        if (fd < 0) set_errno_from_host();
        RET(fd); return;
    }
    if ((ARG(1) & 3) == 0) posix_read_path(gs(ARG(0)), p, sizeof p);
    else { if (!(ARG(1) & 01000)) posix_copy_up(gs(ARG(0))); posix_host_path(gs(ARG(0)), p, sizeof p); }
    if (ARG(1) & 0100) posix_mkdirs_for(p);
    if (ARG(1) & 3) posix_map_invalidate(p);
    int fd = _open(p, map_open_flags(ARG(1)), 0666);
    if (fd >= 0 && (ARG(1) & 3)) posix_upper_added(p);
    trace_file("open", gs(ARG(0)), p, fd >= 0);
    posix_note_fd(fd, p);
    if (fd < 0) set_errno_from_host();
    RET(fd);
}
IMPL(close) { if ((s32)ARG(0) >= PIPE_FD) { RET(0); return; } posix_note_fd((int)ARG(0), NULL); RET(_close((int)ARG(0))); }
IMPL(read) {
    int fd = (int)ARG(0);
    if (fd >= PIPE_FD) {
        VPipe *p = &g_pipes[(fd - PIPE_FD) / 2];
        while (p->r == p->w) rt_gil_wait(-1);
        u32 n = 0;
        while (n < ARG(2) && p->r != p->w) { MWR1(ARG(1) + n++, p->buf[p->r]); p->r = (p->r + 1) % sizeof p->buf; }
        RET(n); return;
    }
    int big = ARG(2) >= 65536;                       // long disk reads: let the other guest threads run
    if (big) rt_gil_release();
    u64 t0 = host_mono_ns();
    int n = _read(fd, G(ARG(1)), ARG(2));
    posix_note_read(host_mono_ns() - t0, n > 0 ? (u32)n : 0);
    if (big) rt_gil_acquire();
    RET(n);
}
IMPL(write) {
    int fd = (int)ARG(0);
    if (fd >= PIPE_FD) {
        VPipe *p = &g_pipes[(fd - PIPE_FD) / 2];
        for (u32 i = 0; i < ARG(2); i++) { p->buf[p->w] = MRD1(ARG(1) + i); p->w = (p->w + 1) % sizeof p->buf; }
        if (ENV_ON("ABGO_TRACE_PIPE")) fprintf(stderr, "[posix] pipe write fd=%d n=%u first=%u\n", fd, ARG(2), MRD1(ARG(1)));
        rt_gil_broadcast(); RET(ARG(2)); return;
    }
    if (fd == 1 || fd == 2) { fwrite(G(ARG(1)), 1, ARG(2), stderr); RET(ARG(2)); return; }
    RET(_write(fd, G(ARG(1)), ARG(2)));
}
IMPL(writev) {
    u32 total = 0;
    for (u32 i = 0; i < ARG(2); i++) { u32 b = MRD4(ARG(1) + 8 * i), l = MRD4(ARG(1) + 8 * i + 4); fwrite(G(b), 1, l, stderr); total += l; }
    RET(total);
}
IMPL(lseek) { RET(_lseek((int)ARG(0), (long)(s32)ARG(1), (int)ARG(2))); }
IMPL(fcntl) { RET(0); }
IMPL(fsync) { RET(0); }
IMPL(ftruncate) { RET(_chsize((int)ARG(0), (long)ARG(1))); }
IMPL(ioctl) { rt_set_errno(B_EINVAL); RET(-1); }
IMPL(poll) { RET(0); }
IMPL(select) { RET(0); }

static void put_stat(u32 g, const struct _stat64 *st) {
    memset(G(g), 0, 104);
    u32 mode = (st->st_mode & _S_IFDIR) ? 0040000 | 0755 : 0100000 | 0644;
    MWR4(g + 16, mode); MWR4(g + 20, 1);
    MWR8(g + 48, (u64)st->st_size);
    MWR4(g + 56, 4096); MWR8(g + 64, ((u64)st->st_size + 511) / 512);
    MWR4(g + 72, (u32)st->st_atime); MWR4(g + 80, (u32)st->st_mtime); MWR4(g + 88, (u32)st->st_ctime);
}
IMPL(stat) {
    char p[1024], gpath[1024]; snprintf(gpath, sizeof gpath, "%s", gs(ARG(0)));
    struct _stat64 st;
    rt_gil_release();
    posix_read_path(gpath, p, sizeof p);
    int r = _stat64(p, &st);
    rt_gil_acquire();
    trace_file("stat", gpath, p, r == 0);
    if (r) { rt_set_errno(B_ENOENT); RET(-1); return; }
    put_stat(ARG(1), &st); RET(0);
}
IMPL(fstat) {
    struct _stat64 st;
    if ((s32)ARG(0) >= PIPE_FD || _fstat64((int)ARG(0), &st)) { rt_set_errno(B_EBADF); RET(-1); return; }
    put_stat(ARG(1), &st); RET(0);
}
IMPL(access) {
    char p[1024], gpath[1024]; snprintf(gpath, sizeof gpath, "%s", gs(ARG(0)));
    rt_gil_release();
    posix_read_path(gpath, p, sizeof p); int r = _access(p, 0);
    rt_gil_acquire();
    trace_file("access", gpath, p, r == 0); if (r) rt_set_errno(B_ENOENT); RET(r);
}
IMPL(mkdir) { char p[1024]; posix_host_path(gs(ARG(0)), p, sizeof p); posix_mkdirs_for(p); int r = h_mkdir(p); if (r) set_errno_from_host(); else posix_upper_added(p); RET(r); }
IMPL(rmdir) { char p[1024]; posix_host_path(gs(ARG(0)), p, sizeof p); int r = _rmdir(p); if (!r) upper_removed(p); RET(r); }
IMPL(unlink) { char p[1024]; posix_host_path(gs(ARG(0)), p, sizeof p); posix_map_invalidate(p); int r = _unlink(p); if (r) set_errno_from_host(); else upper_removed(p); RET(r); }
IMPL(rename) {
    posix_copy_up(gs(ARG(0)));
    char a[1024], b[1024]; posix_host_path(gs(ARG(0)), a, sizeof a); posix_host_path(gs(ARG(1)), b, sizeof b);
    posix_map_invalidate(a); posix_map_invalidate(b);
    _unlink(b);
    int r = rename(a, b); if (r) set_errno_from_host();
    else {
        struct stat st;
        if (stat(b, &st) == 0 && (st.st_mode & S_IFDIR)) upper_forget_all();   // a directory moved: rebuild the index
        else { upper_removed(a); posix_upper_added(b); }
    }
    RET(r);
}
IMPL(chmod) { RET(0); }
IMPL(utime) { RET(0); }
IMPL(getcwd) { const char *cwd = "/"; if (ARG(0)) { strncpy(G(ARG(0)), cwd, ARG(1)); RET(ARG(0)); } else RET(g_strdup_host(cwd)); }
IMPL(mktemp) { RET(ARG(0)); }

// directories: DIR* = guest block {slot, dirent buffer}; a slot lists the upper directory, then the lower one's
// entries the upper one does not have
typedef struct { DIR *up, *lo; char upath[1024]; } GDir;
static GDir g_dirs[64];
static int g_dir_used[64];
IMPL(opendir) {
    char up[1024], lo[1024] = "";
    posix_host_path(gs(ARG(0)), up, sizeof up);
    DIR *du = opendir(up), *dl = NULL;
    if (g_lower[0]) { lower_path(gs(ARG(0)), lo, sizeof lo); dl = opendir(lo); }
    if (!du && !dl) { rt_set_errno(B_ENOENT); RET(0); return; }
    int i = 0; while (i < 64 && g_dir_used[i]) i++;
    if (i == 64) { if (du) closedir(du); if (dl) closedir(dl); RET(0); return; }
    g_dir_used[i] = 1; g_dirs[i].up = du; g_dirs[i].lo = dl; snprintf(g_dirs[i].upath, sizeof g_dirs[i].upath, "%s", up);
    u32 g = g_malloc(8 + 280); MWR4(g, (u32)i);
    RET(g);
}
static u32 next_dirent(u32 g, u32 ent) {
    GDir *d = &g_dirs[MRD4(g)];
    struct dirent *e = NULL;
    if (d->up) e = readdir(d->up);
    while (!e && d->lo) {
        e = readdir(d->lo);
        if (!e) break;
        if (d->up) {                                  // shadowed by the upper directory?
            char p[1300]; struct stat st; snprintf(p, sizeof p, "%s/%s", d->upath, e->d_name);
            if (stat(p, &st) == 0 || !strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) e = NULL;
        }
        if (!e) continue;
    }
    if (!e) return 0;
    memset(G(ent), 0, 280);
    MWR2(ent + 16, 280);
    MWR1(ent + 18, 0);
    snprintf((char *)G(ent + 19), 256, "%s", e->d_name);
    return ent;
}
IMPL(readdir) { RET(next_dirent(ARG(0), ARG(0) + 8)); }
IMPL(readdir_r) { u32 r = next_dirent(ARG(0), ARG(1)); MWR4(ARG(2), r); RET(0); }
IMPL(closedir) {
    u32 g = ARG(0); GDir *d = &g_dirs[MRD4(g)];
    if (d->up) closedir(d->up);
    if (d->lo) closedir(d->lo);
    d->up = d->lo = NULL; g_dir_used[MRD4(g)] = 0; g_free(g); RET(0);
}

// memory mapping: anonymous, or a private copy of the file.
// The engine maps whole files to read them, and maps the same ones again and again (a voice clip 25 times while
// booting, a 31 MB pack twice in a row): 680 MB in the first minute. Read-only file mappings are therefore
// shared and cached: the same file (path, size, mtime) at the same offset and length gets the same copy, and
// released copies stay until MMAP_IDLE_MAX bytes of them are idle. Writable mappings stay private.
// Everything here runs under the GIL, which is released only around the disk read.
#define MMAP_IDLE_MAX (96u << 20)
#define MMAP_N 256
typedef struct { u32 addr, len, refs; s32 off; s64 size; s64 mtime; u64 used; char path[260]; } MapEnt;
static MapEnt g_maps[MMAP_N];
static u32 g_map_idle;                              // bytes held by entries with no user
static u64 g_map_clock;
static char *g_fd_path[1024];                       // host path of each open fd (for the mapping cache)
void posix_note_fd(int fd, const char *host_path) {
    if (fd < 0 || fd >= 1024) return;
    free(g_fd_path[fd]); g_fd_path[fd] = host_path ? strdup(host_path) : NULL;
}
static void map_drop(MapEnt *m) { if (!m->refs) g_map_idle -= m->len; g_free(m->addr); memset(m, 0, sizeof *m); }
static void map_trim(u32 need) {                    // free idle copies, oldest first, until idle + need fits
    while (g_map_idle + need > MMAP_IDLE_MAX && g_map_idle) {
        MapEnt *o = NULL;
        for (int i = 0; i < MMAP_N; i++) if (g_maps[i].addr && !g_maps[i].refs && (!o || g_maps[i].used < o->used)) o = &g_maps[i];
        if (!o) break;
        map_drop(o);
    }
}
void posix_map_invalidate(const char *host_path) {  // the file is being written, renamed or removed
    for (int i = 0; i < MMAP_N; i++)
        if (g_maps[i].addr && !strcmp(g_maps[i].path, host_path)) {
            if (g_maps[i].refs) g_maps[i].path[0] = 0;     // still in use: never handed out again
            else map_drop(&g_maps[i]);
        }
}
static u32 map_alloc(u32 len) {                     // guest memory; out of it, free every idle copy and retry
    u32 p = g_malloc(len ? len : 1);
    if (!p && g_map_idle) {
        for (int i = 0; i < MMAP_N; i++) if (g_maps[i].addr && !g_maps[i].refs) map_drop(&g_maps[i]);
        p = g_malloc(len ? len : 1);
    }
    return p;
}
static __thread int g_probe;                        // inside CXGSSCUtil::DoesFileExist (mods/perf.c)
static u32 g_probe_map;                             // the placeholder a probe's mapping gets
void posix_probe(int on) { g_probe = on; }
static u64 g_disk_ns, g_disk_bytes;                 // file reads (read, mmap): for ABGO_TRACE_HITCH
void posix_note_read(u64 ns, u32 bytes) { g_disk_ns += ns; g_disk_bytes += bytes; }
void posix_disk_stats(u64 *ns, u64 *bytes) { *ns = g_disk_ns; *bytes = g_disk_bytes; }
static u32 read_at(int fd, s32 off, u32 dst, u32 len) {
    long save = _lseek(fd, 0, SEEK_CUR);
    _lseek(fd, off, SEEK_SET);
    u32 got = 0;
    while (got < len) { int n = _read(fd, G(dst + got), len - got); if (n <= 0) break; got += (u32)n; }
    _lseek(fd, save, SEEK_SET);
    return got;
}
IMPL(mmap) {    // (addr, length, prot, flags, fd, offset)
    u32 len = ARG(1), prot = ARG(2), flags = ARG(3);
    static int trace = -1; if (trace < 0) trace = getenv("ABGO_TRACE_MMAP") != NULL;
    if (flags & 0x20) { u32 p = map_alloc(len); if (p) memset(G(p), 0, len); RET(p ? p : 0xffffffffu); return; }
    if (g_probe && !(prot & 2)) {                       // existence check: nobody reads the bytes
        if (!g_probe_map) { g_probe_map = g_malloc(4096); memset(G(g_probe_map), 0, 4096); }
        if (trace) fprintf(stderr, "[mmap] len %u: existence check, not read\n", len);
        RET(g_probe_map); return;
    }
    int fd = (int)sarg(c, 4);
    s32 off = (s32)sarg(c, 5);
    const char *path = fd >= 0 && fd < 1024 ? g_fd_path[fd] : NULL;
    struct _stat64 st;
    int share = !(prot & 2) && path && _fstat64(fd, &st) == 0;
    if (share)
        for (int i = 0; i < MMAP_N; i++) {
            MapEnt *m = &g_maps[i];
            if (m->addr && m->len == len && m->off == off && m->size == (s64)st.st_size && m->mtime == (s64)st.st_mtime && !strcmp(m->path, path)) {
                if (!m->refs) g_map_idle -= m->len;
                m->refs++; m->used = ++g_map_clock;
                if (trace) fprintf(stderr, "[mmap] %s len %u: cached\n", path, len);
                RET(m->addr); return;
            }
        }
    u32 p = map_alloc(len);
    if (!p) { RET(0xffffffffu); return; }               // MAP_FAILED
    int big = len >= 65536;
    if (big) rt_gil_release();                          // a fresh buffer only this thread knows: read without the GIL
    u64 t0 = host_mono_ns();
    u32 got = read_at(fd, off, p, len);
    g_disk_ns += host_mono_ns() - t0; g_disk_bytes += got;
    if (big) rt_gil_acquire();
    if (got < len) memset(G(p + got), 0, len - got);
    if (trace) fprintf(stderr, "[mmap] %s len %u off %d prot %u: read %u\n", path ? path : "?", len, off, prot, got);
    if (share) {
        int i = 0; while (i < MMAP_N && g_maps[i].addr) i++;
        if (i == MMAP_N) {                               // table full: reuse the oldest idle slot
            MapEnt *o = NULL;
            for (int k = 0; k < MMAP_N; k++) if (!g_maps[k].refs && (!o || g_maps[k].used < o->used)) o = &g_maps[k];
            if (o) { map_drop(o); i = (int)(o - g_maps); }
        }
        if (i < MMAP_N) {
            MapEnt *m = &g_maps[i];
            m->addr = p; m->len = len; m->off = off; m->refs = 1; m->size = (s64)st.st_size; m->mtime = (s64)st.st_mtime;
            m->used = ++g_map_clock; snprintf(m->path, sizeof m->path, "%s", path);
        }
    }
    RET(p);
}
IMPL(munmap) {
    if (g_probe_map && ARG(0) == g_probe_map) { RET(0); return; }
    for (int i = 0; i < MMAP_N; i++)
        if (g_maps[i].addr == ARG(0)) {
            MapEnt *m = &g_maps[i];
            if (m->refs && --m->refs == 0) {
                if (!m->path[0]) { m->refs = 0; g_map_idle += m->len; map_drop(m); }   // invalidated meanwhile
                else { g_map_idle += m->len; map_trim(0); }
            }
            RET(0); return;
        }
    g_free(ARG(0)); RET(0);
}
IMPL(cacheflush) { RET(0); }

void posix_init(void) {
#define B(name, fn) rt_bind_import(name, imp_##fn);
    B("pthread_create", pthread_create) B("pthread_join", pthread_join) B("pthread_exit", pthread_exit)
    B("pthread_self", pthread_self) B("pthread_detach", pthread_detach)
    B("pthread_attr_init", pthread_attr_init) B("pthread_attr_setstacksize", pthread_attr_setstacksize)
    B("pthread_attr_setdetachstate", ret0) B("pthread_setschedparam", ret0) B("pthread_getschedparam", pthread_getschedparam)
    B("pthread_key_create", pthread_key_create) B("pthread_key_delete", ret0)
    B("pthread_getspecific", pthread_getspecific) B("pthread_setspecific", pthread_setspecific) B("pthread_once", pthread_once)
    B("pthread_mutexattr_init", pthread_mutexattr_init) B("pthread_mutexattr_settype", pthread_mutexattr_settype)
    B("pthread_mutexattr_destroy", ret0) B("pthread_mutex_init", pthread_mutex_init) B("pthread_mutex_destroy", ret0)
    B("pthread_mutex_lock", pthread_mutex_lock) B("pthread_mutex_trylock", pthread_mutex_trylock) B("pthread_mutex_unlock", pthread_mutex_unlock)
    B("pthread_cond_init", ret0) B("pthread_cond_destroy", ret0) B("pthread_condattr_init", ret0) B("pthread_condattr_destroy", ret0)
    B("pthread_cond_wait", pthread_cond_wait) B("pthread_cond_timedwait", pthread_cond_timedwait)
    B("pthread_cond_timedwait_monotonic", pthread_cond_timedwait_monotonic)
    B("pthread_cond_signal", pthread_cond_signal) B("pthread_cond_broadcast", pthread_cond_signal)
    B("sem_init", sem_init) B("sem_destroy", ret0) B("sem_post", sem_post) B("sem_wait", sem_wait) B("sem_timedwait", sem_timedwait)
    B("sched_yield", sched_yield) B("sched_get_priority_max", ret0) B("sched_get_priority_min", ret0)
    B("usleep", usleep) B("nanosleep", nanosleep)
    B("clock_gettime", clock_gettime) B("gettimeofday", gettimeofday) B("time", time) B("clock", clock) B("difftime", difftime)
    B("gmtime", gmtime) B("localtime", localtime) B("gmtime_r", gmtime_r) B("localtime_r", localtime_r) B("strftime", strftime)
    B("getenv", getenv) B("sysconf", sysconf) B("__system_property_get", system_property_get)
    B("getpid", getpid) B("getuid", getuid) B("geteuid", getuid) B("getgid", getuid) B("getegid", getuid)
    B("exit", exit) B("__assert2", assert2) B("bsd_signal", ret0) B("sigaction", ret0) B("sigaltstack", ret0) B("raise", ret0)
    B("srand48", srand48) B("lrand48", lrand48) B("setlocale", setlocale) B("strerror", strerror)
    B("dlopen", dlopen) B("dlsym", dlsym) B("dlclose", ret0) B("dladdr", dladdr) B("setjmp", setjmp) B("longjmp", longjmp)
    B("syscall", syscall) B("atoi", atoi) B("atol", atoi) B("strtol", strtol) B("strtoul", strtoul) B("strtoll", strtoll)
    B("strtod", strtod) B("strcasecmp", strcasecmp) B("strncasecmp", strncasecmp) B("strcspn", strcspn) B("strcoll", strcoll)
    B("strxfrm", strxfrm) B("strtok", strtok) B("memmem", memmem) B("qsort", qsort) B("bsearch", bsearch)
    B("wcslen", wcslen) B("wmemcpy", wmemcpy) B("wmemmove", wmemmove) B("wmemset", wmemset) B("wmemcmp", wmemcmp)
    B("wmemchr", wmemchr) B("towlower", towlower) B("towupper", towupper) B("btowc", btowc) B("wctob", wctob)
    B("wctype", wctype) B("iswctype", iswctype) B("mbrtowc", mbrtowc) B("wcrtomb", wcrtomb) B("wcscoll", wcscoll) B("wcsxfrm", wcsxfrm)
    B("pipe", pipe) B("open", open) B("close", close) B("read", read) B("write", write) B("writev", writev) B("lseek", lseek)
    B("fcntl", fcntl) B("fsync", fsync) B("ftruncate", ftruncate) B("ioctl", ioctl) B("poll", poll) B("select", select)
    B("stat", stat) B("fstat", fstat) B("access", access) B("mkdir", mkdir) B("rmdir", rmdir) B("unlink", unlink)
    B("remove", unlink) B("rename", rename) B("chmod", chmod) B("utime", utime) B("getcwd", getcwd) B("mktemp", mktemp)
    B("opendir", opendir) B("readdir", readdir) B("readdir_r", readdir_r) B("closedir", closedir)
    B("mmap", mmap) B("munmap", munmap) B("mprotect", ret0) B("cacheflush", cacheflush)
    B("socket", retm1_net) B("connect", retm1_net) B("bind", retm1_net) B("listen", retm1_net) B("accept", retm1_net)
    B("send", retm1_net) B("sendto", retm1_net) B("recv", retm1_net) B("recvfrom", retm1_net) B("shutdown", ret0)
    B("setsockopt", ret0) B("getsockopt", retm1_net) B("getpeername", retm1_net) B("getsockname", retm1_net)
    B("getaddrinfo", getaddrinfo) B("freeaddrinfo", ret0) B("gethostbyname", gethostbyname) B("gethostname", retm1_net)
    B("inet_addr", retm1_net)
#undef B
}
