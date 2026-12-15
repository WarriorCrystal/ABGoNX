// Android NDK emulation: ANativeActivity, ALooper, AInputQueue/AInputEvent, AAssetManager,
// AConfiguration, ASensor, ANativeWindow. Guest structures use 32-bit Android layouts.
#include "android.h"
#include "compat.h"
#include "posix.h"
#include "jni.h"
#include "platform.h"
#include <stdio.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <time.h>
#ifdef _WIN32
#include <io.h>
#endif

#define ARG(n) R(c, n)
#define RET(v) SETR(c, 0, (u32)(v))
#define IMPL(name) static void imp_##name(Ctx *c)
static const char *gs(u32 p) { return p ? (const char *)G(p) : NULL; }
static void ret_float(Ctx *c, float f) { RET(B32(f)); }
static void ret_u64(Ctx *c, u64 v) { SETR(c, 0, (u32)v); SETR(c, 1, (u32)(v >> 32)); }
static u32 galloc0(u32 n) { u32 p = g_malloc(n); memset(G(p), 0, n); return p; }

// ---------------------------------------------------------------- input events
#define MAX_EVENTS 256
typedef struct { u32 handle; AndroidEvent e; } QEvent;
static QEvent g_queue[MAX_EVENTS];
static int g_qhead, g_qtail;
static u32 g_event_handles[MAX_EVENTS];    // guest handle per ring slot
static AndroidEvent *g_cur[MAX_EVENTS];

static AndroidEvent *ev(u32 handle) {
    for (int i = 0; i < MAX_EVENTS; i++) if (g_event_handles[i] == handle) return &g_queue[i].e;
    return NULL;
}
// silent record of the last events taken (printed by android_dump_events: no timing change while recording)
static struct { int type, action, frame; float x, y; u32 lr; u64 t; } g_taken[32];
static unsigned g_ntaken;
static void android_note_event(const AndroidEvent *e, u32 lr) {
    int k = g_ntaken++ & 31;
    g_taken[k].type = e->type; g_taken[k].action = e->action; g_taken[k].x = e->x[0]; g_taken[k].y = e->y[0];
    g_taken[k].lr = lr; g_taken[k].t = e->time_ns; g_taken[k].frame = platform_frame_count();
}
void android_dump_events(void) {
    fprintf(stderr, "[android] %u input events taken; last:\n", g_ntaken);
    for (unsigned i = g_ntaken > 32 ? g_ntaken - 32 : 0; i < g_ntaken; i++) {
        int k = i & 31;
        fprintf(stderr, "  frame %d: type %d action %d at %.0f,%.0f t=%llu lr=%08x\n", g_taken[k].frame, g_taken[k].type,
                g_taken[k].action, g_taken[k].x, g_taken[k].y, (unsigned long long)g_taken[k].t, g_taken[k].lr);
    }
}
// pushed by the SDL thread, taken by a guest thread: the lock also orders the event's contents before the new
// tail on weakly ordered CPUs (ARM / Switch), where a reader could otherwise see a slot before its data
static pthread_mutex_t g_qlock = PTHREAD_MUTEX_INITIALIZER;
void android_push_event(const AndroidEvent *e) {
    pthread_mutex_lock(&g_qlock);
    int next = (g_qtail + 1) % MAX_EVENTS;
    if (next != g_qhead) { g_queue[g_qtail].e = *e; g_qtail = next; }   // full: drop
    pthread_mutex_unlock(&g_qlock);
    rt_gil_broadcast();
}
static int queue_pending(void) { pthread_mutex_lock(&g_qlock); int r = g_qhead != g_qtail; pthread_mutex_unlock(&g_qlock); return r; }

IMPL(AInputQueue_getEvent) {
    pthread_mutex_lock(&g_qlock);
    if (g_qhead == g_qtail) { pthread_mutex_unlock(&g_qlock); RET(-1); return; }
    int i = g_qhead;
    g_qhead = (g_qhead + 1) % MAX_EVENTS;
    pthread_mutex_unlock(&g_qlock);
    if (!g_event_handles[i]) g_event_handles[i] = galloc0(16);
    g_cur[i] = &g_queue[i].e;
    MWR4(ARG(1), g_event_handles[i]);
    android_note_event(&g_queue[i].e, R(c, 14));
    static int trace = -1; if (trace < 0) trace = getenv("ABGO_TRACE_INPUT") != NULL;
    if (trace) fprintf(stderr, "[android] event taken: type %d action %d (lr=%08x)\n", g_queue[i].e.type, g_queue[i].e.action, R(c, 14));
    RET(0);
}
IMPL(AInputQueue_preDispatchEvent) { RET(0); }
IMPL(AInputQueue_finishEvent) { RET(0); }
IMPL(AInputEvent_getType) { AndroidEvent *e = ev(ARG(0)); RET(e ? e->type : 0); }
IMPL(AInputEvent_getSource) { AndroidEvent *e = ev(ARG(0)); RET(e ? (e->type == 2 ? 0x1002 : 0x101) : 0); }   // touchscreen / keyboard
IMPL(AInputEvent_getDeviceId) { RET(1); }
IMPL(AKeyEvent_getAction) { AndroidEvent *e = ev(ARG(0)); RET(e ? e->action : 0); }
IMPL(AKeyEvent_getKeyCode) { AndroidEvent *e = ev(ARG(0)); RET(e ? e->keycode : 0); }
IMPL(AMotionEvent_getAction) { AndroidEvent *e = ev(ARG(0)); RET(e ? e->action : 0); }
IMPL(AMotionEvent_getPointerCount) { AndroidEvent *e = ev(ARG(0)); RET(e ? e->count : 0); }
IMPL(AMotionEvent_getPointerId) { AndroidEvent *e = ev(ARG(0)); RET(e && ARG(1) < 10 ? e->id[ARG(1)] : 0); }
IMPL(AMotionEvent_getX) { AndroidEvent *e = ev(ARG(0)); ret_float(c, e && ARG(1) < 10 ? e->x[ARG(1)] : 0); }
IMPL(AMotionEvent_getY) { AndroidEvent *e = ev(ARG(0)); ret_float(c, e && ARG(1) < 10 ? e->y[ARG(1)] : 0); }
IMPL(AMotionEvent_one) { ret_float(c, 1.0f); }
IMPL(AMotionEvent_zero_f) { ret_float(c, 0.0f); }
IMPL(AMotionEvent_zero) { RET(0); }
IMPL(AMotionEvent_getEventTime) { AndroidEvent *e = ev(ARG(0)); ret_u64(c, e ? e->time_ns : 0); }
IMPL(AMotionEvent_getDownTime) { AndroidEvent *e = ev(ARG(0)); ret_u64(c, e ? e->down_ns : 0); }

// ---------------------------------------------------------------- looper (one, used by the game thread)
typedef struct { int fd, ident, events; u32 callback, data; } LSource;
static LSource g_sources[16];
static int g_nsources;
static u32 g_looper;
static int g_input_ident = -1;
static u32 g_input_data;
static volatile int g_wake;

IMPL(ALooper_prepare) { if (!g_looper) g_looper = galloc0(16); RET(g_looper); }
IMPL(ALooper_forThread) { RET(g_looper); }
IMPL(ALooper_addFd) {     // (looper, fd, ident, events, callback, data)
    u32 data = MRD4(RD4(c, REG_sp) + 4), cb = MRD4(RD4(c, REG_sp));
    for (int i = 0; i < g_nsources; i++)
        if (g_sources[i].fd == (int)ARG(1)) { g_sources[i].ident = (int)ARG(2); g_sources[i].data = data; RET(1); return; }
    if (g_nsources < 16) g_sources[g_nsources++] = (LSource){(int)ARG(1), (int)ARG(2), (int)ARG(3), cb, data};
    fprintf(stderr, "[android] ALooper_addFd fd=%d ident=%d cb=%08x data=%08x\n", (int)ARG(1), (int)ARG(2), cb, data);
    RET(1);
}
IMPL(AInputQueue_attachLooper) { g_input_ident = (int)ARG(2); g_input_data = MRD4(RD4(c, REG_sp)); RET(0); }
IMPL(AInputQueue_detachLooper) { g_input_ident = -1; RET(0); }
void android_wake(void) { g_wake = 1; rt_gil_broadcast(); }

static u32 g_scb, g_sdata; static int g_sident, g_senabled; static u64 g_snext;   // sensors (below)
static int sensor_due(void); static u64 sensor_now(void);
IMPL(ALooper_pollAll) {    // (timeoutMillis, int *outFd, int *outEvents, void **outData)
    s32 timeout = (s32)ARG(0);
    u32 outFd = ARG(1), outEvents = ARG(2), outData = ARG(3);
    struct timespec t0; clock_gettime(CLOCK_MONOTONIC, &t0);
    if (ENV_ON("ABGO_TRACE_LOOPER")) fprintf(stderr, "[android] pollAll timeout=%d sources=%d\n", timeout, g_nsources);
    for (;;) {
        if (ENV_ON("ABGO_TRACE_LOOPER")) fprintf(stderr, "[android]   poll iteration, pipe0 readable=%d\n", posix_pipe_readable(16384));
        for (int i = 0; i < g_nsources; i++) {
            if (posix_pipe_readable(g_sources[i].fd)) {
                if (outFd) MWR4(outFd, (u32)g_sources[i].fd);
                if (outEvents) MWR4(outEvents, 1);
                if (outData) MWR4(outData, g_sources[i].data);
                RET(g_sources[i].ident); return;
            }
        }
        if (sensor_due()) {
            if (g_scb) {                                 // ALooper callback: (fd, events, data); it drains the queue
                u32 args[3] = {0, 1, g_sdata};
                rt_guest_call(c, g_scb, 3, args);
                g_snext = sensor_now() + 16000000ull;    // in case it did not read
            } else if (g_sident >= 0) {
                if (outFd) MWR4(outFd, 0);
                if (outEvents) MWR4(outEvents, 1);
                if (outData) MWR4(outData, g_sdata);
                g_snext = sensor_now() + 16000000ull;
                RET(g_sident); return;
            }
        }
        if (g_input_ident >= 0 && queue_pending()) {
            if (outFd) MWR4(outFd, 0);
            if (outEvents) MWR4(outEvents, 1);
            if (outData) MWR4(outData, g_input_data);
            RET(g_input_ident); return;
        }
        if (g_wake) { g_wake = 0; RET(-1); return; }
        if (timeout == 0) { RET(-3); return; }
        s64 left = -1;
        if (timeout > 0) {
            struct timespec t1; clock_gettime(CLOCK_MONOTONIC, &t1);
            s64 el = (s64)(t1.tv_sec - t0.tv_sec) * 1000000000 + (t1.tv_nsec - t0.tv_nsec);
            left = (s64)timeout * 1000000 - el;
            if (left <= 0) { RET(-3); return; }
        }
        s64 wait = left < 0 ? 100000000 : left;
        if (g_senabled && wait > 16000000) wait = 16000000;     // the accelerometer is due every 16 ms
        rt_gil_wait(wait);
    }
}

// ---------------------------------------------------------------- assets: files under the assets folder
static char g_assets[512] = "assets";
// Downloaded content (the game's cache under files/) overlays the APK's assets: when the engine's
// caching file system cannot use a cached file offline (its index says "download a newer one"),
// it falls back to the APK, and finds the cached copy here instead of nothing.
static char g_overlay[512];          // guest path of the download cache (resolved through posix_read_path)
static void overlay_path(const char *name, char *out, size_t n) { char g[1024]; snprintf(g, sizeof g, "%s/%s", g_overlay, name); posix_read_path(g, out, n); }
typedef struct { u32 handle; char path[512]; u32 buf; u32 len; } Asset;
static Asset *g_assets_open[512];

IMPL(AAssetManager_open) {
    char p[1024], name[512]; snprintf(name, sizeof name, "%s", gs(ARG(1)));
    struct stat st;
    rt_gil_release();                    // file lookups without the engine lock
    snprintf(p, sizeof p, "%s/%s", g_assets, name);
    int missing = stat(p, &st) || (st.st_mode & S_IFDIR), from_overlay = 0;
    if (missing && g_overlay[0]) {
        overlay_path(name, p, sizeof p);
        missing = stat(p, &st) || (st.st_mode & S_IFDIR);
        from_overlay = !missing;
    }
    rt_gil_acquire();
    if (from_overlay) fprintf(stderr, "[android] asset from download cache: %s\n", name);
    if (missing) {
        static int quiet = -1;
        if (quiet < 0) quiet = getenv("ABGO_QUIET_ASSETS") != NULL;
        if (!quiet) fprintf(stderr, "[android] asset not found: %s\n", gs(ARG(1)));
        RET(0); return;
    }
    int i = 0; while (i < 512 && g_assets_open[i]) i++;
    if (i == 512) { RET(0); return; }
    Asset *a = calloc(1, sizeof *a);
    a->handle = galloc0(16);
    snprintf(a->path, sizeof a->path, "%s", p);
    a->len = (u32)st.st_size;
    g_assets_open[i] = a;
    RET(a->handle);
}
// host path of an APK asset (the assets folder, then the download cache overlay); 0 if there is none
int android_asset_path(const char *name, char *out, size_t n) {
    struct stat st;
    snprintf(out, n, "%s/%s", g_assets, name);
    if (stat(out, &st) == 0 && !(st.st_mode & S_IFDIR)) return 1;
    if (g_overlay[0]) { overlay_path(name, out, n); if (stat(out, &st) == 0 && !(st.st_mode & S_IFDIR)) return 1; }
    return 0;
}
static Asset *asset(u32 h) { for (int i = 0; i < 512; i++) if (g_assets_open[i] && g_assets_open[i]->handle == h) return g_assets_open[i]; return NULL; }
IMPL(AAsset_getLength) { Asset *a = asset(ARG(0)); RET(a ? a->len : 0); }
IMPL(AAsset_getBuffer) {
    Asset *a = asset(ARG(0));
    if (!a) { RET(0); return; }
    if (!a->buf) {
        a->buf = g_malloc(a->len + 1);
        // the buffer is new and only this thread knows it: read without the GIL so the game keeps rendering
        // while a background loader thread waits on the disk
        int big = a->len >= 65536;
        if (big) rt_gil_release();
        u64 t0 = host_mono_ns();
        FILE *f = fopen(a->path, "rb");
        if (f) { fread(G(a->buf), 1, a->len, f); fclose(f); }
        posix_note_read(host_mono_ns() - t0, a->len);
        if (big) rt_gil_acquire();
    }
    RET(a->buf);
}
IMPL(AAsset_openFileDescriptor) {    // (asset, off_t *outStart, off_t *outLength)
    Asset *a = asset(ARG(0));
    if (!a) { RET(-1); return; }
    int fd = _open(a->path, O_RDONLY | O_BINARY);
    posix_note_fd(fd, a->path);
    if (ARG(1)) MWR4(ARG(1), 0);
    if (ARG(2)) MWR4(ARG(2), a->len);
    RET(fd);
}
IMPL(AAsset_close) {
    for (int i = 0; i < 512; i++)
        if (g_assets_open[i] && g_assets_open[i]->handle == ARG(0)) {
            if (g_assets_open[i]->buf) g_free(g_assets_open[i]->buf);
            g_free(g_assets_open[i]->handle);
            free(g_assets_open[i]); g_assets_open[i] = NULL;
        }
}
// asset dirs: guest handle -> host DIR*
typedef struct { u32 handle; DIR *d; char path[512]; u32 name; } ADir;
static ADir g_adirs[32];
IMPL(AAssetManager_openDir) {
    char p[1024]; snprintf(p, sizeof p, "%s/%s", g_assets, gs(ARG(1)));
    for (int i = 0; i < 32; i++) if (!g_adirs[i].handle) {
        g_adirs[i].d = opendir(p);
        g_adirs[i].handle = galloc0(16);
        g_adirs[i].name = galloc0(256);
        snprintf(g_adirs[i].path, sizeof g_adirs[i].path, "%s", p);
        RET(g_adirs[i].handle); return;
    }
    RET(0);
}
IMPL(AAssetDir_getNextFileName) {     // files only, like Android
    for (int i = 0; i < 32; i++) if (g_adirs[i].handle == ARG(0)) {
        if (!g_adirs[i].d) break;
        struct dirent *e;
        while ((e = readdir(g_adirs[i].d))) {
            char p[1024]; snprintf(p, sizeof p, "%s/%s", g_adirs[i].path, e->d_name);
            struct stat st;
            if (stat(p, &st) || (st.st_mode & S_IFDIR)) continue;
            snprintf((char *)G(g_adirs[i].name), 256, "%s", e->d_name);
            RET(g_adirs[i].name); return;
        }
        break;
    }
    RET(0);
}
IMPL(AAssetDir_close) {
    for (int i = 0; i < 32; i++) if (g_adirs[i].handle == ARG(0)) {
        if (g_adirs[i].d) closedir(g_adirs[i].d);
        g_free(g_adirs[i].handle); g_free(g_adirs[i].name);
        memset(&g_adirs[i], 0, sizeof g_adirs[i]);
    }
}

// ---------------------------------------------------------------- configuration, sensors, window
IMPL(AConfiguration_new) { RET(galloc0(64)); }
IMPL(AConfiguration_delete) { g_free(ARG(0)); }
IMPL(AConfiguration_fromAssetManager) { }
IMPL(AConfiguration_getLanguage) { MWR1(ARG(1), 'e'); MWR1(ARG(1) + 1, 'n'); }
IMPL(AConfiguration_getCountry) { MWR1(ARG(1), 'U'); MWR1(ARG(1) + 1, 'S'); }
static u32 g_sensor_mgr;
// Sensors: one accelerometer when the platform has one (Switch motion sensors, platform_accel), else none.
// CXGSMotion finds it in the sensor list, makes an event queue on its looper with a callback, and the callback
// drains ASensorEventQueue_getEvents; ALooper_pollAll calls it about every 16 ms while the sensor is on.
static u32 g_accel, g_sensor_list, g_squeue, g_scb, g_sdata;
static int g_sident = -1, g_senabled;
static u64 g_snext;                                 // when the next reading is due (ns)
static u64 sensor_now(void) { return host_mono_ns(); }
static int have_accel(void) {                       // asked once, at start-up, maybe before the first reading
#ifdef __SWITCH__
    return 1;                                       // the console and its controllers always have one
#else
    float a[3]; static int known = -1; if (known < 0) known = platform_accel(a) || getenv("ABGO_FAKE_ACCEL") != NULL; return known;
#endif
}
static u32 accel_sensor(void) { if (!g_accel) g_accel = galloc0(16); return g_accel; }
IMPL(ASensorManager_getInstance) { if (!g_sensor_mgr) g_sensor_mgr = galloc0(16); RET(g_sensor_mgr); }
IMPL(ASensorManager_getDefaultSensor) { RET(ARG(1) == 1 && have_accel() ? accel_sensor() : 0); }
IMPL(ASensorManager_getSensorList) {                 // (manager, ASensorList *out): [accelerometer, NULL]
    if (!g_sensor_list) g_sensor_list = galloc0(8);
    int n = have_accel();
    MWR4(g_sensor_list, n ? accel_sensor() : 0);
    if (ARG(1)) MWR4(ARG(1), g_sensor_list);
    RET(n);
}
IMPL(ASensor_getType) { RET(ARG(0) && ARG(0) == g_accel ? 1 : 0); }
IMPL(ASensor_getMinDelay) { RET(10000); }           // us
IMPL(ASensorManager_createEventQueue) {             // (manager, looper, ident, callback, data)
    if (!g_squeue) g_squeue = galloc0(16);
    g_sident = (int)ARG(2); g_scb = ARG(3); g_sdata = MRD4(RD4(c, REG_sp));
    RET(g_squeue);
}
IMPL(ASensorManager_destroyEventQueue) { g_senabled = 0; g_scb = 0; g_sident = -1; RET(0); }
IMPL(ASensorEventQueue_enableSensor) {
    if (ARG(1) != g_accel || !g_accel) { RET(-1); return; }
    g_senabled = 1; g_snext = 0;
    fprintf(stderr, "[android] accelerometer on (game tilt steering)\n");
    RET(0);
}
IMPL(ASensorEventQueue_disableSensor) { if (g_senabled) fprintf(stderr, "[android] accelerometer off\n"); g_senabled = 0; RET(0); }
static int sensor_due(void) { return g_senabled && sensor_now() >= g_snext; }
IMPL(ASensorEventQueue_getEvents) {                 // (queue, ASensorEvent *events, count): one reading when due
    if (!sensor_due() || !ARG(2)) { RET(0); return; }
    float a[3];
    if (!platform_accel(a)) {
        if (!ENV_ON("ABGO_FAKE_ACCEL")) { g_snext = sensor_now() + 16000000ull; RET(0); return; }
        a[0] = (float)atof(getenv("ABGO_FAKE_ACCEL")); a[1] = 9.5f; a[2] = 2.0f;   // testing: a fixed tilt
    }
    u64 t = sensor_now();
    g_snext = t + 16000000ull;
    u32 e = ARG(1);                                  // 32-bit ASensorEvent (104 bytes)
    memset(G(e), 0, 104);
    MWR4(e + 0, 104); MWR4(e + 4, 1); MWR4(e + 8, 1);                 // version (size), sensor, type ACCELEROMETER
    MWR4(e + 16, (u32)t); MWR4(e + 20, (u32)(t >> 32));               // timestamp
    memcpy(G(e + 24), a, 12);                                          // x, y, z
    MWR1(e + 36, 3);                                                   // status: accuracy high
    RET(1);
}
IMPL(ret0) { RET(0); }
IMPL(retm1) { RET(-1); }
IMPL(slCreateEngine) { fprintf(stderr, "[android] slCreateEngine: audio not implemented yet\n"); RET(0x0C); }   // SL_RESULT_FEATURE_UNSUPPORTED
static volatile int g_finish;
IMPL(ANativeActivity_finish) { fprintf(stderr, "[android] activity finish requested\n"); g_finish = 1; }
int android_finish_requested(void) { return g_finish; }

// ---------------------------------------------------------------- activity
static u32 g_activity, g_window;
u32 android_activity(void) { return g_activity; }
u32 android_window(void) { if (!g_window) g_window = galloc0(64); return g_window; }

static void callback(Ctx *c, int index, int nargs, u32 a1, u32 a2) {
    u32 cbs = MRD4(g_activity);
    u32 fn = MRD4(cbs + 4u * (u32)index);
    if (!fn) return;
    u32 args[3] = {g_activity, a1, a2};
    rt_guest_call(c, fn, nargs, args);
}
void android_on_start(Ctx *c) { callback(c, AC_START, 1, 0, 0); }
void android_on_resume(Ctx *c) { callback(c, AC_RESUME, 1, 0, 0); }
void android_on_pause(Ctx *c) { callback(c, AC_PAUSE, 1, 0, 0); }
void android_on_stop(Ctx *c) { callback(c, AC_STOP, 1, 0, 0); }
void android_on_destroy(Ctx *c) { callback(c, AC_DESTROY, 1, 0, 0); }
void android_on_focus(Ctx *c, int focused) { callback(c, AC_FOCUS, 2, (u32)focused, 0); }
void android_on_window_created(Ctx *c) { callback(c, AC_WINDOW_CREATED, 2, android_window(), 0); }
void android_on_window_destroyed(Ctx *c) { callback(c, AC_WINDOW_DESTROYED, 2, android_window(), 0); }
void android_on_input_queue_created(Ctx *c) { static u32 q; if (!q) q = galloc0(16); callback(c, AC_INPUT_CREATED, 2, q, 0); }

void android_create(Ctx *c, u32 on_create, const AndroidPaths *p) {
    snprintf(g_assets, sizeof g_assets, "%s", p->assets_dir);
    if (p->internal_path) snprintf(g_overlay, sizeof g_overlay, "%s", p->internal_path);
    u32 a = galloc0(64);
    g_activity = a;
    MWR4(a + 0, galloc0(4 * AC_COUNT));                 // callbacks (filled by onCreate)
    MWR4(a + 4, jni_vm());                              // vm
    MWR4(a + 8, jni_env());                             // env (main thread)
    MWR4(a + 12, jni_new_object("com/rovio/angrybirdsgo/AngryBirdsGoActivity", NULL));   // clazz
    MWR4(a + 16, g_strdup_host(p->internal_path));      // internalDataPath
    MWR4(a + 20, g_strdup_host(p->external_path));      // externalDataPath
    MWR4(a + 24, 19);                                   // sdkVersion (KitKat, what the game targets)
    MWR4(a + 28, 0);                                    // instance
    MWR4(a + 32, galloc0(16));                          // assetManager
    MWR4(a + 36, g_strdup_host(p->obb_path));           // obbPath
    rt_guest_call(c, on_create, 3, (u32[]){a, 0, 0});
}

void android_init(void) {
#define B(name, fn) rt_bind_import(name, imp_##fn);
    B("AInputQueue_getEvent", AInputQueue_getEvent) B("AInputQueue_preDispatchEvent", AInputQueue_preDispatchEvent)
    B("AInputQueue_finishEvent", AInputQueue_finishEvent) B("AInputQueue_attachLooper", AInputQueue_attachLooper)
    B("AInputQueue_detachLooper", AInputQueue_detachLooper)
    B("AInputEvent_getType", AInputEvent_getType) B("AInputEvent_getSource", AInputEvent_getSource)
    B("AInputEvent_getDeviceId", AInputEvent_getDeviceId) B("AKeyEvent_getAction", AKeyEvent_getAction)
    B("AKeyEvent_getKeyCode", AKeyEvent_getKeyCode) B("AMotionEvent_getAction", AMotionEvent_getAction)
    B("AMotionEvent_getPointerCount", AMotionEvent_getPointerCount) B("AMotionEvent_getPointerId", AMotionEvent_getPointerId)
    B("AMotionEvent_getX", AMotionEvent_getX) B("AMotionEvent_getY", AMotionEvent_getY)
    B("AMotionEvent_getPressure", AMotionEvent_one) B("AMotionEvent_getSize", AMotionEvent_zero_f)
    B("AMotionEvent_getXPrecision", AMotionEvent_one) B("AMotionEvent_getYPrecision", AMotionEvent_one)
    B("AMotionEvent_getToolMajor", AMotionEvent_zero_f) B("AMotionEvent_getToolMinor", AMotionEvent_zero_f)
    B("AMotionEvent_getTouchMajor", AMotionEvent_zero_f) B("AMotionEvent_getTouchMinor", AMotionEvent_zero_f)
    B("AMotionEvent_getOrientation", AMotionEvent_zero_f)
    B("AMotionEvent_getFlags", AMotionEvent_zero) B("AMotionEvent_getEdgeFlags", AMotionEvent_zero)
    B("AMotionEvent_getMetaState", AMotionEvent_zero)
    B("AMotionEvent_getEventTime", AMotionEvent_getEventTime) B("AMotionEvent_getDownTime", AMotionEvent_getDownTime)
    B("ALooper_prepare", ALooper_prepare) B("ALooper_forThread", ALooper_forThread) B("ALooper_addFd", ALooper_addFd)
    B("ALooper_pollAll", ALooper_pollAll)
    B("AAssetManager_open", AAssetManager_open) B("AAsset_getLength", AAsset_getLength) B("AAsset_getBuffer", AAsset_getBuffer)
    B("AAsset_openFileDescriptor", AAsset_openFileDescriptor) B("AAsset_close", AAsset_close)
    B("AAssetManager_openDir", AAssetManager_openDir) B("AAssetDir_getNextFileName", AAssetDir_getNextFileName)
    B("AAssetDir_close", AAssetDir_close)
    B("AConfiguration_new", AConfiguration_new) B("AConfiguration_delete", AConfiguration_delete)
    B("AConfiguration_fromAssetManager", AConfiguration_fromAssetManager)
    B("AConfiguration_getLanguage", AConfiguration_getLanguage) B("AConfiguration_getCountry", AConfiguration_getCountry)
    B("ASensorManager_getInstance", ASensorManager_getInstance) B("ASensorManager_getDefaultSensor", ASensorManager_getDefaultSensor)
    B("ASensorManager_getSensorList", ASensorManager_getSensorList)
    B("ASensorManager_createEventQueue", ASensorManager_createEventQueue)
    B("ASensorManager_destroyEventQueue", ASensorManager_destroyEventQueue)
    B("ASensorEventQueue_enableSensor", ASensorEventQueue_enableSensor) B("ASensorEventQueue_disableSensor", ASensorEventQueue_disableSensor)
    B("ASensorEventQueue_setEventRate", ret0) B("ASensorEventQueue_getEvents", ASensorEventQueue_getEvents)
    B("ASensor_getMinDelay", ASensor_getMinDelay) B("ASensor_getType", ASensor_getType)
    B("slCreateEngine", slCreateEngine)
    B("ANativeWindow_setBuffersGeometry", ret0) B("ANativeActivity_finish", ANativeActivity_finish)
#undef B
}
